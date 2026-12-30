/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * 3D diorama geometry (scene3d.h).
 *
 * Heights, which the scene does not have, are inferred per map column:
 *
 * - A cell is "raised" if it is blocked (solid or wall-ish) or has tiles
 *   drawn over sprites (overhead), and is not empty (no tile pixels in
 *   any layer: the void around a map).
 * - Each run of raised cells in a column, seen from the south, stands up
 *   from its south edge: its first hmax cells (fewer for a shorter run)
 *   become a wall facing the camera, cell k of the run from the bottom at
 *   height k..k+1 cells. The rest of the run lies flat at the wall's top,
 *   moved south by the wall's height, so its screen row (z - height) is
 *   where the original drew it: a roof, or the top of a hedge.
 * - A run blocked deeper than its wall is a box: where neighboring
 *   columns' boxes differ in height, side walls close it, textured with
 *   the wall's own tiles. Other runs (posts, trunks, canopies, arches)
 *   stay thin cut-outs.
 * - Overhead tiles over walkable cells belong to the blocked run north of
 *   them (a canopy over its trunk, eaves behind a roof), and only those
 *   tiles rise: the ground under a canopy stays a floor. A long run of
 *   them with nothing blocked (railings, edges) stays on the floor.
 * - Floor the raised cells leave uncovered (behind a wall, north of its
 *   box) is filled with the ground of the cell north of the run.
 *
 * Every quad is an 8x8 tile, so a tile never stretches. */
#include "scene3d.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXC CT_SCENE_MAX_CELLS
#define HMAX_CAP 8

int s3d_cell_hooked(const ct_scene *s, int x, int y, s3d_mesh *m);   /* for scene3d_world.c */
static s3d_cell_hook cell_hook;
static void *cell_hook_user;

void s3d_set_cell_hook(s3d_cell_hook fn, void *user)
{
    cell_hook = fn;
    cell_hook_user = user;
}

/* scene3d_world.c's way to the hook. */
int s3d_cell_hooked(const ct_scene *s, int x, int y, s3d_mesh *m)
{
    return cell_hook && cell_hook(cell_hook_user, s, x, y, m);
}

static s3d_sprite_hook sprite_hook;
static void *sprite_hook_user;

void s3d_set_sprite_hook(s3d_sprite_hook fn, void *user)
{
    sprite_hook = fn;
    sprite_hook_user = user;
}

void s3d_mesh_free(s3d_mesh *m)
{
    free(m->v);
    free(m->idx);
    memset(m, 0, sizeof *m);
}

static int grow(s3d_mesh *m)
{
    int cap = m->cap ? m->cap * 2 : 4096;
    s3d_vertex *v = realloc(m->v, sizeof *v * 4 * (size_t)cap);
    if (!v)
        return -1;
    m->v = v;
    uint32_t *idx = realloc(m->idx, sizeof *idx * 6 * (size_t)cap);
    if (!idx)
        return -1;
    m->idx = idx;
    m->cap = cap;
    return 0;
}

static int oom;

void s3d_emit(s3d_mesh *m, const float tl[3], const float u[3], const float v[3], uint32_t tile,
              int hflip, int vflip)
{
    if (m->nv / 4 >= m->cap && grow(m)) {
        oom = 1;
        return;
    }
    s3d_vertex *q = &m->v[m->nv];
    for (int k = 0; k < 4; k++) {
        float a = (float)(k & 1), b = (float)(k >> 1);   /* tl tr bl br */
        q[k].x = tl[0] + 8 * (a * u[0] + b * v[0]);
        q[k].y = tl[1] + 8 * (a * u[1] + b * v[1]);
        q[k].z = tl[2] + 8 * (a * u[2] + b * v[2]);
        q[k].u = 8 * (hflip ? 1 - a : a);
        q[k].v = 8 * (vflip ? 1 - b : b);
        q[k].tile = tile;
    }
    static const uint32_t order[6] = {0, 1, 2, 2, 1, 3};
    for (int k = 0; k < 6; k++)
        m->idx[m->ni + k] = (uint32_t)m->nv + order[k];
    m->nv += 4;
    m->ni += 6;
}

int s3d_emit_corners(s3d_mesh *m, float c[4][3], uint32_t tile, int hflip, int vflip)
{
    if (m->nv / 4 >= m->cap && grow(m)) {
        oom = 1;
        return -1;
    }
    s3d_vertex *q = &m->v[m->nv];
    for (int k = 0; k < 4; k++) {
        float a = (float)(k & 1), b = (float)(k >> 1);   /* tl tr bl br */
        q[k].x = c[k][0];
        q[k].y = c[k][1];
        q[k].z = c[k][2];
        q[k].u = 8 * (hflip ? 1 - a : a);
        q[k].v = 8 * (vflip ? 1 - b : b);
        q[k].tile = tile;
    }
    static const uint32_t order[6] = {0, 1, 2, 2, 1, 3};
    for (int k = 0; k < 6; k++)
        m->idx[m->ni + k] = (uint32_t)m->nv + order[k];
    m->nv += 4;
    m->ni += 6;
    return 0;
}

/* ---- the map ---- */

typedef struct {
    const ct_scene *s;
    s3d_mesh *m;
    uint8_t empty[MAXC][MAXC];      /* [y][x]: no pixels in any layer */
    uint8_t raised[MAXC][MAXC];
    int8_t run_a[MAXC][MAXC], run_b[MAXC][MAXC], run_h[MAXC][MAXC];   /* -1: not in a run */
    uint8_t solid[MAXC][MAXC];
    uint8_t boxed[MAXC][MAXC];      /* its floor is inside a box */
    uint8_t bed[MAXC][MAXC];        /* s3d_find_beds': blocked, but left flat */
    uint8_t hooked[MAXC][MAXC];     /* the cell hook drew it (or nothing) */
} build_ctx;

static build_ctx ctx;   /* the last build's, also for placing sprites */
static int ctx_ok;

/* Per world cell (x, z), z up to MAXC + HMAX_CAP: the box top there (px)
   and the run's bottom row, for the side walls. */
static int16_t box_h[MAXC + HMAX_CAP][MAXC];
static int8_t box_b[MAXC + HMAX_CAP][MAXC];

/* s3d_map_bounds, from the last build: [x0, x1) x [z0, z1), px. */
static int bounds[4];

