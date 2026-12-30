/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The 3D diorama's geometry (frontend/hd2d/scene3d.c) on a synthetic
 * scene: a floor of one tile with one column of blocked cells, which must
 * stand up as a wall of hmax cells with the rest of the run on top, side
 * walls where the box ends, and the ground behind it filled; and sprites
 * standing at their object's foot point. Rooms: only the one in the
 * console's view is drawn. And a small world map
 * (scene3d_world.c): water flat and lowest, a red block raised as a
 * mountain, a green one as a forest canopy, the shore band, wrapping, and
 * the party's billboard on the target's pixel grid. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "hd2d/scene3d.h"

static int fails;
#define CHECK(c, ...)                                     \
    do {                                                  \
        if (!(c)) {                                       \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);   \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
            fails++;                                      \
        }                                                 \
    } while (0)

static uint16_t vram[32768], cgram[256], oam[272];
static uint16_t tiles[CT_SCENE_LAYERS][CT_SCENE_STRIDE * 2 * CT_SCENE_MAX_CELLS];
static ct_scene_cell cells[CT_SCENE_MAX_CELLS * CT_SCENE_MAX_CELLS];

enum { MW = 6, MH = 8, WALL_X = 2, RUN_A = 1, RUN_B = 4 };

static void make_scene(ct_scene *s)
{
    memset(s, 0, sizeof *s);
    /* Tile 1 at character base $1000 has pixels; tile 0 is empty. */
    for (int k = 0; k < 16; k++)
        vram[0x1000 + 16 + k] = 0x8181;
    for (int y = 0; y < 2 * MH; y++)
        for (int x = 0; x < 2 * MW; x++)
            tiles[1][y * CT_SCENE_STRIDE + x] = 0x0001;   /* BG2: tile 1; BG1: empty */
    for (int y = 0; y < MH; y++)
        for (int x = 0; x < MW; x++) {
            int solid = x == WALL_X && y >= RUN_A && y <= RUN_B;
            cells[y * CT_SCENE_MAX_CELLS + x].cls = solid ? CT_CELL_SOLID : CT_CELL_FLOOR;
        }
    s->mode = CT_SCENE_FIELD;
    s->cell_px = 16;
    s->map_w = MW;
    s->map_h = MH;
    for (int l = 0; l < CT_SCENE_LAYERS; l++)
        s->layer[l] = (ct_scene_layer){l < 2, 4, 0x1000, 0, tiles[l]};
    s->cells = cells;
    s->vram = vram;
    s->cgram = cgram;
    s->oam = oam;
    s->obj_chr[0] = 0x1000;
    s->obj_chr[1] = 0x2000;
    s->obj_size[0] = 8;
    s->obj_size[1] = 16;
}

static int has_vertex(const s3d_mesh *m, float x, float y, float z)
{
    for (int k = 0; k < m->nv; k++)
        if (fabsf(m->v[k].x - x) < 0.2f && fabsf(m->v[k].y - y) < 0.2f &&
            fabsf(m->v[k].z - z) < 0.2f)
            return 1;
    return 0;
}

static void test_map(void)
{
    static ct_scene s;
    make_scene(&s);
    s3d_mesh m = {0};
    s3d_params p = {3, 1.0f};
    int quads = s3d_build_map(&s, &p, &m);
    /* Floors: 44 free cells, plus 3 run rows not under the box, filled
       from the ground north of the run; raised: the 4 run cells; sides: 3
       bands on both sides of the one-cell box. 4 quarters each. */
    CHECK(m.ni_floor / 6 == (44 + 3) * 4, "floor quads %d", m.ni_floor / 6);
    CHECK(quads == (44 + 3 + 4 + 2 * 3) * 4, "quads %d", quads);
    /* The wall stands at the run's south edge, 3 cells high. */
    CHECK(has_vertex(&m, WALL_X * 16, 48, (RUN_B + 1) * 16), "wall top corner");
    CHECK(has_vertex(&m, WALL_X * 16, 0, (RUN_B + 1) * 16), "wall foot");
    /* The rest of the run (row 1) lies on top, moved south by the wall's height. */
    CHECK(has_vertex(&m, WALL_X * 16, 48, (RUN_A + 3) * 16), "roof");
    CHECK(s3d_height_at(WALL_X, RUN_B) == 48 && s3d_height_at(WALL_X, RUN_A) == 0 &&
              s3d_height_at(WALL_X + 1, RUN_B) == 0,
          "box heights");
    /* Side walls on the box's east and west faces. */
    CHECK(has_vertex(&m, (WALL_X + 1) * 16, 48, RUN_B * 16), "east side");
    CHECK(has_vertex(&m, WALL_X * 16, 48, (RUN_B + 1) * 16), "west side");
    int opaque = 0, raised = 0;
    for (int k = 0; k < m.nv; k += 4) {
        opaque += (m.v[k].tile & S3D_OPAQUE) != 0;
        raised += (m.v[k].tile & S3D_RAISED) != 0;
        CHECK((m.v[k].tile & S3D_ADDR_MASK) == 0x1010, "tile address %x", m.v[k].tile);
    }
    CHECK(raised == (4 + 6) * 4, "raised %d", raised);
    /* The back layer is opaque (color 0: the backdrop) except where it
       rises as a cut-out: posts, trunks and canopies show what is behind. */
    CHECK(opaque == quads - 4 * 4, "opaque %d of %d", opaque, quads);
    s3d_mesh_free(&m);
}

