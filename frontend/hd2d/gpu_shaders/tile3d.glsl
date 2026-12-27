// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Included by scene3d.frag and shadow3d.frag: a quad's 8x8 tile, decoded
// from the console's VRAM (scene3d.h's packing).

layout(set = 2, binding = 0) uniform sampler2D uVram;   // 256 x 128 words: r low, g high byte

uint vramAt(uint a)
{
    uvec2 b = uvec2(texelFetch(uVram, ivec2(int(a & 255u), int((a >> 8u) & 127u)), 0).rg * 255.0 + 0.5);
    return b.x | b.y << 8;
}

// The tile's color index (0-15) at pixel p of it.
int colorIndex(uint tile, ivec2 p)
{
    uint addr = tile & 0x7FFFu;
    uint w0 = vramAt(addr + uint(p.y));
    int sh = 7 - p.x;
    int c = int((w0 >> uint(sh)) & 1u) | int((w0 >> uint(sh + 8)) & 1u) << 1;
    if ((tile & (1u << 18)) == 0u) {   // 4 bpp: planes 2 and 3 eight words on
        uint w1 = vramAt(addr + 8u + uint(p.y));
        c |= int((w1 >> uint(sh)) & 1u) << 2 | int((w1 >> uint(sh + 8)) & 1u) << 3;
    }
    return c;
}

// The same at uv (0-8 px, flips applied).
int tileColor(uint tile, vec2 uv) { return colorIndex(tile, clamp(ivec2(floor(uv)), ivec2(0), ivec2(7))); }

// Color 0 is transparent, except on the back layer's floor.
bool tileClear(uint tile, int c) { return c == 0 && (tile & (1u << 23)) == 0u; }