void s3d_map_bounds(int *x0, int *z0, int *x1, int *z1)
{
    *x0 = bounds[0];
    *z0 = bounds[1];
    *x1 = bounds[2];
    *z1 = bounds[3];
}

int s3d_height_at(int x, int z)
{
    return x < 0 || x >= MAXC || z < 0 || z >= MAXC + HMAX_CAP ? 0 : box_h[z][x];
}

static const ct_scene_layer *layer_of(const ct_scene *s, int l)
{
    return s->layer[l].present && s->layer[l].tiles ? &s->layer[l] : NULL;
}

static uint16_t entry_at(const ct_scene_layer *L, int x, int y, int q)
{
    return L->tiles[(2 * y + (q >> 1)) * CT_SCENE_STRIDE + 2 * x + (q & 1)];
}

static uint32_t tile_addr(const ct_scene_layer *L, uint16_t e)
{
    return (L->chr_base + (e & 0x3FFu) * (L->bpp == 2 ? 8u : 16u)) & S3D_ADDR_MASK;
}

static int tile_empty(const ct_scene *s, const ct_scene_layer *L, uint16_t e)
{
    uint32_t a = tile_addr(L, e);
    int n = L->bpp == 2 ? 8 : 16;
    for (int k = 0; k < n; k++)
        if (s->vram[(a + (uint32_t)k) & S3D_ADDR_MASK])
            return 0;
    return 1;
}

static uint32_t pack(const ct_scene_layer *L, uint16_t e, int normal, uint32_t flags)
{
    return tile_addr(L, e) | (uint32_t)((e >> 10) & 7) << S3D_PAL_SHIFT |
           (L->bpp == 2 ? S3D_2BPP : 0) | (uint32_t)normal << S3D_NORMAL_SHIFT |
           (e & 0x2000 ? S3D_OVERHEAD : 0) | flags;
}

/* The layers drawn as geometry, back to front: BG2, then BG1. (The third
   layer is mostly color-math effects in map views; it stays out.) */
static const int draw_layers[2] = {1, 0};

/* One quarter (q) of a 16x16 placement: origin O of the cell's top-left,
   U and V its image axes, N its normal for the layer lift. */
typedef struct {
    float o[3], u[3], v[3];
    int normal;
    uint32_t flags;
} place;

static void emit_quarter(build_ctx *c, const ct_scene_layer *L, uint16_t e, const place *p, int q,
                         int layer_rank, uint32_t extra)
{
    static const float nrm[6][3] = {{0, 1, 0}, {0, 0, 1}, {1, 0, 0}, {-1, 0, 0}, {0, 0, -1},
                                    {0, 0, 1}};
    float lift = 0.06f * (float)layer_rank;   /* the front layer a hair in front */
    float tl[3];
    for (int k = 0; k < 3; k++)
        tl[k] = p->o[k] + 8 * (float)(q & 1) * p->u[k] + 8 * (float)(q >> 1) * p->v[k] +
                lift * nrm[p->normal][k];
    s3d_emit(c->m, tl, p->u, p->v, pack(L, e, p->normal, p->flags | extra), e & 0x4000,
             e & 0x8000);
}

static void floor_place(place *p, int x, int y)
{
    *p = (place){{(float)x * 16, 0, (float)y * 16}, {1, 0, 0}, {0, 0, 1}, S3D_N_UP, 0};
}

/* Where cell (x, y), in a run, goes. */
static void raised_place(const build_ctx *c, place *p, int x, int y)
{
    int b = c->run_b[y][x], h = c->run_h[y][x], k = b - y;
    if (k < h)   /* the wall, facing south */
        *p = (place){{(float)x * 16, (float)(k + 1) * 16, (float)(b + 1) * 16},
                     {1, 0, 0}, {0, -1, 0}, S3D_N_SOUTH, S3D_RAISED};
    else         /* on top */
        *p = (place){{(float)x * 16, (float)h * 16, (float)(y + h) * 16},
                     {1, 0, 0}, {0, 0, 1}, S3D_N_UP, S3D_RAISED};
}

/* ---- rooms ----
   The parts of the map that hang together, void between them. Only parts
   with cells to walk on are rooms; anything else (a tree in a flat sea) is
   always drawn. */
enum { ROOMS = MAXC * MAXC / 2 };
static uint8_t hidden_cell[MAXC][MAXC];   /* another room's, drawn as nothing */
static struct {
    int n;                         /* parts, labeled from 1; 0: the map isn't split */
    uint16_t label[MAXC][MAXC];    /* 0: void */
    uint8_t is_room[ROOMS + 1];
    uint8_t shown[ROOMS + 1];      /* the rooms drawn now */
    /* The map with the other rooms' cells made void. */
    ct_scene s;
    uint16_t tiles[2][CT_SCENE_STRIDE * CT_SCENE_STRIDE];
    ct_scene_cell cells[MAXC * MAXC];
} rooms;

static int cell_solid(const ct_scene *s, int x, int y)
{
    int cls = s->cells[y * MAXC + x].cls;
    return cls == CT_CELL_SOLID || cls == CT_CELL_WALLISH;
}

static int cell_empty(const ct_scene *s, int x, int y)
{
    for (int l = 0; l < 2; l++) {
        const ct_scene_layer *L = layer_of(s, l);
        for (int q = 0; L && q < 4; q++)
            if (!tile_empty(s, L, entry_at(L, x, y, q)))
                return 0;
    }
    return 1;
}

/* Every tile of the cell is one color, or empty. */
static int cell_flat(const ct_scene *s, int x, int y)
{
    for (int l = 0; l < 2; l++) {
        const ct_scene_layer *L = layer_of(s, l);
        for (int q = 0; L && q < 4; q++) {
            uint32_t a = tile_addr(L, entry_at(L, x, y, q));
            for (int k = 0; k < (L->bpp == 2 ? 8 : 16); k++) {
                uint16_t w = s->vram[(a + (uint32_t)k) & S3D_ADDR_MASK];
                if (w != s->vram[(a + (uint32_t)(k & 8)) & S3D_ADDR_MASK] ||
                    ((w & 0xFF) != 0 && (w & 0xFF) != 0xFF) || ((w >> 8) != 0 && (w >> 8) != 0xFF))
                    return 0;
            }
        }
    }
    return 1;
}

