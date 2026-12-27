// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/scene3d.frag's SHADOW_PASS ported.
// What stands up, into the key light's shadow map: only the cut-out test, so
// walls and sprites cast the shape of their drawn pixels. With MODEL
// (modelshadow.frag: tools/embed_spirv.py), an asset pack's model.
#version 450
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec2 vUV;
#ifdef MODEL
#define MODEL_TEX 0
#define MODEL_SET 0
#include "model3d.glsl"

void main()
{
    if (modelTexel(vUV).a < 0.5)
        discard;
}
#else
#include "tile3d.glsl"
#define PACK_AT 1
#define RECTS_AT 2
#include "tilepack.glsl"

layout(std140, set = 3, binding = 0) uniform Params {
    ivec4 uWorld;   // x: 1 on the world map, where water and captions cast none
};
layout(location = 2) flat in uint vTile;

void main()
{
    if (uWorld.x != 0 && (((vTile >> 20u) & 7u) == 7u || ((vTile >> 19u) & 65u) == 65u))
        discard;   // S3D_N_WATER; S3D_OBJ and S3D_OVERHEAD
    if (tilePacked(vTile)) {
        uint e = vTile & 0x3FFFFu;
        if (e >= uint(uPackRects.length()))   // the packs just changed
            discard;
        packRect r = packRectOf(uPackRects[e]);
        if (textureLod(uPackAtlas, packAt(r, vUV), 0.0).a < 0.5)
            discard;
    } else if (tileClear(vTile, tileColor(vTile, vUV))) {
        discard;
    }
}
#endif