/* Any quad over cells x0..x1 (exclusive) but the filling's (tile 2)? */
static int drawn(const s3d_mesh *m, int x0, int x1)
{
    int n = 0;
    for (int k = 0; k < m->nv; k += 4)
        n += m->v[k].x >= x0 * 16 && m->v[k].x < x1 * 16 &&
             (m->v[k].tile & S3D_ADDR_MASK) == 0x1010;
    return n;
}

/* Two rooms on one map, a 6 x 5 one at (2, 2) and another at (40, 30), in a
   void of empty cells or (fill) of blank blocked ones; joined: a path between. */
static void rooms_scene(ct_scene *s, int fill, int joined)
{
    make_scene(s);
    s->map_w = s->map_h = 64;
    s->player = 0xFF;
    memset(tiles[1], 0, sizeof tiles[1]);
    for (int k = 0; k < 16; k++)
        vram[0x1000 + 32 + k] = k < 8 ? 0x00FF : 0;
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            int a = x >= 2 && x < 8 && y >= 2 && y < 7, b = x >= 40 && x < 50 && y >= 30 && y < 36;
            int path = joined && ((y == 4 && x >= 8 && x <= 45) || (x == 45 && y >= 4 && y < 30));
            int in = a || b || path;
            cells[y * CT_SCENE_MAX_CELLS + x] = (ct_scene_cell){
                .cls = in && !(a && y == 2) ? CT_CELL_FLOOR : CT_CELL_SOLID};
            for (int q = 0; q < 4; q++)
                tiles[1][(2 * y + (q >> 1)) * CT_SCENE_STRIDE + 2 * x + (q & 1)] =
                    in ? 1 : fill ? 2 : 0;
        }
}

