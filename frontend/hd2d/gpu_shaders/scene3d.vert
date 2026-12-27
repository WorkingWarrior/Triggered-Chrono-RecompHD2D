// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/scene3d.vert ported, the map's mesh
// (scene3d.h): one 8x8 tile per quad, in world space (map pixels, y up).
// uMVP is the camera's, or the key light's for the shadow map. uOffset moves
// the whole mesh (a wrapping world map's neighbouring copies).
#version 450

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in uint aTile;
layout(std140, set = 1, binding = 0) uniform Camera {
    mat4 uMVP;
    mat4 uLightMVP;
    vec4 uOffset;   // xyz
};

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec3 vWorld;
layout(location = 2) flat out uint vTile;
layout(location = 3) out vec4 vShadow;

void main()
{
    vec3 pos = aPos + uOffset.xyz;
    vUV = aUV;
    vWorld = pos;
    vTile = aTile;
    vShadow = uLightMVP * vec4(pos, 1.0);
    gl_Position = uMVP * vec4(pos, 1.0);
}
