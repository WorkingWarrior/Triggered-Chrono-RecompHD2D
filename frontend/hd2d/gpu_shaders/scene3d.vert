// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/scene3d.vert ported, the map's mesh
// (scene3d.h): one 8x8 tile per quad, in world space (map pixels, y up).
#version 450

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in uint aTile;
layout(std140, set = 1, binding = 0) uniform Camera {
    mat4 uMVP;
};

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec3 vWorld;
layout(location = 2) flat out uint vTile;

void main()
{
    vUV = aUV;
    vWorld = aPos;
    vTile = aTile;
    gl_Position = uMVP * vec4(aPos, 1.0);
}
