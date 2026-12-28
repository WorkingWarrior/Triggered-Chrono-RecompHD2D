/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * HD text (runtime/module.h ct_text): the characters of the dialogue box,
 * line by line, for a renderer that draws them with the player's font.
 * A game patch (funcs.toml `patch`) on the text engine's glyph routine
 * notes each glyph it draws, and changes nothing; ct_game_text gives them
 * at the frame edge with where the box's lines are in VRAM. The
 * interpreter doesn't call patches (--interp-only has no HD text).
 *
 * The text engine (bank $C2, direct page $0200; docs/SCENE.md):
 * Text_EngineTick ($C25823) runs Text_DecodeLoop ($C258B2), which reads the
 * string at [$31]: bytes $A0-$FF are glyphs, smaller ones control codes
 * (names, numbers, line breaks, waits) and dictionary substrings at
 * $DEFA00, which come back through the same loop. Each glyph goes through
 * Text_EmitGlyph ($C25DC4): the code in $35, the pen's x in $34 (px),
 * drawn into a canvas at [$10] ($14 low nibble 0: 2 bits per pixel, else
 * 4), the glyph count in $17. The glyph is 12 x 12 px of the font at
 * $FF2060 (left 8 columns) and $FF3860 (the other 4), 2 planes; its
 * advance comes from the width table at $C260E6.
 *
 * The dialogue box (bank $C0, direct page $0100): Dialog_RenderRequest
 * ($C020F2) renders into the canvas at $7EF000, one line of 32 x 2 tiles
 * (Dialog_InitWindowArea clears it, Text_DrawGlyphRow2bpp's column table
 * at $C25FE6 puts tile column c at byte 16c for c < 16 and 512 + 16(c-16)
 * after, the lower tile row 256 bytes on), glyph rows from 4 px down. The
 * line, 0-3, is $0131 (a new page starts again at 0); it goes to VRAM
 * tiles $100 + 64 * line of BG3's characters ($5000 in the field), which
 * Dialog_BuildTextAreaTilemap ($C02B78) lays out in that order. The
 * glyphs are color 3 with a shadow of color 1 of BG3's palette 2.
 *
 * The notes are this process's, not the console's: a save state doesn't
 * hold them, and one loaded in the middle of a page brings lines whose
 * glyphs were drawn unseen. Loading one drops the notes, and a line that
 * wasn't seen from its first glyph, or has a glyph missed since, is read
 * back from its tiles in VRAM, as the frame shown has them, until the box
 * draws it anew (read_line). Only a line that the font's glyphs make up to
 * the last pixel is taken; any other is given empty, which leaves the
 * console's glyphs on the screen.
 *
 * The character for each glyph code is the game's text encoding (which
 * code is which letter), not its font: the glyphs themselves are drawn
 * from the ROM only by the console. */
#include <string.h>

#include "bus.h"
#include "cpu.h"
#include "module.h"
#include "sched.h"

int ct_patch_text_glyph(CPU *cpu);
int ct_game_text(ct_text *out);
void ct_game_text_loaded(void);

enum {
    T_CANVAS = 0x0210,    /* WRAM: long pointer to the canvas */
    T_FORMAT = 0x0214,    /* low nibble: 0 = 2 bits per pixel */
    T_COUNT = 0x0217,     /* glyphs drawn into this line so far */
    T_PEN = 0x0234,       /* the pen's x, px */
    T_CODE = 0x0235,      /* the glyph's code */
    D_LINE = 0x0131,      /* the dialogue box's line, 0-3 */
    WIDTHS = 0x0260E6,    /* ROM offset: advance per glyph code - $A0 */
    FONT_LEFT = 0x3F2060, /* ROM offset: 24 bytes per code, 12 rows of 2 planes */
    FONT_RIGHT = 0x3F3860,/* the same per two codes, the even one in the high nibbles */
    SPACE = 0xEF,         /* the space's code */
    CHR_BG3 = 0x5000,     /* VRAM word address of BG3's characters in the field */
    LINE_TILES = 0x100,   /* the box's first line's first tile */
};

enum { LINE_PX = 8 * CT_TEXT_COLS, GLYPH_W = 12, GLYPH_H = 12, GLYPH_TOP = 4,
       LINE_WORDS = 8 * CT_TEXT_COLS * CT_TEXT_ROWS };

typedef struct {
    uint8_t n;
    uint8_t code[CT_TEXT_GLYPHS];
    uint8_t x[CT_TEXT_GLYPHS];
} noted;

static struct {
    noted t;
    uint8_t screen;       /* not seen whole: t is what VRAM has, as of tiles[] */
    uint8_t have_tiles;
    uint16_t tiles[LINE_WORDS];
} lines[CT_TEXT_LINES];

static void line_new(unsigned l)   /* the box starts it: seen from here on */
{
    lines[l].t.n = 0;
    lines[l].screen = 0;
}

static void line_unseen(unsigned l)
{
    if (lines[l].screen)
        return;
    lines[l].t.n = 0;
    lines[l].screen = 1;
    lines[l].have_tiles = 0;
}

