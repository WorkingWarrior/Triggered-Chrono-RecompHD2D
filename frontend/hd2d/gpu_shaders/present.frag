// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c), pass 4, at the output size: upscale.frag's
// sharp bilinear upscale with the tilt, and final.frag's depth of field,
// bloom, side fill, grade, vignette, grain, message and debug views. The UI
// is put back sharp and ungraded, and HD text goes over it.
#version 450
#extension GL_GOOGLE_include_directive : require
#include "sharp.glsl"
#include "dof.glsl"

layout(set = 2, binding = 0) uniform sampler2D uLit;    // linear: lit picture, a = depth
layout(set = 2, binding = 1) uniform sampler2D uMat;    // nearest: r = UI, b = class / 8
layout(set = 2, binding = 2) uniform sampler2D uOrig;   // nearest: the console's frame
layout(set = 2, binding = 3) uniform sampler2D uOsd;    // nearest: message mask
layout(set = 2, binding = 4) uniform sampler2D uBloomA; // linear: quarter size
layout(set = 2, binding = 5) uniform sampler2D uBloomB; // linear: eighth size
layout(set = 2, binding = 6) uniform sampler2D uLitBack;   // linear: the background plane
layout(set = 2, binding = 7) uniform sampler2D uDof;       // linear, half size: it blurred, a = amount
layout(set = 2, binding = 8) uniform sampler2D uFgDof;     // linear, half size: the foreground blurred
layout(set = 2, binding = 9) uniform sampler2D uSoft;      // linear, eighth size: soft copy for the sides
layout(set = 2, binding = 10) uniform sampler2D uAoTex;    // ao.glsl
layout(set = 2, binding = 11) uniform sampler2D uText;     // linear, premultiplied
layout(std140, set = 3, binding = 0) uniform Params {
    vec4 uRect;       // picture rectangle in output pixels: x, y, w, h (top-left origin)
    vec4 uOsdRect;    // the message's
    float uExposure, uSaturation, uContrast, uVignette;
    float uGrain, uSplit, uTime, uOsdAlpha;   // uOsdAlpha 0: no message
    int uEffects, uDebug;   // uDebug: 0 off, 1 classes, 2 depth, 3 blur amount,
                            // 4 split compare, 5 background plane
    float uBloom;
    float uSideDim;   // 0: no side fill, black bars
    vec4 uFocus;      // dof.glsl
    vec4 uDof3;
    vec4 uTilt;       // planes.glsl; w: ambient occlusion (0: off)
    vec4 uSharp;      // sharpen.glsl: mode, amount
    vec4 uTextRect;   // the HD text's; w 0: none
    ivec4 uPack;      // pack.glsl
};

layout(location = 0) out vec4 oColor;

#define PACK_AT 12
#include "planes.glsl"
#include "ao.glsl"
#include "../../../third_party/fidelityfx/ffx_fsr1_cas.glsl"
#include "sharpen.glsl"

float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

vec3 classColor(float c)
{
    int k = int(c * 8.0 + 0.5);
    if (k == 0) return vec3(0.1, 0.1, 0.3);   // backdrop
    if (k == 1) return vec3(0.2, 0.4, 0.8);   // far
    if (k == 2) return vec3(0.2, 0.7, 0.3);   // ground
    if (k == 3) return vec3(0.9, 0.6, 0.1);   // foreground
    if (k == 4) return vec3(1.0, 0.2, 0.6);   // actor
    return vec3(1.0, 1.0, 1.0);               // UI
}

vec3 grade(vec3 c, vec2 uv)
{
    // Exposure, then a soft shoulder: identity below 0.7 (blacks stay
    // black), highlights roll off smoothly instead of clipping.
    c *= uExposure;
    const float k = 0.7;
    vec3 over = max(c - k, 0.0);
    c = min(c, vec3(k)) + (1.0 - k) * (1.0 - exp(-over / (1.0 - k)));
    // Contrast around mid grey.
    c = mix(vec3(0.5), c, uContrast);
    // Saturation.
    float l = luma(c);
    c = mix(vec3(l), c, uSaturation);
    // Split toning: tint the shadows and the highlights.
    float t = smoothstep(0.0, 1.0, l);
    c *= mix(vec3(0.92, 0.98, 1.08), vec3(1.06, 1.0, 0.9), t) * uSplit + vec3(1.0 - uSplit);
    // Vignette.
    vec2 d = (uv - 0.5) * vec2(1.15, 1.0);
    c *= 1.0 - uVignette * smoothstep(0.35, 0.95, length(d));
    return c;
}

