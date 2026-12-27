// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/scene3d.frag ported for a field
// map's floors, walls, roofs and sprites. Each quad names an 8x8 tile in VRAM
// (scene3d.h's packing), decoded here from the console's VRAM and CGRAM.
// Color 0 is transparent (discarded, so it hides nothing) except on the back layer's floor, where it is the
// backdrop. Lit relative to the sunlit floor, which keeps its colors, with
// the key light's shadow map, the point-light map and haze. Not ported yet:
// the world map, asset packs.
#version 450
#extension GL_GOOGLE_include_directive : require

#include "tile3d.glsl"

layout(set = 2, binding = 1) uniform sampler2D uCgram;      // 256 x 1, RGB
layout(set = 2, binding = 2) uniform sampler2D uLightMap;   // point lights, in the console's screen space
layout(set = 2, binding = 3) uniform sampler2DShadow uShadowMap;
layout(std140, set = 3, binding = 0) uniform Params {
    vec4 uLightDir;   // towards the key light
    vec4 uKey;
    vec4 uAmbient;
    vec4 uEye;
    vec4 uCam;        // xy: the game's camera, map px at the screen's top-left
    vec4 uFog;        // rgb, amount
    vec4 uDepth;      // focus distance, depth range, brightness, shadow amount
    vec4 uMisc;       // point lights, haze start, haze end, shadow texel
};

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec3 vWorld;
layout(location = 2) flat in uint vTile;
layout(location = 3) in vec4 vShadow;   // in the light's clip space
layout(location = 0) out vec4 oLit;   // rgb, the depth of field's depth (0.5 at the focus)
layout(location = 1) out vec4 oMat;   // as layers.frag's; a: normal index + 1, over 8 (0: a sprite)

const vec3 NORMALS[6] = vec3[6](vec3(0.0, 1.0, 0.0), vec3(0.0, 0.0, 1.0), vec3(1.0, 0.0, 0.0),
                                vec3(-1.0, 0.0, 0.0), vec3(0.0, 0.0, -1.0),
                                vec3(0.0, 0.5, 0.866));

float shadowAt(vec3 n, vec3 L)
{
    vec3 s = vShadow.xyz / vShadow.w;   // z is 0..1 already, y up
    s.xy = vec2(s.x, -s.y) * 0.5 + 0.5;
    if (any(lessThan(s.xy, vec2(0.0))) || any(greaterThan(s.xy, vec2(1.0))))
        return 1.0;
    float bias = 0.0015 + 0.003 * (1.0 - max(dot(n, L), 0.0));
    float t = uMisc.w, v = 0.0;
    for (int k = 0; k < 4; k++) {
        vec2 o = vec2(float(k & 1) - 0.5, float(k >> 1) - 0.5) * 1.5 * t;
        v += texture(uShadowMap, vec3(s.xy + o, s.z - bias));
    }
    return v * 0.25;
}

void main()
{
    int c = tileColor(vTile, vUV);
    if (tileClear(vTile, c))
        discard;
    bool obj = (vTile & (1u << 19)) != 0u;
    int pal = (obj ? 128 : 0) + int((vTile >> 15u) & 7u) * ((vTile & (1u << 18)) != 0u ? 4 : 16);
    vec3 col = texelFetch(uCgram, ivec2(c == 0 ? 0 : pal + c, 0), 0).rgb;

    int ni = min(int((vTile >> 20u) & 7u), 5);
    vec3 n = NORMALS[ni], L = normalize(uLightDir.xyz);
    float shade = 1.0 - uDepth.w * (1.0 - shadowAt(n, L));
    vec3 flat_ = uAmbient.rgb + uKey.rgb * max(L.y, 0.05);
    vec3 light = uAmbient.rgb * (ni == 0 ? 1.0 : 0.85) + uKey.rgb * max(dot(n, L), 0.0) * shade;
    vec3 rel = light / flat_;
    if (obj)
        rel = mix(vec3(shade), rel, 0.4);   // sprites: mostly their own shading
    vec3 lit = col * rel;

    // Point lights where the console drew this pixel (screen row = z - height).
    vec2 sp = vec2(vWorld.x - uCam.x, vWorld.z - vWorld.y - uCam.y) / vec2(256.0, 224.0);
    lit += col * texture(uLightMap, sp).rgb * uMisc.x;

    float dist = length(vWorld - uEye.xyz);
    lit = mix(lit, uFog.rgb, uFog.a * smoothstep(uMisc.y, uMisc.z, dist));
    lit *= uDepth.z;   // the console's brightness (fades)

    bool raised = (vTile & (1u << 24)) != 0u;
    oLit = vec4(lit, clamp(0.5 + (dist - uDepth.x) / uDepth.y, 0.0, 1.0));
    float cls = obj ? 4.0 : raised ? 3.0 : 2.0;
    oMat = vec4(0.0, obj ? 1.0 : 0.0, cls / 8.0, obj ? 0.0 : float(ni + 1) / 8.0);
}
