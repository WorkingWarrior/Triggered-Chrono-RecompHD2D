// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c), pass 2, at the output size: upscale.frag's
// sharp bilinear upscale and final.frag's grade, vignette, grain, message
// and debug views. The UI is put back sharp and ungraded. Not ported yet:
// depth of field, bloom, tilt, side fill (the bars are black), HD text.
#version 450

layout(set = 2, binding = 0) uniform sampler2D uLit;    // linear: lit picture, a = depth
layout(set = 2, binding = 1) uniform sampler2D uMat;    // nearest: r = UI, b = class / 8
layout(set = 2, binding = 2) uniform sampler2D uOrig;   // nearest: the console's frame
layout(set = 2, binding = 3) uniform sampler2D uOsd;    // nearest: message mask
layout(std140, set = 3, binding = 0) uniform Params {
    vec4 uRect;       // picture rectangle in output pixels: x, y, w, h (top-left origin)
    vec4 uOsdRect;    // the message's
    float uExposure, uSaturation, uContrast, uVignette;
    float uGrain, uSplit, uTime, uOsdAlpha;   // uOsdAlpha 0: no message
    int uEffects, uDebug;   // uDebug: 0 off, 1 classes, 2 depth, 4 split compare
};

layout(location = 0) out vec4 oColor;

float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

// upscale.frag's: crisp pixels, smooth only on the edge between two.
vec2 sharpUV(vec2 uv, vec2 size, vec2 scale)
{
    vec2 texel = uv * size;
    vec2 base = floor(texel);
    vec2 centerDist = fract(texel) - 0.5;
    vec2 range = 0.5 - 0.5 / scale;
    vec2 f = (centerDist - clamp(centerDist, -range, range)) * scale + 0.5;
    return (base + f) / size;
}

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
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
        return vec3(0.0);
    vec2 size = vec2(textureSize(uLit, 0));
    vec4 scene = texture(uLit, sharpUV(uv, size, uRect.zw / size));
    vec4 mat = texture(uMat, uv);
    if (uDebug == 1)
        return mix(classColor(mat.b), scene.rgb, 0.35);
    if (uDebug == 2)
        return vec3(scene.a);
    if (uDebug == 4 && uv.x < 0.5) {
        float line_ = 1.0 - step(1.5 / uRect.z, abs(uv.x - 0.5));
        return mix(texture(uOrig, uv).rgb, vec3(1.0), line_);
    }
    if (uEffects == 0 || mat.r > 0.5)   // effects off, or UI: the plain upscaled picture
        return scene.rgb;
    vec3 c = grade(scene.rgb, uv);
    c += (hash(fc + fract(uTime) * 61.0) - 0.5) * uGrain;
    return clamp(c, 0.0, 1.0);
}

void main()
{
    vec2 fc = gl_FragCoord.xy;
    vec3 c = shade(fc);
    if (uOsdAlpha > 0.0) {   // white text on a dimmed box, fading out
        vec2 o = (fc - uOsdRect.xy) / uOsdRect.zw;
        if (all(greaterThanEqual(o, vec2(0.0))) && all(lessThan(o, vec2(1.0)))) {
            float m = texture(uOsd, o).r;
            c = mix(c, mix(c * 0.3, vec3(1.0), m), uOsdAlpha);
        }
    }
    oColor = vec4(c, 1.0);
}
