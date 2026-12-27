// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Included by scene3d.frag and shadow3d.frag: asset packs' art on a quad
// (docs/ASSET-PACKS.md). The atlas is at binding PACK_AT, its entries at
// RECTS_AT.

layout(set = 2, binding = PACK_AT) uniform sampler2DArray uPackAtlas;   // trilinear
layout(std430, set = 2, binding = RECTS_AT) readonly buffer PackRects { uvec4 uPackRects[]; };
#include "packrect.glsl"

// S3D_PACKED: a whole picture (a pose), uv 0-8 across it; its entry is in
// bits 0-17.
bool tilePacked(uint tile) { return (tile & (1u << 26)) != 0u; }

// Where uv (0-8) of the entry r is in the atlas.
vec3 packAt(packRect r, vec2 uv)
{
    vec2 t = clamp(uv / 8.0 * r.size, vec2(0.5), r.size - 0.5);
    return vec3((r.at + t) / float(textureSize(uPackAtlas, 0).x), r.page);
}
