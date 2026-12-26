// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Included by the passes that read the picture at the output's scale.

// upscale.frag's: crisp pixels, smooth only on the edge between two. scale:
// output pixels per texel.
vec2 sharpUV(vec2 uv, vec2 size, vec2 scale)
{
    vec2 texel = uv * size;
    vec2 base = floor(texel);
    vec2 centerDist = fract(texel) - 0.5;
    vec2 range = 0.5 - 0.5 / scale;
    vec2 f = (centerDist - clamp(centerDist, -range, range)) * scale + 0.5;
    return (base + f) / size;
}
