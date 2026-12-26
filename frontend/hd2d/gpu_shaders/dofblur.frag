// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/dofblur.frag ported, one direction
// of the depth-of-field blur, both planes at once. Background: the radius
// follows the center's blur amount and each sample is weighted by its own,
// so sharp pixels don't bleed into blurred ones. Foreground: by its row's.
#version 450
#extension GL_GOOGLE_include_directive : require
#include "dof.glsl"

layout(set = 2, binding = 0) uniform sampler2D uSrc;   // background: rgb, a = blur amount
layout(set = 2, binding = 1) uniform sampler2D uFg;    // foreground: premultiplied, a = coverage
layout(std140, set = 3, binding = 0) uniform Params {
    vec4 uFocus;     // dof.glsl
    vec4 uDof;
    vec2 uDir;       // one texel step along the blur direction
    float uRadius;   // max radius in texels
};

layout(location = 0) out vec4 oBg;
layout(location = 1) out vec4 oFg;

const int N = 7;
// Taps per side for a blur of radius r texels: up to N, but only enough to
// keep them TAP_GAP texels apart (closer adds little, as the samples
// are bilinear), so small blurs cost less.
const float TAP_GAP = 1.75;
int tapsFor(float r) { return clamp(int(ceil(r / TAP_GAP)), 2, N); }

void main()
{
    vec2 uv = gl_FragCoord.xy / vec2(textureSize(uSrc, 0));
    vec4 c = texture(uSrc, uv);
    float r = c.a * uRadius;
    if (r < 0.25) {
        oBg = c;
    } else {
        vec3 sum = vec3(0.0);
        float wsum = 0.0;
        int n = tapsFor(r);
        for (int k = -n; k <= n; k++) {
            float t = float(k) / float(n);
            vec4 s = texture(uSrc, uv + uDir * (t * r));
            float g = exp(-2.5 * t * t);
            float w = g * (0.08 + s.a);
            sum += s.rgb * w;
            wsum += w;
        }
        oBg = vec4(sum / wsum, c.a);
    }

    float rf = cocAt(uv.y, uDof.z, uFocus, uDof.xyz) * uRadius;
    if (rf < 0.25) {
        oFg = texture(uFg, uv);
    } else {
        vec4 sum = vec4(0.0);
        float wsum = 0.0;
        int n = tapsFor(rf);
        for (int k = -n; k <= n; k++) {
            float t = float(k) / float(n);
            float g = exp(-2.5 * t * t);
            sum += texture(uFg, uv + uDir * (t * rf)) * g;
            wsum += g;
        }
        oFg = sum / wsum;
    }
}