vec3 shade(vec2 fc)
{
    vec2 uv = (fc - uRect.xy) / uRect.zw;   // picture coordinates, 0..1 inside
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0)))) {
        if (uSideDim <= 0.0)
            return vec3(0.0);
        // Side fill: the soft copy mirrored at the picture's edge (a blurred
        // reflection, not stretched edge columns), dimmed with distance.
        // Bars above and below (a tall window) mirror and fade the same
        // way, in picture heights, not the edge row smeared down the bar.
        vec2 q = uv;
        float out_ = max(max(-uv.x, uv.x - 1.0), max(-uv.y, uv.y - 1.0));
        q.x = uv.x < 0.0 ? -uv.x * 0.7 : uv.x > 1.0 ? 1.0 - (uv.x - 1.0) * 0.7 : uv.x;
        q.y = uv.y < 0.0 ? -uv.y * 0.7 : uv.y > 1.0 ? 1.0 - (uv.y - 1.0) * 0.7 : uv.y;
        q = clamp(q, vec2(0.002), vec2(0.998));
        // A 9-tap disc on top of the soft copy's blur: no visible blobs.
        vec2 r = 2.5 / vec2(textureSize(uSoft, 0));
        vec3 c = texture(uSoft, q).rgb * 0.2;
        for (int k = 0; k < 8; k++) {
            float a = float(k) * 0.785398;
            c += texture(uSoft, clamp(q + vec2(cos(a), sin(a)) * r, vec2(0.002), vec2(0.998))).rgb * 0.1;
        }
        c *= uSideDim;
        float fade = 1.0 - smoothstep(0.0, 0.35, out_);
        return c * (0.35 + 0.65 * fade);
    }
    vec4 scene, back, mat;
    planes(uv, uRect.zw / vec2(textureSize(uLit, 0)), uTilt.xyz, scene, back, mat);
    if (uSharp.x > 0.5)   // (3D: one plane)
        scene.rgb = back.rgb = sharpened(scene.rgb, uv, mat.r, uSharp.xy, upscaled(uTilt.xyz));
    float dim = aoDim(uv, scene.a, mat.a, uTilt.w);
    scene.rgb *= dim;
    back.rgb *= dim;
    if (uDebug == 1)
        return mix(classColor(mat.b), scene.rgb, 0.35);
    if (uDebug == 2)
        return vec3(scene.a);
    if (uDebug == 3)
        return vec3(texture(uDof, uv).a);
    if (uDebug == 5)
        return back.rgb;
    if (uDebug == 4 && uv.x < 0.5) {
        float line_ = 1.0 - step(1.5 / uRect.z, abs(uv.x - 0.5));
        return mix(texture(uOrig, uv).rgb, vec3(1.0), line_);
    }
    if (uEffects == 0 || mat.r > 0.5)   // effects off, or UI: the plain upscaled picture
        return scene.rgb;
    // The background plane, blurred by its own amount, then the foreground
    // plane over it: sharp in focus, else its blurred copy, whose soft edge
    // lets the background through.
    vec4 dof = texture(uDof, uv);
    vec3 bg = mix(back.rgb, dof.rgb, smoothstep(0.0, 0.6, dof.a));
    vec4 fg = vec4(scene.rgb * back.a, back.a);
    float fgBlur = smoothstep(0.0, 0.6, cocAt(uv.y, uDof3.z, uFocus, uDof3.xyz));
    if (fgBlur > 0.0)   // rows in focus skip the read
        fg = mix(fg, texture(uFgDof, uv), fgBlur);
    vec3 c = bg * (1.0 - fg.a) + fg.rgb;
    c += uBloom * (texture(uBloomA, uv).rgb * 0.6 + texture(uBloomB, uv).rgb * 0.8);
    c = grade(c, uv);
    c += (hash(fc + fract(uTime) * 61.0) - 0.5) * uGrain;
    return clamp(c, 0.0, 1.0);
}

void main()
{
    vec2 fc = gl_FragCoord.xy;
    vec3 c = shade(fc);
    if (uTextRect.w > 0.0) {
        vec2 o = (fc - uTextRect.xy) / uTextRect.zw;
        if (all(greaterThanEqual(o, vec2(0.0))) && all(lessThan(o, vec2(1.0)))) {
            vec4 t = texture(uText, o);
            c = c * (1.0 - t.a) + t.rgb;
        }
    }
    if (uOsdAlpha > 0.0) {   // white text on a dimmed box, fading out
        vec2 o = (fc - uOsdRect.xy) / uOsdRect.zw;
        if (all(greaterThanEqual(o, vec2(0.0))) && all(lessThan(o, vec2(1.0)))) {
            float m = texture(uOsd, o).r;
            c = mix(c, mix(c * 0.3, vec3(1.0), m), uOsdAlpha);
        }
    }
    oColor = vec4(c, 1.0);
}
