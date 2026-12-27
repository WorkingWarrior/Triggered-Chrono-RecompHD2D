// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/scene3d.frag's SHADOW_PASS ported.
// What stands up, into the key light's shadow map: only the cut-out test, so
// walls and sprites cast the shape of their drawn pixels.
#version 450
#extension GL_GOOGLE_include_directive : require

#include "tile3d.glsl"

layout(location = 0) in vec2 vUV;
layout(location = 2) flat in uint vTile;

void main()
{
    if (tileClear(vTile, tileColor(vTile, vUV)))
        discard;
}