/* What a cell shows and whether it blocks. */
static uint64_t cell_key(const ct_scene *s, int x, int y)
{
    uint64_t h = 0xCBF29CE484222325ull ^ (uint64_t)cell_solid(s, x, y);
    for (int l = 0; l < 2; l++) {
        const ct_scene_layer *L = layer_of(s, l);
        for (int q = 0; q < 4; q++)
            h = (h ^ (L ? entry_at(L, x, y, q) : 0u)) * 0x100000001B3ull;
    }
    return h;
}

/* Which cells are void: the empty ones, and the filling around rooms: blocked
   cells of one color, or the map's commonest cell where that is a third of
   the map and blocked or of one color. Returns the commonest filling cell
   (y * MAXC + x), or -1 for empty. */
static int find_void(const ct_scene *s, uint8_t vd[MAXC][MAXC])
{
    enum { SLOTS = 8192 };
    static struct { uint64_t key; uint16_t n, at; } slot[SLOTS];
    memset(slot, 0, sizeof slot);
    int empty = 0, fill = -1, fill_n = 0;
    for (int y = 0; y < s->map_h; y++)
        for (int x = 0; x < s->map_w; x++) {
            vd[y][x] = (uint8_t)cell_empty(s, x, y);
            empty += vd[y][x];
            if (vd[y][x])
                continue;
            uint64_t key = cell_key(s, x, y);
            unsigned k = (unsigned)(key ^ key >> 32) % SLOTS;
            while (slot[k].n && slot[k].key != key)
                k = (k + 1) % SLOTS;
            if (!slot[k].n++) {
                slot[k].key = key;
                slot[k].at = (uint16_t)(y * MAXC + x);
            }
        }
    uint64_t common = 0;
    int common_n = 0;
    for (int k = 0; k < SLOTS; k++) {
        if (!slot[k].n)
            continue;
        int x = slot[k].at % MAXC, y = slot[k].at / MAXC;
        int flat = cell_flat(s, x, y), solid = cell_solid(s, x, y);
        int wide = slot[k].n * 3 >= s->map_w * s->map_h;
        if (!(solid && flat) && !(wide && (solid || flat))) {
            slot[k].n = 0;
            continue;
        }
        if (wide)
            common = slot[k].key, common_n = slot[k].n;
        if (slot[k].n > fill_n)
            fill_n = slot[k].n, fill = slot[k].at;
    }
    for (int y = 0; y < s->map_h; y++)
        for (int x = 0; x < s->map_w; x++)
            if (!vd[y][x])
                vd[y][x] = (uint8_t)((cell_solid(s, x, y) && cell_flat(s, x, y)) ||
                                     (common_n && cell_key(s, x, y) == common));
    return fill_n > empty ? fill : -1;
}

static void label_parts(const ct_scene *s, uint8_t vd[MAXC][MAXC])
{
    static uint16_t queue[MAXC * MAXC];
    rooms.n = 0;
    memset(rooms.label, 0, sizeof rooms.label);
    memset(rooms.is_room, 0, sizeof rooms.is_room);
    for (int k = 0; k < s->map_w * s->map_h && rooms.n < ROOMS; k++) {
        int x0 = k % s->map_w, y0 = k / s->map_w, head = 0, tail = 0;
        if (vd[y0][x0] || rooms.label[y0][x0])
            continue;
        uint16_t id = (uint16_t)++rooms.n;
        rooms.label[y0][x0] = id;
        queue[tail++] = (uint16_t)(y0 * MAXC + x0);
        while (head < tail) {
            int x = queue[head] % MAXC, y = queue[head++] / MAXC;
            rooms.is_room[id] |= (uint8_t)!cell_solid(s, x, y);
            for (int ny = y - 1; ny <= y + 1; ny++)
                for (int nx = x - 1; nx <= x + 1; nx++) {
                    if (nx < 0 || ny < 0 || nx >= s->map_w || ny >= s->map_h || vd[ny][nx] ||
                        rooms.label[ny][nx])
                        continue;
                    rooms.label[ny][nx] = id;
                    queue[tail++] = (uint16_t)(ny * MAXC + nx);
                }
        }
    }
}

/* The rooms with a cell in the console's view; returns how many. */
static int rooms_in_view(const ct_scene *s, uint8_t seen[ROOMS + 1])
{
    int n = 0;
    memset(seen, 0, ROOMS + 1);
    for (int y = s->camera_y >> 4; y <= (s->camera_y + 223) >> 4; y++)
        for (int x = s->camera_x >> 4; x <= (s->camera_x + 255) >> 4; x++) {
            int id = x < 0 || y < 0 || x >= s->map_w || y >= s->map_h ? 0 : rooms.label[y][x];
            if (rooms.is_room[id] && !seen[id])
                seen[id] = 1, n++;
        }
    return n;
}

int s3d_rooms_changed(const ct_scene *s)
{
    uint8_t seen[ROOMS + 1];
    return s->mode == CT_SCENE_FIELD && rooms.n && rooms_in_view(s, seen) &&
           memcmp(seen, rooms.shown, sizeof seen);
}

/* Whether one room is the map itself: larger than the console's view both ways,
   and two thirds of all rooms' cells, or (any) however much. */
static int main_part(const ct_scene *s, int any)
{
    static struct { int n, x0, y0, x1, y1; } part[ROOMS + 1];
    int all = 0;
    memset(part, 0, sizeof part);
    for (int y = 0; y < s->map_h; y++)
        for (int x = 0; x < s->map_w; x++) {
            int id = rooms.label[y][x];
            if (!rooms.is_room[id])
                continue;
            all++;
            if (!part[id].n++)
                part[id].x0 = part[id].x1 = x, part[id].y0 = part[id].y1 = y;
            part[id].x0 = x < part[id].x0 ? x : part[id].x0;
            part[id].x1 = x > part[id].x1 ? x : part[id].x1;
            part[id].y1 = y > part[id].y1 ? y : part[id].y1;
        }
    for (int k = 1; k <= rooms.n; k++)
        if (part[k].x1 - part[k].x0 >= 16 && part[k].y1 - part[k].y0 >= 14 &&
            (any || part[k].n * 3 >= all * 2))
            return 1;
    return 0;
}

/* Sets bounds, and returns the scene to build: s, or it without the rooms
   the console's view shows nothing of. */