/* The text encoding: glyph code - $A0 to Unicode. */
static uint32_t to_unicode(uint8_t code)
{
    static const uint16_t punct[] = {
        '!', '?', '/', 0x201C, 0x201D, ':', '&', '(', ')', 0x2019, '.', ',', '=', '-',
        '+', '%', 0x266A, ' ', 0x2661, 0x2026, 0x221E, '#',
    };
    if (code < 0xA0)
        return 0;
    unsigned i = code - 0xA0u;
    if (i < 26)
        return 'A' + i;
    if (i < 52)
        return 'a' + (i - 26);
    if (i < 62)
        return '0' + (i - 52);
    i -= 62;
    return i < sizeof punct / sizeof punct[0] ? punct[i] : 0;
}

/* A state was loaded (module.h): the lines noted are another moment's. */
void ct_game_text_loaded(void)
{
    for (unsigned l = 0; l < CT_TEXT_LINES; l++) {
        lines[l].screen = 0;   /* (another line's tiles till now) */
        line_unseen(l);
    }
}

static uint8_t advance(uint8_t code)
{
    return code >= 0xA0 ? bus_rom()[WIDTHS + code - 0xA0] : 0;
}

/* ---- a line read back from its tiles ----
   A column of pixels is 24 bits: plane 0's 12 rows, then plane 1's. The
   glyphs are drawn over each other with OR, so that one fits at x if it has
   no pixel the line lacks. */
typedef struct {
    uint8_t code, adv, first, ink;   /* first: its first column with a pixel; ink: its pixels */
    uint32_t col[GLYPH_W];
} glyph;

static glyph font[0x100 - 0xA0];
static int n_font;

static void font_read(void)
{
    const uint8_t *rom = bus_rom();
    for (unsigned code = 0xA0; code < 0x100; code++) {
        glyph *g = &font[n_font];
        memset(g, 0, sizeof *g);
        g->code = (uint8_t)code;
        g->adv = advance((uint8_t)code);
        for (int r = 0; r < GLYPH_H; r++)
            for (int p = 0; p < 2; p++) {
                unsigned left = rom[FONT_LEFT + 24 * code + 2 * (unsigned)r + (unsigned)p];
                unsigned right = rom[FONT_RIGHT + 24 * (code / 2) + 2 * (unsigned)r + (unsigned)p];
                unsigned row = left << 4 | (code & 1 ? right & 15 : right >> 4);
                for (int x = 0; x < GLYPH_W; x++)
                    if (row >> (GLYPH_W - 1 - x) & 1) {
                        g->col[x] |= 1u << (r + p * GLYPH_H);
                        g->ink++;
                    }
            }
        while (g->first < GLYPH_W && !g->col[g->first])
            g->first++;
        if (g->first < GLYPH_W && g->adv)   /* not a blank */
            n_font++;
    }
}

typedef struct {
    uint32_t want[LINE_PX + GLYPH_W];   /* the line; no pixel past its right edge */
    int budget;                         /* glyphs still to try: noise ends too */
    noted *t;
} reading;

/* Glyphs from the pen on that make up the rest of the line, on top of what
   those before it drew (have). 1 if there are. */
static int read_from(reading *r, int pen, const uint32_t have[GLYPH_W])
{
    /* The next pixel not there yet; the columns before it are complete. */
    int c = pen;
    while (c < LINE_PX && r->want[c] == (c < pen + GLYPH_W ? have[c - pen] : 0))
        c++;
    if (c >= LINE_PX)
        return 1;
    const int n = r->t->n;
    uint8_t tried[sizeof font / sizeof font[0]] = {0};
    for (;;) {
        /* The likeliest first: at the pen or whole spaces after it, then the
           one with the most pixels (a part of another letter has fewer). */
        int best = -1, best_v = -1;
        const int space = advance(SPACE);
        for (int k = 0; k < n_font; k++) {
            const int gap = c - font[k].first - pen;
            if (tried[k] || gap < 0)
                continue;
            int v = font[k].ink + (!gap || (space && gap % space == 0) ? 0x200 : 0);
            if (v > best_v)
                best = k, best_v = v;
        }
        if (best < 0 || r->budget-- <= 0)
            return 0;
        tried[best] = 1;
        const glyph *g = &font[best];
        const int x = c - g->first, next = x + g->adv;
        uint32_t all[2 * GLYPH_W] = {0};   /* from x on */
        int ok = 1;
        for (int k = 0; k < GLYPH_W && ok; k++) {
            const int before = x + k - pen;
            all[k] = g->col[k] | (before < GLYPH_W ? have[before] : 0);
            ok = !(all[k] & ~r->want[x + k]) && (k >= g->adv || all[k] == r->want[x + k]);
        }
        for (int k = GLYPH_W; k < g->adv && ok; k++)   /* (an advance wider than the cell) */
            ok = x + k >= LINE_PX || !r->want[x + k];
        if (!ok)
            continue;
        int m = n;
        if (x > pen && m < CT_TEXT_GLYPHS) {   /* the words' breaks matter, not how many spaces */
            r->t->code[m] = SPACE;
            r->t->x[m++] = (uint8_t)pen;
        }
        if (m >= CT_TEXT_GLYPHS)
            return 0;
        r->t->code[m] = g->code;
        r->t->x[m++] = (uint8_t)x;
        r->t->n = (uint8_t)m;
        if (read_from(r, next, all + (g->adv < GLYPH_W ? g->adv : GLYPH_W)))
            return 1;
        r->t->n = (uint8_t)n;
    }
}

