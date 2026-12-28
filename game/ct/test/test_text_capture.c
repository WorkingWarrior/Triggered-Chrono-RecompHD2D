/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * HD text's glyph notes (game/ct/text.c) across a state load: a line not
 * seen whole is read back from its tiles, or not given. No ROM: the memory
 * is made up; at first every advance is 7 px and there is no VRAM, then
 * there is a made-up font and a line drawn with it as the console does.
 *
 * usage: test_text_capture */
#include "bus.h"
#include "harness.h"
#include "module.h"
#include "sched.h"

int ct_patch_text_glyph(CPU *cpu);
int ct_game_text(ct_text *out);
void ct_game_text_loaded(void);

static uint8_t ram[0x20000], rom[0x400000];
uint8_t *bus_wram(void) { return ram; }
const uint8_t *bus_rom(void) { return rom; }

static sched_vmem vmem;
static int have_vmem;
const sched_vmem *sched_prov_mem(void) { return have_vmem ? &vmem : NULL; }

static ct_text t;

/* ---- the made-up font: strokes of color 3, a shadow of color 1 to their
   right and below, which reaches into the next glyph's cell ---- */
static void font_dot(int code, int x, int y, int c)
{
    if (x > 11 || y > 11)
        return;
    for (int p = 0; p < 2; p++)
        if (c >> p & 1) {
            if (x < 8)
                rom[0x3F2060 + 24 * code + 2 * y + p] |= (uint8_t)(0x80 >> x);
            else
                rom[0x3F3860 + 24 * (code / 2) + 2 * y + p] |=
                    (uint8_t)((code & 1 ? 8 : 0x80) >> (x - 8));
        }
}

static void font_make(void)
{
    uint32_t rnd = 1;
    for (int code = 0xA0; code < 0xF4; code++) {
        int w = 3 + (code * 5) % 9;   /* 3-11 px */
        rom[0x0260E6 + code - 0xA0] = (uint8_t)(code == 0xEF ? 4 : w + 1);
        if (code == 0xEF)
            continue;
        for (int y = 0; y < 11; y++)
            for (int x = 0; x < w; x++) {
                rnd = rnd * 1103515245u + 12345u;
                /* "l" is "E"'s left stroke: a part of another letter. */
                int on = code == 0xA0 + 37 ? !x
                         : code == 0xA4 ? !x || y == 0 || y == 5 || y == 10 : (rnd >> 16) % 3 == 0;
                if (on || (!x && !y)) {
                    font_dot(code, x, y, 3);
                    font_dot(code, x + 1, y + 1, 1);
                }
            }
    }
}

static int code_of(char c)
{
    return 0xA0 + (c == ' ' ? 79 : c >= 'a' ? c - 'a' + 26 : c - 'A');
}

/* Color c into line l of VRAM, over what is there. */
static void vram_dot(int l, int x, int y, int c)
{
    int col = x / 8;
    int tile = 0x100 + 64 * l + (col < 16 ? col : 32 + col - 16) + y / 8 * 16;
    vmem.vram[0x5000 + 8 * tile + y % 8] |=
        (uint16_t)(((c & 1) | (c >> 1) << 8) << (7 - x % 8));
}

static void vram_text(int l, int pen, const char *s)
{
    memset(vmem.vram + 0x5000 + 8 * (0x100 + 64 * l), 0, 64 * 16);
    for (; *s; pen += rom[0x0260E6 + code_of(*s++) - 0xA0])
        for (int y = 0; y < 12; y++)
            for (int x = 0; x < 12 && pen + x < 256; x++) {
                int k = code_of(*s), c = 0;
                for (int p = 0; p < 2; p++) {
                    int b = x < 8 ? rom[0x3F2060 + 24 * k + 2 * y + p] >> (7 - x)
                                  : rom[0x3F3860 + 24 * (k / 2) + 2 * y + p] >>
                                        ((k & 1 ? 3 : 7) - (x - 8));
                    c |= (b & 1) << p;
                }
                vram_dot(l, pen + x, 4 + y, c);
            }
}

/* Line l as text, the pen where each glyph is. */
static int line_is(int l, int pen, const char *s)
{
    int n = 0;
    ct_game_text(&t);
    if (pen && t.line[l].n)   /* an indent is a space */
        n++;
    for (; *s; s++, n++) {
        int w = rom[0x0260E6 + code_of(*s) - 0xA0];
        if (n >= t.line[l].n || t.line[l].g[n].ch != (uint32_t)*s || t.line[l].g[n].x != pen ||
            t.line[l].g[n].w != w)
            return 0;
        pen += w;
    }
    return t.line[l].n == n;
}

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
    /* Lines drawn unseen, with the frame's VRAM to read. */
    memset(ram + 0x0200, 0, 0x100);
    ram[0x0211] = 0xF0, ram[0x0212] = 0x7E;
    memset(rom + 0x0260E6, 0, 0x60);
    font_make();
    ct_game_text_loaded();
    CHECK(line_is(0, 0, ""), "loaded: no frame yet, nothing given");
    have_vmem = 1;
    vram_text(0, 0, "The quick brown fox jumps");
    vram_text(1, 6, "Ell lE over the lazy");
    vram_text(2, 0, "Hal");
    CHECK(line_is(0, 0, "The quick brown fox jumps"), "loaded: line 0 from the screen");
    CHECK(line_is(1, 6, "Ell lE over the lazy"), "an indent, and a letter that is part of another");
    CHECK(line_is(2, 0, "Hal") && line_is(3, 0, ""), "a line half written, an empty one");
    ram[0x0131] = 2, ram[0x0217] = 3, ram[0x0234] = 99, ram[0x0235] = 0xA0;
    ct_patch_text_glyph(NULL);
    vram_text(2, 0, "Half");
    CHECK(line_is(2, 0, "Half"), "it is read again as it is written on");
    vmem.vram[0x5000 + 8 * 0x100 + 7] ^= 0x0100;
    CHECK(line_is(0, 0, "") && line_is(1, 6, "Ell lE over the lazy"), "one pixel off: not given");
    uint32_t rnd = 7;
    for (int k = 0; k < 64 * 8; k++)
        if (k % 8 > 3 || k / 8 % 32 >= 16)
            rnd = rnd * 1103515245u + 12345u, vmem.vram[0x5A00 + k] = (uint16_t)(rnd >> 16);
    CHECK(line_is(1, 0, ""), "noise: not given");
    draw(0, 0, 2, 1);
    CHECK(t.line[0].n == 2 && line_is(2, 0, ""), "a new page seen: the old one's lines are gone");
    return th_report("text_capture");
}