static void test_rooms(void)
{
    static ct_scene s;
    s3d_mesh m = {0};
    s3d_params p = {3, 1.0f};
    int b[4];
    for (int fill = 0; fill < 2; fill++) {
        rooms_scene(&s, fill, 0);
        s3d_build_map(&s, &p, &m);
        s3d_map_bounds(&b[0], &b[1], &b[2], &b[3]);
        CHECK(b[0] == 32 && b[1] == 32 && b[2] == 128 && b[3] == 112, "room 1 (%d): %d %d %d %d",
              fill, b[0], b[1], b[2], b[3]);
        CHECK(drawn(&m, 0, 20) && !drawn(&m, 20, 64), "only room 1 (%d)", fill);
        int quads = m.ni / 6;
        s.camera_x = 8;
        CHECK(!s3d_rooms_changed(&s), "the same room in view");
        s.camera_x = 300;
        CHECK(!s3d_rooms_changed(&s), "nothing in view: the last room stays");
        s.camera_x = 600, s.camera_y = 420;
        CHECK(s3d_rooms_changed(&s), "the other room in view");
        s3d_build_map(&s, &p, &m);
        s3d_map_bounds(&b[0], &b[1], &b[2], &b[3]);
        CHECK(b[0] == 640 && b[1] == 480 && b[2] == 800 && b[3] == 576, "room 2 (%d): %d %d %d %d",
              fill, b[0], b[1], b[2], b[3]);
        CHECK(!drawn(&m, 0, 20) && drawn(&m, 20, 64), "only room 2 (%d)", fill);
        /* No hole in the filling where the other room is. */
        CHECK(fill ? m.ni / 6 > 64 * 64 * 2 : quads < 400, "quads %d %d", quads, m.ni / 6);
    }
    /* Joined: one place, all of it drawn, as before there were rooms. */
    rooms_scene(&s, 1, 1);
    s3d_build_map(&s, &p, &m);
    CHECK(drawn(&m, 0, 20) && drawn(&m, 40, 64) && !s3d_rooms_changed(&s), "joined rooms");
    s.camera_x = 600, s.camera_y = 420;
    CHECK(!s3d_rooms_changed(&s), "joined rooms, elsewhere");
    /* A place larger than the view with a bit cut off: drawn whole, and bounded
       by all of it, the filling too, wherever the view is. */
    rooms_scene(&s, 1, 0);
    for (int y = 10; y < 40; y++)
        for (int x = 10; x < 35; x++) {
            cells[y * CT_SCENE_MAX_CELLS + x].cls = CT_CELL_FLOOR;
            for (int q = 0; q < 4; q++)
                tiles[1][(2 * y + (q >> 1)) * CT_SCENE_STRIDE + 2 * x + (q & 1)] = 1;
        }
    s.camera_x = s.camera_y = 200;
    s3d_build_map(&s, &p, &m);
    s3d_map_bounds(&b[0], &b[1], &b[2], &b[3]);
    CHECK(drawn(&m, 0, 9) && drawn(&m, 40, 64) && b[0] == 0 && b[2] == 1024, "one place");
    s.camera_x = 600, s.camera_y = 420;
    CHECK(!s3d_rooms_changed(&s), "one place, elsewhere");
    /* The player walks on the filling: it is none. */
    rooms_scene(&s, 1, 0);
    s.n_objects = 1, s.player = 0;
    s.object[0] = (ct_scene_object){.x = 200, .y = 200};
    s3d_build_map(&s, &p, &m);
    s3d_map_bounds(&b[0], &b[1], &b[2], &b[3]);
    CHECK(drawn(&m, 40, 64) && b[2] == 1024 && !s3d_rooms_changed(&s), "the player in the filling");
    /* A part with nothing to walk on is no room: always drawn. */
    rooms_scene(&s, 0, 0);
    for (int y = 30; y < 36; y++)
        for (int x = 40; x < 50; x++)
            cells[y * CT_SCENE_MAX_CELLS + x].cls = CT_CELL_SOLID;
    s3d_build_map(&s, &p, &m);
    CHECK(drawn(&m, 40, 64), "scenery stays");
    s3d_mesh_free(&m);
}

/* A bed, cells (6..7, 4..6), against a wall whose bottom row is 3; the sleeper is
   a 32x32 picture of four large entries, its foot at the bed's middle. */
enum { BW = 12, BH = 10 };
static void bed_scene(ct_scene *s, uint32_t map)
{
    make_scene(s);
    memset(oam, 0, sizeof oam);
    for (int e = 0; e < 128; e++)
        oam[2 * e] = 0xF0 << 8;
    s->map_id = map;
    s->map_w = BW;
    s->map_h = BH;
    for (int y = 0; y < 2 * BH; y++)
        for (int x = 0; x < 2 * BW; x++)
            tiles[1][y * CT_SCENE_STRIDE + x] = 1;
    for (int y = 0; y < BH; y++)
        for (int x = 0; x < BW; x++)
            cells[y * CT_SCENE_MAX_CELLS + x] = (ct_scene_cell){
                .cls = y < 4 || ((x == 6 || x == 7) && y < 7) ? CT_CELL_SOLID : CT_CELL_FLOOR};
    memset(tiles[0], 0, sizeof tiles[0]);
    for (int x = 12; x < 16; x++)   /* the blanket: BG1, over sprites, on row 6 */
        tiles[0][12 * CT_SCENE_STRIDE + x] = 0x2001;
    cells[6 * CT_SCENE_MAX_CELLS + 6].flags = cells[6 * CT_SCENE_MAX_CELLS + 7].flags =
        CT_CELL_OVERHEAD;
    s->n_objects = 1;
    s->player = 0;
    s->object[0] = (ct_scene_object){.x = 112, .y = 108, .n_pieces = 4, .piece = {0, 1, 2, 3}};
    for (int e = 0; e < 4; e++) {
        oam[2 * e] = (uint16_t)((76 + 16 * (e >> 1)) << 8 | (96 + 16 * (e & 1)));
        oam[2 * e + 1] = 0x2002;   /* priority 2: under the blanket */
    }
    oam[0x100] = 0xAA;
}