/* Line l's glyphs from the words of its tiles, upper row first; none unless
   they account for every pixel. */
static void read_line(noted *t, const uint16_t tiles[LINE_WORDS])
{
    static reading r;
    static const uint32_t none[GLYPH_W];
    memset(&r, 0, sizeof r);
    t->n = 0;
    for (int c = 0; c < CT_TEXT_COLS; c++)
        for (int y = 0; y < 8 * CT_TEXT_ROWS; y++) {
            unsigned w = tiles[(y / 8 * CT_TEXT_COLS + c) * 8 + y % 8];
            if (w && y < GLYPH_TOP)
                return;   /* not the box's text */
            for (int x = 0; w && x < 8; x++)
                r.want[8 * c + x] |= (uint32_t)((w >> (7 - x) & 1) |
                                                (w >> (15 - x) & 1) << GLYPH_H) << (y - GLYPH_TOP);
        }
    if (!n_font)
        font_read();
    r.budget = 4000;
    r.t = t;
    if (!read_from(&r, 0, none))
        t->n = 0;
}

/* Is the glyph about to be drawn the one after line l's last noted? A
   missed one (drawn before a load, or by the interpreter) leaves both the
   count and the pen elsewhere; the pen alone may be moved by the string. */
static int follows(unsigned l, const uint8_t *w)
{
    unsigned n = lines[l].screen ? 0 : lines[l].t.n;
    return n && (w[T_COUNT] == n ||
                 w[T_PEN] == (uint8_t)(lines[l].t.x[n - 1] + advance(lines[l].t.code[n - 1])));
}

int ct_patch_text_glyph(CPU *cpu)
{
    (void)cpu;
    const uint8_t *w = bus_wram();
    if (w[T_CANVAS] != 0x00 || w[T_CANVAS + 1] != 0xF0 || w[T_CANVAS + 2] != 0x7E ||
        (w[T_FORMAT] & 0x0F))
        return 0;   /* not the dialogue box's canvas */
    unsigned l = w[D_LINE] & 3;
    if (w[T_COUNT] == 0) {   /* a line starts again: on line 0, a new page */
        for (unsigned k = l; k < (l ? l + 1 : CT_TEXT_LINES); k++)
            line_new(k);
    } else if (!follows(l, w)) {   /* its beginning is unknown: from the screen */
        for (unsigned k = l; k < (l ? l + 1 : CT_TEXT_LINES); k++)
            line_unseen(k);
        return 0;
    }
    noted *t = &lines[l].t;
    if (t->n < CT_TEXT_GLYPHS) {
        t->code[t->n] = w[T_CODE];
        t->x[t->n] = w[T_PEN];
        t->n++;
    }
    return 0;   /* the routine itself runs as translated */
}

int ct_game_text(ct_text *out)
{
    out->layer = 2;   /* BG3 */
    out->fg = 3;
    out->shadow = 1;
    out->n_lines = CT_TEXT_LINES;
    const sched_vmem *vm = sched_prov_mem();   /* the frame shown's */
    for (int l = 0; l < CT_TEXT_LINES; l++) {
        ct_text_line *o = &out->line[l];
        o->cols = CT_TEXT_COLS;
        o->rows = CT_TEXT_ROWS;
        o->top = GLYPH_TOP;
        o->height = GLYPH_H;
        for (int c = 0; c < CT_TEXT_COLS; c++) {
            unsigned t = LINE_TILES + 64u * (unsigned)l + (c < 16 ? (unsigned)c : 32u + (c - 16u));
            o->chr[0][c] = (uint16_t)(CHR_BG3 + 8 * t);
            o->chr[1][c] = (uint16_t)(CHR_BG3 + 8 * (t + 16));
        }
        if (lines[l].screen && vm) {
            uint16_t now[LINE_WORDS];
            for (int c = 0; c < CT_TEXT_COLS * CT_TEXT_ROWS; c++)
                memcpy(now + 8 * c,
                       vm->vram + (o->chr[c / CT_TEXT_COLS][c % CT_TEXT_COLS] & 0x7FF8),
                       8 * sizeof now[0]);
            if (!lines[l].have_tiles || memcmp(now, lines[l].tiles, sizeof now)) {
                memcpy(lines[l].tiles, now, sizeof now);
                lines[l].have_tiles = 1;
                read_line(&lines[l].t, now);
            }
        }
        const noted *t = &lines[l].t;
        o->n = t->n;
        for (int k = 0; k < o->n; k++) {
            uint8_t code = t->code[k];
            o->g[k].ch = to_unicode(code);
            o->g[k].x = t->x[k];
            o->g[k].w = advance(code);
        }
    }
    return 0;
}