static const ct_scene *pick_rooms(const ct_scene *s)
{
    static uint8_t vd[MAXC][MAXC];
    int fill = find_void(s, vd), hidden = 0, split = 0;
    if (s->player < s->n_objects) {   /* the player stands in the void: no void after all */
        int x = s->object[s->player].x >> 4, y = s->object[s->player].y >> 4;
        if (x >= 0 && y >= 0 && x < s->map_w && y < s->map_h && vd[y][x] && !cell_empty(s, x, y))
            split = -1;
    }
    rooms.n = 0;
    if (split == 0) {
        label_parts(s, vd);
        int nrooms = 0, seen = rooms_in_view(s, rooms.shown);
        for (int k = 1; k <= rooms.n; k++)
            nrooms += rooms.is_room[k];
        hidden = seen && seen < nrooms;
        split = nrooms > 0;
        /* A place of its own with bits cut off, not a house: the map as it is. */
        int nv = 0;
        for (int y = 0; y < s->map_h; y++)
            for (int x = 0; x < s->map_w; x++)
                nv += vd[y][x];
        if (nrooms && main_part(s, nv * 8 < s->map_w * s->map_h)) {
            hidden = 0;
            split = -2;
        }
        if (nrooms < 2 || split < 0)
            rooms.n = 0;   /* nothing to change with the view */
    }
    for (int whole = split <= 0; whole < 2; whole++) {
        bounds[0] = bounds[1] = 1 << 20;
        bounds[2] = bounds[3] = 0;
        for (int y = 0; y < s->map_h; y++)
            for (int x = 0; x < s->map_w; x++) {
                if (whole ? cell_empty(s, x, y)
                          : vd[y][x] || (hidden && !rooms.shown[rooms.label[y][x]]))
                    continue;
                bounds[0] = x * 16 < bounds[0] ? x * 16 : bounds[0];
                bounds[1] = y * 16 < bounds[1] ? y * 16 : bounds[1];
                bounds[2] = x * 16 + 16 > bounds[2] ? x * 16 + 16 : bounds[2];
                bounds[3] = y * 16 + 16 > bounds[3] ? y * 16 + 16 : bounds[3];
            }
        if (bounds[2])
            break;
    }
    const char *say = getenv("CT_HD2D_ROOMS");
    if (say && *say && *say != '0') {
        int nv = 0, shown = 0, of = 0;
        for (int k = 0; k < s->map_w * s->map_h; k++)
            nv += vd[k / s->map_w][k % s->map_w];
        for (int k = 1; k <= rooms.n; k++)
            of += rooms.is_room[k], shown += rooms.shown[k];
        fprintf(stderr,
                "scene3d: map 0x%03x, view %d,%d: %d void cells of %d (filling: %s), %s, "
                "%d rooms shown of %d; bounds %d,%d-%d,%d\n",
                (unsigned)s->map_id, (int)s->camera_x, (int)s->camera_y, nv, s->map_w * s->map_h,
                fill < 0 ? "empty" : "blank cells",
                split == -1 ? "the player stands in it" : split == -2 ? "one place"
                : hidden ? "split" : "whole",
                shown, of, bounds[0], bounds[1], bounds[2], bounds[3]);
    }
    if (!hidden)
        return s;
    /* The other rooms' cells: the filling, or nothing. */
    rooms.s = *s;
    memcpy(rooms.cells, s->cells, sizeof rooms.cells);
    rooms.s.cells = rooms.cells;
    for (int l = 0; l < 2; l++)
        if (layer_of(s, l)) {
            memcpy(rooms.tiles[l], s->layer[l].tiles, sizeof rooms.tiles[l]);
            rooms.s.layer[l].tiles = rooms.tiles[l];
        }
    for (int y = 0; y < s->map_h; y++)
        for (int x = 0; x < s->map_w; x++) {
            int id = rooms.label[y][x];
            if (!rooms.is_room[id] || rooms.shown[id])
                continue;
            rooms.cells[y * MAXC + x] =
                fill >= 0 ? s->cells[fill] : (ct_scene_cell){.cls = CT_CELL_UNKNOWN};
            for (int l = 0; l < 2; l++)
                for (int q = 0; layer_of(s, l) && q < 4; q++)
                    rooms.tiles[l][(2 * y + (q >> 1)) * CT_SCENE_STRIDE + 2 * x + (q & 1)] =
                        fill >= 0 ? entry_at(&s->layer[l], fill % MAXC, fill / MAXC, q) : 0;
            hidden_cell[y][x] = fill < 0;
        }
    return &rooms.s;
}

/* ---- beds ---- */

enum { BED_STILL = 8,   /* frames an object keeps still before it lies */
       BED_SIDE = 4, BED_DEEP = 5 };   /* a bed's largest size, cells */
/* Heights of what lies on a bed, in the console's order: the bed (0), its
   sprites, the tiles over them, sprites over those. */
static const float bed_over = 0.6f, bed_sprite[4] = {-1, -1, 0.3f, 0.9f};
static struct {
    int have;
    uint32_t map_id;
    uint8_t bed[MAXC][MAXC];
    struct { int32_t x, y; int still; } o[CT_SCENE_MAX_OBJECTS];
} beds;

static int oam_visible(const ct_scene *s, int e, int *x, int *y, int *size);

/* Strictly blocked: shaped cells (corners, slopes) are no furniture. */
static int block(const ct_scene *s, int x, int y)
{
    return x >= 0 && y >= 0 && x < s->map_w && y < s->map_h &&
           s->cells[y * MAXC + x].cls == CT_CELL_SOLID;
}

/* The object's picture on the map, px; 0: it shows none. */
static int object_box(const ct_scene *s, const ct_scene_object *o, int b[4])
{
    b[0] = b[1] = 1 << 24;
    b[2] = b[3] = -(1 << 24);
    for (int j = 0; j < o->n_pieces; j++) {
        int x, y, size;
        if (!oam_visible(s, o->piece[j] & 127, &x, &y, &size))
            continue;
        x += s->camera_x;
        y += s->camera_y;
        b[0] = x < b[0] ? x : b[0];
        b[1] = y < b[1] ? y : b[1];
        b[2] = x + size > b[2] ? x + size : b[2];
        b[3] = y + size > b[3] ? y + size : b[3];
    }
    return b[2] > b[0];
}

/* The furniture under a point: r = its cells x0, y0, x1, y1 (inclusive).
   NULL, or why there is none. */