/* The highest and lowest point of the picture's quads. */
static void spans(const s3d_mesh *m, float *lo, float *hi)
{
    *lo = 1e9f, *hi = -1e9f;
    for (int k = 0; k < m->nv; k++) {
        *lo = m->v[k].y < *lo ? m->v[k].y : *lo;
        *hi = m->v[k].y > *hi ? m->v[k].y : *hi;
    }
}

static int frames_of(const ct_scene *s, int n)
{
    int changed = 0;
    while (n--)
        changed += s3d_find_beds(s);
    return changed;
}

static void test_beds(void)
{
    static ct_scene s;
    s3d_mesh m = {0}, sp = {0};
    s3d_params p = {3, 1.0f};
    float lo, hi;
    bed_scene(&s, 100);
    CHECK(frames_of(&s, 6) == 0, "a bed at once");
    s3d_build_map(&s, &p, &m);
    s3d_build_sprites(&s, &p, &sp);
    spans(&sp, &lo, &hi);
    CHECK(hi - lo > 20, "stands until still: %g", hi - lo);
    CHECK(has_vertex(&m, 96, 48, 112), "the bed stood up, as a wall");
    CHECK(frames_of(&s, 10) == 1, "one bed, found once");
    s3d_build_map(&s, &p, &m);
    s3d_build_sprites(&s, &p, &sp);
    CHECK(has_vertex(&m, 96, 0, 112) && !has_vertex(&m, 96, 48, 112), "the bed flat");
    CHECK(has_vertex(&m, 96, 48, 64), "the wall behind it stands, from the bed's end");
    CHECK(has_vertex(&m, 96, 0.66f, 96), "the blanket over the sleeper");
    spans(&sp, &lo, &hi);
    CHECK(sp.ni / 6 == 16 && lo > 0.06f && hi < 0.6f, "the sleeper between: %g-%g", lo, hi);
    CHECK(has_vertex(&sp, 96, 0.3f + 0.127f, 76), "where the console has it");
    /* Up and off: stands at once; the bed stays as it is. */
    s.object[0].y += 1;
    CHECK(frames_of(&s, 1) == 0, "the bed changes when he gets up");
    s3d_build_sprites(&s, &p, &sp);
    spans(&sp, &lo, &hi);
    CHECK(hi - lo > 20, "gets up: %g", hi - lo);
    /* Another map: forgotten. */
    s.map_id = 101;
    CHECK(frames_of(&s, 1) == 1, "another map builds again");
    s3d_build_map(&s, &p, &m);
    CHECK(has_vertex(&m, 96, 48, 112), "no bed on another map");

    /* No beds: beside a long counter, on a single block, on the floor, at a
       wall, and on a table's front edge with the picture above it. */
    for (int k = 0; k < 5; k++) {
        bed_scene(&s, 200 + (uint32_t)k);
        for (int y = 4; y < 7; y++)
            for (int x = 0; x < BW; x++) {
                int solid = k == 0 ? y >= 5 && x >= 2 && x < 9 : k == 1 ? y == 6 && x == 7
                          : k == 2 ? 0 : k == 3 ? 1 : y == 6 && x >= 6 && x < 8;
                cells[y * CT_SCENE_MAX_CELLS + x].cls = solid ? CT_CELL_SOLID : CT_CELL_FLOOR;
            }
        CHECK(frames_of(&s, 20) == 0, "case %d: a bed", k);
    }
    s3d_mesh_free(&m);
    s3d_mesh_free(&sp);
}

