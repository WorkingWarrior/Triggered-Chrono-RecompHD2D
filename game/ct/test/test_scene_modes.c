/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What the module says is on the screen (game/ct/scene.c, world_scene.c):
 * the kind of view from the NMI vector, and the world map's camera, on the
 * party and panning away from it, over the map's edges and with the scroll
 * cut to 10 bits. No ROM: the memory is made up. */
#include "bus.h"
#include "harness.h"
#include "module.h"

int ct_game_scene(ct_scene *out);

static uint8_t ram[0x20000];
uint8_t *bus_wram(void) { return ram; }
const uint8_t *bus_rom(void) { return ram; }

static uint16_t oam[272];

static void put16(unsigned a, int v)
{
    ram[a] = (uint8_t)v;
    ram[a + 1] = (uint8_t)(v >> 8);
}

static void vector(uint32_t handler)
{
    ram[0x500] = 0x5C;
    put16(0x501, (int)(handler & 0xFFFF));
    ram[0x503] = (uint8_t)(handler >> 16);
}

/* One world map frame: the party at px, py, the view's corner at cx, cy (which
   may be past an edge), and the scroll's bits the game keeps. */
static ct_scene world(int px, int py, int cx, int cy, unsigned bits)
{
    static ct_scene s;
    memset(&s, 0, sizeof s);
    vector(0xC2015E);
    put16(0x0100, 0x1F0);
    put16(0x0283, px);
    put16(0x0285, py);
    put16(0x0020, (int)((unsigned)cx & bits));
    put16(0x0026, (int)((unsigned)cy & bits));
    put16(0x00E3, (cx - (cx & 7)) / 8);
    put16(0x00E7, (cy - (cy & 7)) / 8);
    memset(oam, 0, sizeof oam);
    for (int e = 0; e < 128; e++)
        oam[2 * e] = 0xF000;
    int x = px - cx - 8, y = py - cy - 17;
    if (x > -16 && x < 256 && y >= 0 && y < 184) {
        oam[2 * 7] = (uint16_t)(y << 8 | (x & 0xFF));
        if (x < 0)
            oam[0x100] = 1 << 14;
    }
    s.oam = oam;
    s.mode = 0xEE;
    CHECK(ct_game_scene(&s) == 0 && s.mode == CT_SCENE_WORLD, "mode %d", s.mode);
    return s;
}

static void camera(const char *what, const ct_scene *s, int x, int y, int pieces)
{
    CHECK(s->camera_x == x && s->camera_y == y, "%s: camera %d,%d, not %d,%d", what,
          (int)s->camera_x, (int)s->camera_y, x, y);
    /* (the party's sprite is nobody else's) */
    CHECK(s->object[0].n_pieces == pieces && s->n_objects == 1, "%s: %d pieces, %d objects", what,
          s->object[0].n_pieces, s->n_objects);
}

int main(void)
{
    ct_scene s;
    memset(&s, 0, sizeof s);
    vector(0xC2840E);
    CHECK(ct_game_scene(&s) == 0 && s.mode == CT_SCENE_UI, "menus: mode %d", s.mode);
    vector(0xD1E77C);
    CHECK(ct_game_scene(&s) && s.mode == CT_SCENE_OTHER, "a battle: mode %d", s.mode);

    static const unsigned bits[2] = {0xFFFF, 0x03FF};
    for (int k = 0; k < 2; k++) {
        unsigned b = bits[k];
        s = world(440, 280, 312, 168, b);
        camera("on the party", &s, 312, 168, 1);
        s = world(1400, 900, 1272, 788, b);
        camera("on the party, past 1024", &s, 1272, 788, 1);
        s = world(40, 60, -88, -52, b);
        camera("on the party, over the left and top edges", &s, 1448, 972, 1);
        /* The scroll a step ahead of the party's position, its sprite in the middle. */
        s = world(440, 280, 315, 170, b);
        s.oam = oam;
        oam[2 * 7] = 95 << 8 | 120;
        CHECK(!ct_game_scene(&s), "half a step");
        camera("half a step", &s, 315, 170, 1);
        CHECK(s.object[0].x == 443 && s.object[0].y == 282, "drawn in the middle: %d,%d",
              (int)s.object[0].x, (int)s.object[0].y);
        /* The flyover's start, px by px away from the party (as in the game,
           frames 2004-2016): no jump. */
        for (int d = 0, last = 0; d < 12; d++) {
            s = world(504, 448, 376, 336 - d, b);
            CHECK(s.camera_x == 376 && (!d || s.camera_y == last - 1), "pan %d: %d,%d", d,
                  (int)s.camera_x, (int)s.camera_y);
            last = s.camera_y;
        }
        s = world(440, 280, 392, 188, b);
        camera("panning, the party in view", &s, 392, 188, 1);
        s = world(440, 280, 900, 500, b);
        camera("panning, the party out of view", &s, 900, 500, 0);
        s = world(440, 280, 1130, 700, b);
        camera("panning past 1024", &s, 1130, 700, 0);
        s = world(440, 280, 1500, 1000, b);
        camera("panning across the right and bottom edges", &s, 1500, 1000, 0);
        s = world(440, 280, -70, 600, b);
        camera("panning over the left edge", &s, 1466, 600, 0);
    }
    /* The camera in tiles says something else: the scroll as it is. */
    world(440, 280, 900, 500, 0xFFFF);
    put16(0x00E3, 0);
    s.oam = NULL;
    CHECK(ct_game_scene(&s) == 0 && s.camera_x == 900 && s.camera_y == 500, "scroll alone: %d,%d",
          (int)s.camera_x, (int)s.camera_y);
    return th_report("scene_modes");
}
