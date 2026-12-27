// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/bright.frag ported, the bloom
// source. Pixels above a brightness threshold (soft knee), with the UI
// masked out; uThreshold < 0 copies the source. The source is the picture as
// the present pass upscales it (uPic set), or a smaller target (uPic 0).
#version 450
#extension GL_GOOGLE_include_directive : require
#include "sharp.glsl"

layout(set = 2, binding = 0) uniform sampler2D uLit;   // linear: the lit picture, or the target
layout(set = 2, binding = 1) uniform sampler2D uMat;   // nearest: r = UI
layout(set = 2, binding = 2) uniform sampler2D uLitBack;   // linear: the background plane
layout(std140, set = 3, binding = 0) uniform Params {
    vec2 uSize;         // this pass's target
    vec2 uPic;          // the picture in output pixels
    float uThreshold;
    vec4 uTilt;         // planes.glsl
    ivec4 uPack;        // pack.glsl
};

layout(location = 0) out vec4 oColor;
layout(location = 1) out vec4 oPlain;   // unmasked, for the side fill (if there is a target)

#define PACK_AT 3
#include "planes.glsl"

vec3 at(vec2 uv)
{
    if (uPic.x <= 0.0)
        return texture(uLit, uv).rgb;
    // The nearest picture pixel, as bright.frag.
    vec4 s, b, m;
    planes((floor(uv * uPic) + 0.5) / uPic, uPic / vec2(textureSize(uLit, 0)), uTilt.xyz, s, b, m);
    return s.rgb;
}

void main()
{
    vec2 uv = gl_FragCoord.xy / uSize;
    // 4-tap box: this pass also reduces the resolution.
    vec2 t = 0.5 / (uPic.x > 0.0 ? uPic : vec2(textureSize(uLit, 0)));
    vec3 c = 0.25 * (at(uv + vec2(-t.x, -t.y)) + at(uv + vec2(t.x, -t.y)) +
                     at(uv + vec2(-t.x, t.y)) + at(uv + vec2(t.x, t.y)));
    oPlain = vec4(c, 1.0);
    if (uThreshold < 0.0) {
        oColor = vec4(c, 1.0);
        return;
    }
    float ui = matAt(uv, uTilt.xyz).r;
    float l = max(c.r, max(c.g, c.b));
    float knee = 0.2;
    float soft = clamp(l - uThreshold + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee + 1e-4);
    float w = max(soft, l - uThreshold) / max(l, 1e-4);
    oColor = vec4(c * w * (1.0 - ui), 1.0);
}
