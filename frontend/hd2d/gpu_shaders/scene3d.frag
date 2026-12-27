// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/scene3d.frag ported for a field
// map's floors, walls, roofs and sprites, and for the world map's ground
// (S3D_N_TERRAIN: its normal comes from the height map), water with a
// shimmer (S3D_N_WATER), entrance marks (S3D_N_WATER on a sprite), sprites,
// and its overlay layer (clouds): a plane blended over them, and the soft
// shadows it casts. Each quad names an 8x8 tile in VRAM (scene3d.h's
// packing), decoded here from the console's VRAM and CGRAM.
// Color 0 is transparent (discarded, so it hides nothing) except on the back
// layer's floor, where it is the backdrop. Lit relative to the sunlit floor, which keeps its colors, with
// the key light's shadow map, the point-light map and haze.
//
// Asset packs: a tile with a replacement shows the atlas's art, and so does a
// quad that is a whole picture (S3D_PACKED: a pose). With MODEL (model3d.frag:
// tools/embed_spirv.py), it draws a pack's model, with its own normals,
// texture and colors.
#version 450
#extension GL_GOOGLE_include_directive : require

#ifndef MODEL
#include "tile3d.glsl"
#endif

layout(set = 2, binding = 1) uniform sampler2D uCgram;      // 256 x 1, RGB
layout(set = 2, binding = 2) uniform sampler2D uLightMap;   // point lights, in the console's screen space
layout(set = 2, binding = 3) uniform sampler2DShadow uShadowMap;
layout(set = 2, binding = 4) uniform sampler2D uWorldNrm;   // the world map: a normal per tile corner, wrapping
layout(set = 2, binding = 5) uniform sampler2D uOverlayMap; // the overlay's tilemap words: r low, g high byte
#ifdef MODEL
#define MODEL_TEX 6
#define MODEL_SET 1
#include "model3d.glsl"
#else
#define PACK_AT 6
#define RECTS_AT 7
#include "tilepack.glsl"
// By (VRAM address / 8, palette, + 8 for sprites), 4096 a row, two to a word:
// 0: no replacement, else the atlas entry + 1.
layout(std430, set = 2, binding = 8) readonly buffer PackLut { uint uPackLut[]; };
#endif
layout(std140, set = 3, binding = 0) uniform Params {
    vec4 uLightDir;   // towards the key light; w: 1 with uPackLut
    vec4 uKey;
    vec4 uAmbient;
    vec4 uEye;
    vec4 uCam;        // xy: the game's camera, map px at the screen's top-left; z: 1 on the world map; w: 1 for the overlay plane
    vec4 uFog;        // rgb, amount
    vec4 uDepth;      // focus distance, depth range, brightness, shadow amount
    vec4 uMisc;       // point lights, haze start, haze end, shadow texel
    vec4 uOverlay;    // the overlay: scroll, size, px
    vec4 uCloud;      // its height, opacity, shadow amount (0: none)
    vec4 uCloudClear; // xy: where it thins out (over the player); z: its tiles' VRAM address;
                      // w: seconds, for the water and the marks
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

#ifndef MODEL
// What a quad's tile looks like at uv (0-8 px, flips applied): rgb, and
// a < 0.5 where it is transparent.
vec4 tileTexel(uint tile, vec2 uv)
{
    // Derivatives here, where the control flow is still uniform.
    vec2 duvx = dFdx(uv), duvy = dFdy(uv);
    bool whole = tilePacked(tile);
    uint e = whole ? (tile & 0x3FFFFu) + 1u : 0u;
    if (!whole && uLightDir.w > 0.5) {
        uint row = ((tile >> 15u) & 7u) + ((tile & (1u << 19)) != 0u ? 8u : 0u);
        uint i = row * 4096u + ((tile & 0x7FFFu) >> 3u);
        e = (uPackLut[i >> 1u] >> ((i & 1u) * 16u)) & 0xFFFFu;
    }
    if (e > uint(uPackRects.length())) {   // the packs just changed
        if (whole)
            return vec4(0.0);
        e = 0u;
    }
    if (e != 0u) {
        packRect r = packRectOf(uPackRects[e - 1u]);
        vec2 s = r.size / 8.0 / float(textureSize(uPackAtlas, 0).x);
        vec4 rep = textureGrad(uPackAtlas, packAt(r, uv), duvx * s, duvy * s);
        if (!whole && rep.a < 0.5 && (tile & (1u << 23)) != 0u)   // the back floor: the backdrop
            return vec4(texelFetch(uCgram, ivec2(0, 0), 0).rgb, 1.0);
        return rep;
    }
    int c = tileColor(tile, uv);
    if (tileClear(tile, c))
        return vec4(0.0);
    int pal = ((tile & (1u << 19)) != 0u ? 128 : 0) +
              int((tile >> 15u) & 7u) * ((tile & (1u << 18)) != 0u ? 4 : 16);
    return vec4(texelFetch(uCgram, ivec2(c == 0 ? 0 : pal + c, 0), 0).rgb, 1.0);
}

// The overlay's color at p (map px), 2 bpp; a = 0: nothing there.
vec4 overlayTexel(vec2 p)
{
    vec2 q = mod(p + uOverlay.xy, uOverlay.zw);
    ivec2 t = ivec2(floor(q / 8.0));
    uvec2 b = uvec2(texelFetch(uOverlayMap, t, 0).rg * 255.0 + 0.5);
    uint e = b.x | b.y << 8;
    uint tile = ((uint(uCloudClear.z) + (e & 0x3FFu) * 8u) & 0x7FFFu) |
                ((e >> 10u) & 7u) << 15u | (1u << 18u);
    vec2 uv = q - vec2(t) * 8.0;
    if ((e & 0x4000u) != 0u)
        uv.x = 8.0 - uv.x;
    if ((e & 0x8000u) != 0u)
        uv.y = 8.0 - uv.y;
    return tileTexel(tile, uv);
}
#endif

void main()
{
#ifdef MODEL
    const bool obj = false;
    vec4 tex = modelTexel(vUV);
    if (tex.a < 0.5)
        discard;
    vec3 col = tex.rgb;
    vec3 n = normalize(vNrm);
    if (dot(n, uEye.xyz - vWorld) < 0.0)   // a face seen from behind: lit as its other side
        n = -n;
    // The nearest of the fixed normals, for the ambient occlusion.
    int ni = n.y > 0.7 ? 0 : abs(n.x) > abs(n.z) ? (n.x > 0.0 ? 2 : 3) : (n.z > 0.0 ? 1 : 4);
    float amb = mix(0.85, 1.0, clamp(n.y, 0.0, 1.0));
#else
    if (uCam.w > 0.5) {   // the overlay plane: blended over (alpha: its opacity)
        vec4 o = overlayTexel(vWorld.xz);
        if (o.a < 0.5)
            discard;
        vec3 l = mix(o.rgb, uFog.rgb, uFog.a * 0.5 * smoothstep(uMisc.y, uMisc.z, length(vWorld - uEye.xyz)));
        float a = uCloud.y * mix(0.25, 1.0, smoothstep(24.0, 72.0, distance(vWorld.xz, uCloudClear.xy)));
        oLit = vec4(l * uDepth.z, a);
        oMat = vec4(0.0, 0.0, 2.0 / 8.0, a);
        return;
    }
    bool obj = (vTile & (1u << 19)) != 0u;
    int ni = int((vTile >> 20u) & 7u);
    if (obj && ni == 7) {   // an entrance mark: a pulsing diamond
        vec2 d = abs(vUV - 4.0);
        float r = d.x + d.y, pulse = 0.5 + 0.5 * sin(uCloudClear.w * 2.5);
        if (r > 2.5 + 0.5 * pulse || r < 1.0 + 0.5 * pulse)
            discard;
        oLit = vec4(vec3(1.0, 0.86, 0.5) * (0.85 + 0.3 * pulse) * uDepth.z, 0.5);
        oMat = vec4(0.0, 0.0, 2.0 / 8.0, 0.0);
        return;
    }
    vec4 tex = tileTexel(vTile, vUV);
    if (tex.a < 0.5)
        discard;
    vec3 col = tex.rgb;

    if (uCam.z > 0.5 && obj && (vTile & (1u << 25)) != 0u) {   // captions: flat over the picture, as the UI
        oLit = vec4(col * uDepth.z, 0.5);
        oMat = vec4(1.0, 0.0, 5.0 / 8.0, 0.0);
        return;
    }
    vec3 n = ni == 7 ? vec3(0.0, 1.0, 0.0) : NORMALS[min(ni, 5)];
    if (ni == 6)
        n = normalize(textureLod(uWorldNrm, (vWorld.xz / 8.0 + 0.5) / vec2(textureSize(uWorldNrm, 0)),
                                 0.0).rgb * 2.0 - 1.0);
    float amb = ni == 0 || ni >= 6 ? 1.0 : 0.85;
#endif
    vec3 L = normalize(uLightDir.xyz);
    float shade = 1.0 - uDepth.w * (1.0 - shadowAt(n, L));
#ifndef MODEL
    if (uCloud.z > 0.0) {   // the clouds' shadows, soft: four taps where the sun's ray meets them
        vec2 q = vWorld.xz + L.xz / max(L.y, 0.2) * (uCloud.x - vWorld.y);
        shade *= 1.0 - uCloud.z * 0.25 * (overlayTexel(q + vec2(-4.0, -3.0)).a + overlayTexel(q + vec2(4.0, -3.0)).a +
                                          overlayTexel(q + vec2(-3.0, 4.0)).a + overlayTexel(q + vec2(3.0, 4.0)).a);
    }
#endif
    vec3 flat_ = uAmbient.rgb + uKey.rgb * max(L.y, 0.05);
    vec3 light = uAmbient.rgb * amb + uKey.rgb * max(dot(n, L), 0.0) * shade;
    vec3 rel = light / flat_;
    if (obj)
        rel = mix(vec3(shade), rel, 0.4);   // sprites: mostly their own shading
    vec3 lit = col * rel;
    if (ni == 7) {   // water: a slow swell, and glints that twinkle, on the console's pixels
        float time = uCloudClear.w;
        vec2 p = floor(vWorld.xz);
        float w = sin(p.x * 0.05 + time * 0.9 + 1.5 * sin(p.y * 0.04 + time * 0.3)) *
                  sin(p.y * 0.06 - time * 0.7);
        lit *= 1.0 + 0.035 * w;
        vec2 cell = floor(p / 3.0);
        float h = fract(sin(dot(cell, vec2(12.9898, 78.233))) * 43758.5453);
        float tw = pow(max(sin(time * 1.7 + h * 40.0), 0.0), 24.0) * step(0.93, fract(h * 7.31));
        lit += vec3(0.22, 0.26, 0.3) * tw * shade * (0.6 + 0.4 * w);
    }

    // Point lights where the console drew this pixel (screen row = z - height).
    vec2 sp = vec2(vWorld.x - uCam.x, vWorld.z - vWorld.y - uCam.y) / vec2(256.0, 224.0);
    lit += col * texture(uLightMap, sp).rgb * uMisc.x;

    float dist = length(vWorld - uEye.xyz);
    lit = mix(lit, uFog.rgb, uFog.a * smoothstep(uMisc.y, uMisc.z, dist));
    lit *= uDepth.z;   // the console's brightness (fades)

    bool raised = (vTile & (1u << 24)) != 0u;
    oLit = vec4(lit, clamp(0.5 + (dist - uDepth.x) / uDepth.y, 0.0, 1.0));
    float cls = obj ? 4.0 : raised ? 3.0 : 2.0;
    // The ground's normal as the nearest of ssao.frag's (up unless steep);
    // water gets no occlusion (it would darken under every shore).
    int ao = ni;
    if (ni == 6)
        ao = n.y > 0.7 ? 0 : abs(n.x) > abs(n.z) ? (n.x > 0.0 ? 2 : 3) : (n.z > 0.0 ? 1 : 4);
    oMat = vec4(0.0, obj ? 1.0 : 0.0, cls / 8.0, obj || ni == 7 ? 0.0 : float(min(ao, 5) + 1) / 8.0);
}
