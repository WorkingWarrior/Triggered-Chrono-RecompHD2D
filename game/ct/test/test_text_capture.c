/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * HD text's glyph notes (game/ct/text.c) across a state load: a line is
 * given only when all of it was seen. No ROM: the memory is made up, with
 * every advance 7 px.
 *
 * usage: test_text_capture */
#include "bus.h"
#include "harness.h"
#include "module.h"

int ct_patch_text_glyph(CPU *cpu);
int ct_game_text(ct_text *out);
void ct_game_text_loaded(void);

static uint8_t ram[0x20000], rom[0x400000];
uint8_t *bus_wram(void) { return ram; }
const uint8_t *bus_rom(void) { return rom; }

static ct_text t;

/* The engine draws glyphs a..b-1 of line l; seen: through the patch. */
static void draw(int l, int a, int b, int seen)
{
    for (int k = a; k < b; k++) {
        ram[0x0131] = (uint8_t)l;
        ram[0x0217] = (uint8_t)k;
        ram[0x0234] = (uint8_t)(7 * k);
        ram[0x0235] = (uint8_t)(0xA0 + k);
        if (seen)
            ct_patch_text_glyph(NULL);
    }
    ct_game_text(&t);
}

int main(void)
{
    ram[0x0211] = 0xF0, ram[0x0212] = 0x7E;
    memset(rom + 0x0260E6, 7, 0x60);

    draw(0, 0, 12, 1);
    draw(1, 0, 5, 1);
    CHECK(t.line[0].n == 12 && t.line[1].n == 5 && t.line[1].g[4].ch == 'E', "a page as drawn");

    /* A state from the middle of another page's line 1, at the very count
       this page's line 1 has. */
    ct_game_text_loaded();
    ct_game_text(&t);
    CHECK(!t.line[0].n && !t.line[1].n, "loaded: the old page's lines are gone");
    draw(1, 5, 9, 1);
    CHECK(!t.line[0].n && !t.line[1].n, "loaded: a line begun before stays the console's");
    draw(2, 0, 6, 1);
    CHECK(!t.line[1].n && t.line[2].n == 6, "the next line is whole again");
    draw(0, 0, 8, 1);
    CHECK(t.line[0].n == 8 && !t.line[2].n, "so is the next page");

    /* Glyphs the interpreter drew. */
    draw(1, 0, 3, 1);
    draw(1, 3, 5, 0);
    draw(1, 5, 9, 1);
    CHECK(t.line[0].n == 8 && !t.line[1].n, "a line with a hole stays the console's");
    draw(0, 0, 2, 0);
    draw(0, 2, 6, 1);
    CHECK(!t.line[0].n, "a page whose first glyphs were missed: no old lines");

    /* The string moves the pen inside a line. */
    draw(0, 0, 4, 1);
    ram[0x0217] = 4, ram[0x0234] = 100;
    ct_patch_text_glyph(NULL);
    ct_game_text(&t);
    CHECK(t.line[0].n == 5 && t.line[0].g[4].x == 100, "a moved pen is no hole");
    return th_report("text_capture");
}