static void test_sprites(void)
{
    static ct_scene s;
    make_scene(&s);
    s.camera_x = 100;
    s.camera_y = 200;
    for (int e = 0; e < 128; e++)
        oam[2 * e] = 0xF0 << 8;   /* hidden */
    /* Entry 3: 16x16 at screen (40, 60); its object's foot is at screen
       (48, 74): 2 px above the sprite's bottom, so it is lifted 2 px. */
    oam[2 * 3] = (uint16_t)(60 << 8 | 40);
    oam[2 * 3 + 1] = 0x0002;
    oam[0x100 + 0] = 2 << 6;      /* entry 3: large */
    /* Entry 9: 8x8 at (10, 20), owned by nobody. */
    oam[2 * 9] = (uint16_t)(20 << 8 | 10);
    s.n_objects = 1;
    s.object[0] = (ct_scene_object){.x = 148, .y = 274, .facing = 1, .n_pieces = 1, .piece = {3}};
    s3d_mesh m = {0};
    s3d_params p = {3, 1.0f};
    int quads = s3d_build_sprites(&s, &p, &m);
    CHECK(quads == 4 + 1, "sprite quads %d", quads);
    /* Its top-left tile: x = camera + 40, top at 74 + 2 - 60 = 16 px up, at the foot's z. */
    CHECK(has_vertex(&m, 140, 16, 274.0f + 124 * 0.004f), "billboard top-left");
    CHECK(has_vertex(&m, 156, 0, 274.0f + 124 * 0.004f), "billboard foot");
    /* Unowned: stands at its own bottom (screen row 28 -> z = 228). */
    CHECK(has_vertex(&m, 110, 8, 228.0f + 118 * 0.004f), "unowned piece");
    CHECK((m.v[0].tile & S3D_OBJ) && ((m.v[0].tile >> S3D_NORMAL_SHIFT) & 7) == S3D_N_SPRITE,
          "sprite flags");
    s3d_mesh_free(&m);
}

/* ---- the world map ---- */

enum { WW = 48, WH = 32 };
static uint16_t wtiles[CT_SCENE_LAYERS][CT_SCENE_WORLD_STRIDE * WH];
static ct_scene_cell wcells[CT_SCENE_WORLD_STRIDE * WH];

static void make_world(ct_scene *s)
{
    memset(s, 0, sizeof *s);
    memset(vram, 0, sizeof vram);
    memset(wtiles, 0, sizeof wtiles);
    memset(wcells, 0, sizeof wcells);
    /* Tile 1 at $2000: color 1 everywhere. Palettes: 0 blue, 1 red-brown,
       2 green, 3 sand. */
    for (int k = 0; k < 8; k++)
        vram[0x2000 + 16 + k] = 0x00FF;
    cgram[1] = 31 << 10 | 6 << 5 | 4;
    cgram[17] = 4 << 10 | 10 << 5 | 24;
    cgram[33] = 4 << 10 | 22 << 5 | 6;
    cgram[49] = 16 << 10 | 22 << 5 | 26;
    for (int y = 0; y < WH; y++)
        for (int x = 0; x < WW; x++) {
            int water = x < 8, mtn = x >= 16 && x < 28 && y >= 8 && y < 22,
                forest = x >= 32 && x < 42 && y >= 10 && y < 20, shore = x == 8 || x == 9;
            int pal = water ? 0 : mtn ? 1 : forest ? 2 : shore ? 3 : 2;
            wtiles[1][y * CT_SCENE_WORLD_STRIDE + x] = (uint16_t)(pal << 10 | 1);
            wcells[y * CT_SCENE_WORLD_STRIDE + x].cls =
                water ? CT_CELL_WATER : mtn || forest || shore ? CT_CELL_SOLID : CT_CELL_FLOOR;
        }
    s->mode = CT_SCENE_WORLD;
    s->cell_px = 8;
    s->map_w = WW;
    s->map_h = WH;
    s->wrap = 1;
    for (int l = 0; l < CT_SCENE_LAYERS; l++)
        s->layer[l] = (ct_scene_layer){l < 2, l < 2 ? 4 : 2, 0x2000, 0, wtiles[l]};
    s->cells = wcells;
    s->vram = vram;
    s->cgram = cgram;
    s->oam = oam;
    s->obj_chr[0] = 0x1000;
    s->obj_chr[1] = 0x2000;
    s->obj_size[0] = 16;
    s->obj_size[1] = 32;
}

