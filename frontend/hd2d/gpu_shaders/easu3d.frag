// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/fsr_easu.frag ported, the 3D view at
// a render scale below 1 brought up to the picture's size with FSR 1's EASU,
// before the UI goes on top. The ambient occlusion goes on here too. Out:
// the color through FSR's reversible tonemap, a = 0 (the UI pass writes 1).
#version 450
#extension GL_GOOGLE_include_directive : require
#include "../../../third_party/fidelityfx/ffx_fsr1_cas.glsl"

layout(set = 2, binding = 0) uniform sampler2D uSrc;      // render size: rgb, a = depth
layout(set = 2, binding = 1) uniform sampler2D uSrcMat;   // render size, nearest: a = normal
layout(set = 2, binding = 2) uniform sampler2D uAoTex;    // ao.glsl
layout(std140, set = 3, binding = 0) uniform Params {
    vec4 uCon0;   // FsrEasuCon's con0: input / output size, and the offset
    vec2 uPic;    // this pass's target
    float uAo;    // ambient occlusion's strength (0: off)
};

layout(location = 0) out vec4 oLit;

#include "ao.glsl"

vec4 tap(ivec2 p) { return texelFetch(uSrc, clamp(p, ivec2(0), textureSize(uSrc, 0) - 1), 0); }

void main()
{
    vec2 pp = floor(gl_FragCoord.xy) * uCon0.xy + uCon0.zw;
    vec2 fp = floor(pp);
    ivec2 f = ivec2(fp);
    vec2 fr = pp - fp;
    vec4 tf = tap(f), tg = tap(f + ivec2(1, 0)), tj = tap(f + ivec2(0, 1)), tk = tap(f + ivec2(1, 1));
    vec3 c = FsrEasuF(fr,
                      tap(f + ivec2(0, -1)).rgb, tap(f + ivec2(1, -1)).rgb,
                      tap(f + ivec2(-1, 0)).rgb, tf.rgb, tg.rgb, tap(f + ivec2(2, 0)).rgb,
                      tap(f + ivec2(-1, 1)).rgb, tj.rgb, tk.rgb, tap(f + ivec2(2, 1)).rgb,
                      tap(f + ivec2(0, 2)).rgb, tap(f + ivec2(1, 2)).rgb);
    vec2 uv = gl_FragCoord.xy / uPic;
    float depth = mix(mix(tf.a, tg.a, fr.x), mix(tj.a, tk.a, fr.x), fr.y);
    c *= aoDim(uv, depth, texture(uSrcMat, uv).a, uAo);
    oLit = vec4(FsrSrtmF(c), 0.0);
}
