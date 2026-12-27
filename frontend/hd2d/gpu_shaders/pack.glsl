// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// upscale.frag's packColor(): asset packs' replacement art in the 2D picture
// (docs/ASSET-PACKS.md). Included by planes.glsl, after uLit; PACK_AT is the
// binding of the first of its four resources, and the including shader's
// Params has ivec4 uPack (x: this frame has a map, y: the behind G-buffer is
// real).
//
// The map says, per console pixel, which atlas entry replaces it (x: entry
// + 1, 0 none), the texel of the original piece it showed (y: u | v << 8),
// its flags (z: 4 H flip, 8 V flip, 32 color math, 64 a pose beyond the
// original's pixels) and the palette color it was drawn with (w: 15-bit).

layout(set = 2, binding = PACK_AT) uniform sampler2DArray uPackAtlas;   // trilinear
layout(set = 2, binding = PACK_AT + 1) uniform sampler2D uPackBehind;   // under transparent texels
layout(std430, set = 2, binding = PACK_AT + 2) readonly buffer PackMap { uvec2 uPackMap[]; };
layout(std430, set = 2, binding = PACK_AT + 3) readonly buffer PackRects { uvec4 uPackRects[]; };
#include "packrect.glsl"

// The picture's color at uv (0..1) with the replacement, if any, in place of
// orig. scale: output pixels per console pixel.
vec3 packColor(vec2 uv, vec2 scale, vec3 orig)
{
    ivec2 size = textureSize(uLit, 0);
    vec2 s = uv * vec2(size);
    ivec2 p = clamp(ivec2(floor(s)), ivec2(0), size - 1);
    vec2 f = clamp(s - vec2(p), 0.0, 1.0);
    uvec2 w = uPackMap[p.y * size.x + p.x];
    uvec4 m = uvec4(w.x & 0xFFFFu, w.x >> 16u, w.y & 0xFFFFu, w.y >> 16u);
    if (m.x == 0u || m.x > uint(uPackRects.length()))   // (over: the packs just changed)
        return orig;
    packRect r = packRectOf(uPackRects[m.x - 1u]);
    vec2 t = vec2(float(m.y & 255u) + ((m.z & 4u) != 0u ? 1.0 - f.x : f.x),
                  float(m.y >> 8u) + ((m.z & 8u) != 0u ? 1.0 - f.y : f.y));
    t = t / r.src * r.size;
    // Sharp where magnified (each replacement texel a crisp block, smooth
    // only at its edges), as the upscale does with console pixels.
    vec2 perTexel = scale * r.src / r.size;   // output pixels per replacement texel
    if (perTexel.x > 1.0) {
        vec2 base = floor(t), cd = t - base - 0.5;
        vec2 range = 0.5 - 0.5 / perTexel;
        t = base + 0.5 + (cd - clamp(cd, -range, range)) * perTexel;
    }
    t = clamp(t, vec2(0.5), r.size - 0.5);
    // Texels per output pixel: the mip level, so a big replacement drawn
    // small doesn't sparkle.
    float lod = max(log2(r.size.x / r.src.x / scale.x), 0.0);
    vec4 rep = textureLod(uPackAtlas, vec3((r.at + t) / float(textureSize(uPackAtlas, 0).x), r.page), lod);
    // What the console did to this pixel's palette color, done to the
    // replacement: a ratio (brightness and the lighting), or an offset
    // where color math added or subtracted another layer.
    uint c = m.w;
    vec3 pal = vec3(float(c & 31u), float((c >> 5u) & 31u), float((c >> 10u) & 31u)) / 31.0;
    vec3 lit = texelFetch(uLit, p, 0).rgb;
    vec3 col = (m.z & 32u) != 0u ? rep.rgb + (lit - pal)
                                 : (rep.rgb + 0.03) * ((lit + 0.03) / (pal + 0.03)) - 0.03;
    // (64: a pose's picture beyond the original's pixels: what is there shows under it)
    vec3 under = uPack.y != 0 && (m.z & 64u) == 0u ? texelFetch(uPackBehind, p, 0).rgb : orig;
    return mix(under, max(col, 0.0), rep.a);
}
