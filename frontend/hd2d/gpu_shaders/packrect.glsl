// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// An asset pack's atlas entry: eight 16-bit numbers (hd2d_pack_atlas's), two
// to a word, the first one low.

struct packRect {
    float page;
    vec2 at, size;   // texels
    vec2 src;        // the original piece's size, console pixels
};

packRect packRectOf(uvec4 w)
{
    uvec4 l = w & 0xFFFFu, h = w >> 16u;   // page, y, h, src h; x, w, src w, -
    return packRect(float(l.x), vec2(float(h.x), float(l.y)), vec2(float(h.y), float(l.z)),
                    vec2(float(h.z), float(l.w)));
}