static const char *furniture(const ct_scene *s, int fx, int fy, int r[4])
{
    int b = fy, x0 = fx, x1 = fx, y0 = fy;
    while (block(s, fx, b + 1) && b - fy < BED_DEEP)
        b++;
    if (b - fy >= BED_DEEP || b + 1 >= s->map_h)
        return "too deep";
    /* The columns beside it that end at the same row. */
#define SAME(x) (block(s, x, b) && block(s, x, fy) && !cell_solid(s, x, b + 1))
    while (x1 - x0 < BED_SIDE && SAME(x0 - 1))
        x0--;
    while (x1 - x0 < BED_SIDE && SAME(x1 + 1))
        x1++;
#undef SAME
    if (x1 - x0 >= BED_SIDE)
        return "too wide";
    /* North until the wall behind it: where both sides are blocked too. */
    for (; y0 > 0; y0--) {
        int all = 1;
        for (int x = x0; x <= x1; x++)
            all &= block(s, x, y0 - 1);
        if (!all || ((x0 == 0 || cell_solid(s, x0 - 1, y0 - 1)) &&
                     (x1 + 1 >= s->map_w || cell_solid(s, x1 + 1, y0 - 1))))
            break;
        if (b - y0 + 1 >= BED_DEEP)
            return "too deep";
    }
    if (x0 == x1 && y0 == b)
        return "a single cell";
    r[0] = x0, r[1] = y0, r[2] = x1, r[3] = b;
    return NULL;
}

/* Does the object's picture lie within the beds marked in bed[][]? */
static int on_bed(const ct_scene *s, uint8_t bed[MAXC][MAXC], const ct_scene_object *o)
{
    int b[4], fx = o->x >> 4, fy = (o->y - 1) >> 4;
    if (fx < 0 || fy < 0 || fx >= s->map_w || fy >= s->map_h || !bed[fy][fx] ||
        !object_box(s, o, b))
        return 0;
    int mx = (b[0] + b[2]) >> 5, my = (b[1] + b[3]) >> 5;
    return mx >= 0 && my >= 0 && mx < s->map_w && my < s->map_h && bed[my][mx];
}

int s3d_find_beds(const ct_scene *s)
{
    if (s->mode != CT_SCENE_FIELD || !s->cells || !s->oam || s->map_w > MAXC || s->map_h > MAXC)
        return 0;
    int changed = 0;
    if (!beds.have || beds.map_id != s->map_id) {
        for (int k = 0; k < MAXC * MAXC && !changed; k++)
            changed = beds.bed[k / MAXC][k % MAXC];
        memset(&beds, 0, sizeof beds);
        beds.have = 1;
        beds.map_id = s->map_id;
    }
    for (int k = 0; k < CT_SCENE_MAX_OBJECTS; k++) {
        const ct_scene_object *o = &s->object[k];
        if (k >= s->n_objects || !o->n_pieces || o->x != beds.o[k].x || o->y != beds.o[k].y) {
            beds.o[k].still = 0;
            if (k < s->n_objects)
                beds.o[k].x = o->x, beds.o[k].y = o->y;
            continue;
        }
        if (beds.o[k].still < BED_STILL && ++beds.o[k].still < BED_STILL)
            continue;
        int fx = o->x >> 4, fy = (o->y - 1) >> 4, r[4] = {0}, b[4];
        if (beds.o[k].still > BED_STILL || !block(s, fx, fy) || !object_box(s, o, b))
            continue;
        beds.o[k].still = BED_STILL + 1;   /* looked at, until it moves */
        const char *no = beds.bed[fy][fx] ? "known" : furniture(s, fx, fy, r);
        if (!no) {
            static uint8_t mark[MAXC][MAXC];
            memset(mark, 0, sizeof mark);
            for (int y = r[1]; y <= r[3]; y++)
                memset(&mark[y][r[0]], 1, (size_t)(r[2] - r[0] + 1));
            if (!on_bed(s, mark, o))
                no = "the picture is beside it";
            else
                for (int y = r[1]; y <= r[3]; y++)
                    memcpy(&beds.bed[y][r[0]], &mark[y][r[0]], (size_t)(r[2] - r[0] + 1));
            changed |= !no;
        }
        const char *say = getenv("CT_HD2D_ROOMS");
        if (say && *say && *say != '0') {
            fprintf(stderr, "scene3d: map 0x%03x, object %d still at %d,%d on a blocked cell: ",
                    (unsigned)s->map_id, k, (int)o->x, (int)o->y);
            if (no)
                fprintf(stderr, "no bed (%s)", no);
            else
                fprintf(stderr, "a bed, cells %d,%d-%d,%d", r[0], r[1], r[2], r[3]);
            fprintf(stderr, "; picture %d,%d-%d,%d, priorities", b[0], b[1], b[2], b[3]);
            for (int j = 0; j < o->n_pieces; j++)
                fprintf(stderr, " %d", s->oam[2 * (o->piece[j] & 127) + 1] >> 12 & 3);
            /* the cells around: # blocked, + shaped, ^ with tiles over sprites */
            fprintf(stderr, "; cells from %d,%d:", fx - 4, fy - 5);
            for (int y = fy - 5; y <= fy + 3; y++) {
                fputc(' ', stderr);
                for (int x = fx - 4; x <= fx + 4; x++) {
                    int in = x >= 0 && y >= 0 && x < s->map_w && y < s->map_h;
                    const ct_scene_cell *cl = in ? &s->cells[y * MAXC + x] : NULL;
                    fputc(!in ? ' ' : block(s, x, y) ? (cl->flags & CT_CELL_OVERHEAD ? '^' : '#')
                          : cell_solid(s, x, y) ? '+'
                          : cl->flags & CT_CELL_OVERHEAD ? '~' : '.', stderr);
                }
            }
            fputc('\n', stderr);
        }
    }
    return changed;
}

static void find_runs(build_ctx *c)
{
    const ct_scene *s = c->s;
    memset(c->run_a, -1, sizeof c->run_a);
    memset(c->run_b, -1, sizeof c->run_b);
    memset(c->run_h, -1, sizeof c->run_h);
    for (int y = 0; y < s->map_h; y++)
        for (int x = 0; x < s->map_w; x++) {
            const ct_scene_cell *cl = &s->cells[y * CT_SCENE_MAX_CELLS + x];
            int empty = hidden_cell[y][x] || cell_empty(s, x, y);
            c->empty[y][x] = (uint8_t)empty;
            c->bed[y][x] = beds.have && beds.map_id == s->map_id && beds.bed[y][x] &&
                           cl->cls == CT_CELL_SOLID;
            c->solid[y][x] = !c->bed[y][x] &&
                             (cl->cls == CT_CELL_SOLID || cl->cls == CT_CELL_WALLISH);
            c->raised[y][x] = !empty && !c->bed[y][x] &&
                              (c->solid[y][x] || (cl->flags & CT_CELL_OVERHEAD));
        }
}

