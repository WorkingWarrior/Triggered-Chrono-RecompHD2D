// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/gauss.frag ported, one direction of
// a 9-tap Gaussian (linear-sampling weights). The source is the target's size.
#version 450

layout(set = 2, binding = 0) uniform sampler2D uSrc;
layout(std140, set = 3, binding = 0) uniform Params {
    vec2 uDir;   // one texel step
};

layout(location = 0) out vec4 oColor;

void main()
{
    vec2 uv = gl_FragCoord.xy / vec2(textureSize(uSrc, 0));
    const float o1 = 1.3846153846, o2 = 3.2307692308;
    const float w0 = 0.2270270270, w1 = 0.3162162162, w2 = 0.0702702703;
    vec3 c = texture(uSrc, uv).rgb * w0;
    c += texture(uSrc, uv + uDir * o1).rgb * w1;
    c += texture(uSrc, uv - uDir * o1).rgb * w1;
    c += texture(uSrc, uv + uDir * o2).rgb * w2;
    c += texture(uSrc, uv - uDir * o2).rgb * w2;
    oColor = vec4(c, 1.0);
}