static void test_world(void)
{
    static ct_scene s;
    make_world(&s);
    s3d_mesh m = {0};
    int quads = s3d_build_world(&s, &m);
    CHECK(quads == WW * WH, "world quads %d", quads);   /* one per cell; BG1 is empty */
    CHECK(s3d_world_class(2, 5) == S3D_W_WATER && s3d_world_class(22, 15) == S3D_W_MOUNTAIN &&
              s3d_world_class(36, 15) == S3D_W_FOREST && s3d_world_class(9, 5) == S3D_W_SHORE &&
              s3d_world_class(12, 5) == S3D_W_FLOOR,
          "classes %d %d %d %d %d", s3d_world_class(2, 5), s3d_world_class(22, 15),
          s3d_world_class(36, 15), s3d_world_class(9, 5), s3d_world_class(12, 5));
    /* Water flat and lowest; the floor at 0; the mountain's middle high,
       its edge lower; the canopy a few px up. */
    float hw = s3d_world_height(20, 40), hf = s3d_world_height(100, 40);
    float hm = s3d_world_height(22 * 8, 15 * 8), he = s3d_world_height(16 * 8 + 2, 15 * 8);
    float hc = s3d_world_height(37 * 8, 15 * 8);
    CHECK(hw < -4 && fabsf(hf) < 0.01f && hm > 30 && he < hm - 10 && hc > 3 && hc < 12,
          "heights water %.1f floor %.1f mountain %.1f edge %.1f canopy %.1f", hw, hf, hm, he, hc);
    /* It wraps: west of x = 0 is the east edge (floor), and the water
       column next to it is still flat. */
    CHECK(fabsf(s3d_world_height(-4, 40) - s3d_world_height(WW * 8 - 4, 40)) < 0.01f, "wrap");
    int water = 0, raised = 0;
    for (int k = 0; k < m.nv; k += 4) {
        int n = (m.v[k].tile >> S3D_NORMAL_SHIFT) & 7;
        if (n == S3D_N_WATER) {
            water++;
            for (int j = 0; j < 4; j++)
                CHECK(fabsf(m.v[k + j].y - hw) < 0.01f, "water not flat");
        }
        raised += (m.v[k].tile & S3D_RAISED) != 0;
    }
    CHECK(water == 8 * WH, "water quads %d", water);
    CHECK(m.ni_floor / 6 + raised == quads && raised > 12 * 14, "raised %d", raised);

    /* The party: one 16x16 entry at its console place; the billboard lands
       on whole target pixels, 16 sprite px = 16 k target px. */
    for (int e = 0; e < 128; e++)
        oam[2 * e] = 0xF0 << 8;
    memset(&oam[0x100], 0, 16 * sizeof oam[0]);
    oam[2 * 7] = (uint16_t)(95 << 8 | 120);
    oam[2 * 7 + 1] = 0x010E;
    s.camera_x = 100;
    s.camera_y = 50;
    s.n_objects = 1;
    s.object[0] = (ct_scene_object){.x = 228, .y = 162, .n_pieces = 1, .piece = {7}};
    s3d_view v = {.eye = {228, 300, 162 + 250}, .at = {228, 0, 170}, .w = 1280, .h = 960,
                  .near = 50};
    float f[3] = {v.at[0] - v.eye[0], v.at[1] - v.eye[1], v.at[2] - v.eye[2]};
    float l = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    for (int k = 0; k < 3; k++)
        v.fwd[k] = f[k] / l;
    v.right[0] = 1;   /* fwd has no x */
    v.up[1] = -v.fwd[2];
    v.up[2] = v.fwd[1];
    v.focal = 0.5f * 960 / tanf(15.0f * 3.14159265f / 180.0f);
    s3d_mesh sp = {0};
    int n = s3d_build_world_sprites(&s, &v, 0, &sp);
    CHECK(n == 4, "sprite quads %d", n);
    float xs[16], ys[16];
    for (int k = 0; k < sp.nv && k < 16; k++) {
        float r[3] = {sp.v[k].x - v.eye[0], sp.v[k].y - v.eye[1], sp.v[k].z - v.eye[2]};
        float d = r[0] * v.fwd[0] + r[1] * v.fwd[1] + r[2] * v.fwd[2];
        xs[k] = 0.5f * v.w + v.focal * (r[0] * v.right[0] + r[1] * v.right[1] + r[2] * v.right[2]) / d;
        ys[k] = 0.5f * v.h - v.focal * (r[0] * v.up[0] + r[1] * v.up[1] + r[2] * v.up[2]) / d;
        CHECK(fabsf(xs[k] - roundf(xs[k])) < 0.01f && fabsf(ys[k] - roundf(ys[k])) < 0.01f,
              "corner %d off the pixel grid: %.3f %.3f", k, xs[k], ys[k]);
    }
    float w8 = xs[1] - xs[0], h8 = ys[2] - ys[0];
    CHECK(w8 >= 8 && fabsf(w8 - h8) < 0.01f && fmodf(w8, 8.0f) < 0.01f, "texel size %.2f x %.2f",
          w8, h8);
    s3d_mesh_free(&sp);
    s3d_mesh_free(&m);
}

int main(void)
{
    test_map();
    test_rooms();
    test_beds();
    test_sprites();
    test_world();
    if (fails)
        return 1;
    printf("scene3d: ok\n");
    return 0;
}