static void mark_runs(build_ctx *c, int hmax)
{
    const ct_scene *s = c->s;
    memset(box_h, 0, sizeof box_h);
    memset(box_b, -1, sizeof box_b);
    for (int x = 0; x < s->map_w; x++)
        for (int y = s->map_h - 1; y >= 0; y--) {
            if (!c->raised[y][x])
                continue;
            /* Overhead tiles over walkable cells belong to a blocked run
               north of them (a canopy over its trunk, a roof's eaves), not
               south: a run that holds blocked cells starts with one. */
            int b = y;
            while (y > 0 && c->raised[y - 1][x] && (c->solid[y][x] || !c->solid[y - 1][x]))
                y--;
            int a = y, len = b - a + 1, h = len < hmax ? len : hmax, nsolid = 0;
            for (int r = a; r <= b; r++)
                nsolid += c->solid[r][x];
            /* Long runs of overhead tiles over walkable ground (railings,
               edges drawn over sprites) stay on the floor: standing them
               up would make walls the original never had. */
            if (!nsolid && len > hmax) {
                for (int r = a; r <= b; r++)
                    c->raised[r][x] = 0;
                continue;
            }
            for (int r = a; r <= b; r++) {
                c->run_a[r][x] = (int8_t)a;
                c->run_b[r][x] = (int8_t)b;
                c->run_h[r][x] = (int8_t)h;
            }
            /* The box under the top, closed by side walls: only where the
               run is solid deeper than its wall (a canopy over a short
               trunk is a cut-out with a lid, not a block). */
            for (int z = a + h; z <= b && nsolid > h; z++) {
                c->boxed[z][x] = 1;
                box_h[z][x] = (int16_t)(h * 16);
                box_b[z][x] = (int8_t)b;
            }
        }
}

/* The cell's own quads: floor, raised, or both (a walkable overhead cell). */
static void emit_cell(build_ctx *c, int x, int y)
{
    const ct_scene *s = c->s;
    if (c->empty[y][x])
        return;
    int in_run = c->run_b[y][x] >= 0, solid = c->solid[y][x];
    place fl, up, over;
    floor_place(&fl, x, y);
    over = fl;
    if (c->bed[y][x])
        over.o[1] += bed_over;
    if (in_run)
        raised_place(c, &up, x, y);
    int floor_drawn[4] = {0};
    for (int li = 0; li < 2; li++) {
        int l = draw_layers[li];
        const ct_scene_layer *L = layer_of(s, l);
        for (int q = 0; L && q < 4; q++) {
            uint16_t e = entry_at(L, x, y, q);
            if (tile_empty(s, L, e))
                continue;
            int rise = in_run && (solid || (e & 0x2000));
            /* The back layer's floor is opaque: its color 0 is the backdrop. */
            uint32_t base = !rise && li == 0 ? S3D_OPAQUE : 0;
            if (!rise)
                floor_drawn[q] = 1;
            emit_quarter(c, L, e, rise ? &up : e & 0x2000 ? &over : &fl, q, li, base);
        }
    }
    /* Ground under raised tiles that no box covers: the ground north of the
       run, else south of it. */
    if (!in_run || c->boxed[y][x])
        return;
    int src = -1, sx = x;
    for (int k = 0; k < 2 && src < 0; k++) {
        int r = k == 0 ? c->run_a[y][x] - 1 : c->run_b[y][x] + 1;
        if (r >= 0 && r < s->map_h && !c->raised[r][x] && !c->empty[r][x] &&
            !c->bed[r][x])
            src = r;
    }
    /* Else the cell beside it, west or east (a post between two others). */
    for (int k = 0; k < 2 && src < 0; k++) {
        int nx = k == 0 ? x - 1 : x + 1;
        if (nx >= 0 && nx < s->map_w && !c->raised[y][nx] && !c->empty[y][nx] &&
            !c->bed[y][nx]) {
            src = y;
            sx = nx;
        }
    }
    if (src < 0)
        return;
    for (int li = 0; li < 2; li++) {
        const ct_scene_layer *L = layer_of(s, draw_layers[li]);
        for (int q = 0; L && q < 4; q++) {
            if (floor_drawn[q])
                continue;
            uint16_t e = entry_at(L, sx, src, q);
            if (!tile_empty(s, L, e) && !(e & 0x2000))
                emit_quarter(c, L, e, &fl, q, li, li == 0 ? S3D_OPAQUE : 0);
        }
    }
}

/* Side walls where neighboring columns' boxes differ in height. */
static void emit_sides(build_ctx *c)
{
    const ct_scene *s = c->s;
    for (int z = 0; z < s->map_h + HMAX_CAP; z++)
        for (int x = -1; x < s->map_w; x++) {
            int h1 = x >= 0 ? box_h[z][x] : 0, h2 = x + 1 < s->map_w ? box_h[z][x + 1] : 0;
            if (h1 == h2)
                continue;
            int east = h1 > h2;               /* column x's east face, else x+1's west face */
            int src = east ? x : x + 1, lo = (east ? h2 : h1) / 16, hi = (east ? h1 : h2) / 16;
            int b = box_b[z][src];
            float X = (float)(x + 1) * 16;
            for (int k = lo; k < hi; k++) {
                int sy = b - k;   /* the wall cell at that height */
                if (sy < 0 || c->empty[sy][src] || c->hooked[sy][src])
                    continue;
                place p = east ? (place){{X, (float)(k + 1) * 16, (float)(z + 1) * 16},
                                         {0, 0, -1}, {0, -1, 0}, S3D_N_EAST, S3D_RAISED}
                               : (place){{X, (float)(k + 1) * 16, (float)z * 16},
                                         {0, 0, 1}, {0, -1, 0}, S3D_N_WEST, S3D_RAISED};
                for (int li = 0; li < 2; li++) {
                    const ct_scene_layer *L = layer_of(s, draw_layers[li]);
                    for (int q = 0; L && q < 4; q++) {
                        uint16_t e = entry_at(L, src, sy, q);
                        if (!tile_empty(s, L, e))
                            emit_quarter(c, L, e, &p, q, li, li == 0 ? S3D_OPAQUE : 0);
                    }
                }
            }
        }
}

int s3d_build_map(const ct_scene *s, const s3d_params *p, s3d_mesh *m)
{
    build_ctx *c = &ctx;
    memset(c, 0, sizeof *c);
    c->s = s;
    ctx_ok = 0;
    m->nv = m->ni = m->ni_floor = 0;
    oom = 0;
    if (s->mode != CT_SCENE_FIELD || !s->cells || !s->vram || s->map_w > MAXC ||
        s->map_h > MAXC)
        return 0;
    int hmax = p->hmax < 1 ? 1 : p->hmax > HMAX_CAP ? HMAX_CAP : p->hmax;
    memset(hidden_cell, 0, sizeof hidden_cell);
    c->s = s = pick_rooms(s);
    find_runs(c);
    mark_runs(c, hmax);

    /* Two passes over the cells: floor quads first, then raised ones, so
       the shadow pass can draw only the second range. */
    static s3d_mesh tmp;
    tmp.nv = tmp.ni = 0;
    c->m = &tmp;
    for (int y = 0; y < s->map_h; y++)
        for (int x = 0; x < s->map_w; x++)
            if (hidden_cell[y][x])
                continue;
            else if (!cell_hook || !cell_hook(cell_hook_user, s, x, y, &tmp))
                emit_cell(c, x, y);
            else
                c->hooked[y][x] = 1;
    /* tmp holds every quad in cell order: copy the floor ones, then the
       raised ones (a hook's quads sort by their S3D_RAISED flag too). */
    for (int pass = 0; pass < 2; pass++) {
        for (int k = 0; k < tmp.nv; k += 4) {
            int raised = (tmp.v[k].tile & S3D_RAISED) != 0;
            if (raised != pass)
                continue;
            if (m->nv / 4 >= m->cap && grow(m)) {
                oom = 1;
                break;
            }
            memcpy(&m->v[m->nv], &tmp.v[k], sizeof *m->v * 4);
            static const uint32_t order[6] = {0, 1, 2, 2, 1, 3};
            for (int j = 0; j < 6; j++)
                m->idx[m->ni + j] = (uint32_t)m->nv + order[j];
            m->nv += 4;
            m->ni += 6;
        }
        if (pass == 0)
            m->ni_floor = m->ni;
    }
    c->m = m;
    emit_sides(c);
    ctx_ok = 1;
    return oom ? -1 : m->ni / 6;
}

/* ---- sprites ---- */

static int oam_visible(const ct_scene *s, int e, int *x, int *y, int *size)
{
    uint16_t w0 = s->oam[2 * e];
    unsigned hi = s->oam[0x100 + e / 8] >> (2 * (e % 8));
    *size = s->obj_size[(hi >> 1) & 1];
    *x = (w0 & 0xFF) | (hi & 1) << 8;
    if (*x >= 256)
        *x -= 512;
    *y = w0 >> 8;
    if (*y >= 224 && *y + *size <= 256)
        return 0;
    if (*y + *size > 256)
        *y -= 256;   /* wraps to the top */
    return *x > -*size && *x < 256;
}

/* One OAM entry as 8x8 quads standing upright at world z = foot_z: a
   screen row r is at height base_y + (foot_sy - r + lift) * stretch,
   foot_sy being the foot's screen row. */
static void emit_piece(const ct_scene *s, s3d_mesh *m, int e, float foot_z, float base_y,
                       int foot_sy, float lift, float stretch)
{
    int x, y, size;
    if (!oam_visible(s, e, &x, &y, &size))
        return;
    uint16_t w1 = s->oam[2 * e + 1];
    int hf = (w1 >> 14) & 1, vf = (w1 >> 15) & 1, n = size / 8;
    uint32_t base = s->obj_chr[(w1 >> 8) & 1], pal = (w1 >> 9) & 7;
    const float U[3] = {1, 0, 0}, V[3] = {0, -stretch, 0};
    /* Lower OAM entries draw in front: a hair toward the camera. */
    float push = (float)(127 - e) * 0.004f;
    for (int ty = 0; ty < n; ty++)
        for (int tx = 0; tx < n; tx++) {
            int col = (hf ? n - 1 - tx : tx) * 8, row = (vf ? n - 1 - ty : ty) * 8;
            int used = ((((w1 & 0xFF) >> 4) + (row >> 3)) << 4) | (((w1 & 0xF) + (col >> 3)) & 0xF);
            uint32_t addr = (base + (uint32_t)used * 16) & S3D_ADDR_MASK;
            float h = (float)(foot_sy - (y + ty * 8)) + lift;   /* the tile's top, screen px */
            float tl[3] = {(float)(s->camera_x + x + tx * 8), base_y + h * stretch,
                           foot_z + push};
            s3d_emit(m, tl, U, V,
                     addr | pal << S3D_PAL_SHIFT | S3D_OBJ |
                         (uint32_t)S3D_N_SPRITE << S3D_NORMAL_SHIFT | S3D_RAISED,
                     hf, vf);
        }
}

static int entry_priority(const ct_scene *s, int e)
{
    return s->oam[2 * (e & 127) + 1] >> 12 & 3;
}

/* One OAM entry flat on a bed, where the console has it. Priorities 0 and 1
   are under the bed's own tiles. */
static void emit_piece_flat(const ct_scene *s, s3d_mesh *m, int e)
{
    int x, y, size, pr = entry_priority(s, e);
    if (!oam_visible(s, e, &x, &y, &size) || bed_sprite[pr] < 0)
        return;
    uint16_t w1 = s->oam[2 * e + 1];
    int hf = (w1 >> 14) & 1, vf = (w1 >> 15) & 1, n = size / 8;
    uint32_t base = s->obj_chr[(w1 >> 8) & 1], pal = (w1 >> 9) & 7;
    const float U[3] = {1, 0, 0}, V[3] = {0, 0, 1};
    for (int ty = 0; ty < n; ty++)
        for (int tx = 0; tx < n; tx++) {
            int col = hf ? n - 1 - tx : tx, row = vf ? n - 1 - ty : ty;
            int used = ((((w1 & 0xFF) >> 4) + row) << 4) | (((w1 & 0xF) + col) & 0xF);
            float tl[3] = {(float)(s->camera_x + x + tx * 8),
                           bed_sprite[pr] + (float)(127 - e) * 0.001f,
                           (float)(s->camera_y + y + ty * 8)};
            s3d_emit(m, tl, U, V,
                     ((base + (uint32_t)used * 16) & S3D_ADDR_MASK) | pal << S3D_PAL_SHIFT |
                         S3D_OBJ | (uint32_t)S3D_N_SPRITE << S3D_NORMAL_SHIFT,
                     hf, vf);
        }
}

/* The whole object: its pack's picture where all of it has one priority. */
static void lay_object(const ct_scene *s, s3d_mesh *m, int k)
{
    const ct_scene_object *o = &s->object[k];
    int pr = entry_priority(s, o->piece[0]), same = bed_sprite[pr] >= 0;
    for (int j = 1; j < o->n_pieces; j++)
        same &= entry_priority(s, o->piece[j]) == pr;
    s3d_sprite_image im;
    if (same && sprite_hook && sprite_hook(sprite_hook_user, s, k, &im)) {
        float tl[3] = {(float)(s->camera_x + im.x),
                       bed_sprite[pr] + (float)(127 - (o->piece[0] & 127)) * 0.001f,
                       (float)(s->camera_y + im.y)};
        const float U[3] = {(float)im.w / 8.0f, 0, 0}, V[3] = {0, 0, (float)im.h / 8.0f};
        s3d_emit(m, tl, U, V,
                 (im.tile & (S3D_PACKED | S3D_ENTRY_MASK)) | S3D_OBJ |
                     (uint32_t)S3D_N_SPRITE << S3D_NORMAL_SHIFT,
                 im.hflip, im.vflip);
        return;
    }
    for (int j = 0; j < o->n_pieces; j++)
        emit_piece_flat(s, m, o->piece[j] & 127);
}

int s3d_build_sprites(const ct_scene *s, const s3d_params *p, s3d_mesh *m)
{
    m->nv = m->ni = m->ni_floor = 0;
    oom = 0;
    if (s->mode != CT_SCENE_FIELD || !s->oam || !s->vram)
        return 0;
    uint8_t owned[128] = {0};
    int lying = 0;
    for (int k = 0; k < s->n_objects && k < CT_SCENE_MAX_OBJECTS; k++) {
        const ct_scene_object *o = &s->object[k];
        if (!o->n_pieces)
            continue;
        if (ctx_ok && beds.o[k].still >= BED_STILL && on_bed(s, ctx.bed, o)) {
            lay_object(s, m, k);
            for (int j = 0; j < o->n_pieces; j++)
                owned[o->piece[j] & 127] = 1;
            lying = 1;
            continue;
        }
        int foot_sy = (int)(o->y - s->camera_y);
        /* The sprite's lowest row stands on the floor, never under it. */
        int bottom = -100000;
        for (int j = 0; j < o->n_pieces; j++) {
            int x, y, size;
            if (oam_visible(s, o->piece[j], &x, &y, &size) && y + size > bottom)
                bottom = y + size;
        }
        if (bottom == -100000)
            continue;
        float lift = bottom > foot_sy ? (float)(bottom - foot_sy) : 0.0f;
        lift -= (float)o->z;
        if (lift < 0)
            lift = 0;
        /* Standing in a raised cell: the console drew it over the wall
           there if its priority beats the wall's tiles (always for
           priority 3; for less, unless they are overhead tiles). Then it
           stands in front of the wall, or on top of it, raised so its
           screen row stays where the console had it. */
        float foot_z = (float)o->y, base_y = 0.0f;
        int cx = o->x / 16, cy = o->y / 16, prio = 0;
        for (int j = 0; j < o->n_pieces; j++) {
            int pr = (s->oam[2 * (o->piece[j] & 127) + 1] >> 12) & 3;
            prio = pr > prio ? pr : prio;
        }
        if (ctx_ok && cx >= 0 && cy >= 0 && cx < s->map_w && cy < s->map_h &&
            ctx.run_b[cy][cx] >= 0 &&
            (prio == 3 || !(s->cells[cy * CT_SCENE_MAX_CELLS + cx].flags & CT_CELL_OVERHEAD))) {
            int b = ctx.run_b[cy][cx], h = ctx.run_h[cy][cx];
            float up = b - cy < h ? (float)((b + 1) * 16 + 2 - o->y) : (float)(h * 16);
            foot_z += up;
            base_y = up;
        }
        s3d_sprite_image im;
        if (sprite_hook && sprite_hook(sprite_hook_user, s, k, &im)) {
            /* one quad for the whole picture, where its entries would be */
            float st = p->stretch, h = (float)(foot_sy - im.y) + lift;
            float tl[3] = {(float)(s->camera_x + im.x), base_y + h * st,
                           foot_z + (float)(127 - o->piece[0]) * 0.004f};
            const float U[3] = {(float)im.w / 8.0f, 0, 0}, V[3] = {0, -st * (float)im.h / 8.0f, 0};
            s3d_emit(m, tl, U, V,
                     (im.tile & (S3D_PACKED | S3D_ENTRY_MASK)) | S3D_OBJ |
                         (uint32_t)S3D_N_SPRITE << S3D_NORMAL_SHIFT | S3D_RAISED,
                     im.hflip, im.vflip);
            for (int j = 0; j < o->n_pieces; j++)
                owned[o->piece[j] & 127] = 1;
            continue;
        }
        for (int j = 0; j < o->n_pieces; j++) {
            emit_piece(s, m, o->piece[j], foot_z, base_y, foot_sy, lift, p->stretch);
            owned[o->piece[j] & 127] = 1;
        }
    }
    /* The rest (effects, markers): each stands at its own bottom edge. */
    for (int e = 0; e < 128; e++) {
        int x, y, size;
        if (owned[e] || !oam_visible(s, e, &x, &y, &size))
            continue;
        int cx = (s->camera_x + x + size / 2) >> 4, cy = (s->camera_y + y + size / 2) >> 4;
        if (lying && cx >= 0 && cy >= 0 && cx < s->map_w && cy < s->map_h && ctx.bed[cy][cx]) {
            emit_piece_flat(s, m, e);   /* over a sleeper: a blanket, say */
            continue;
        }
        emit_piece(s, m, e, (float)(s->camera_y + y + size), 0.0f, y + size, 0.0f, p->stretch);
    }
    return oom ? -1 : m->ni / 6;
}
