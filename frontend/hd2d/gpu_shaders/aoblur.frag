// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/aoblur.frag ported, one direction of
// the ambient occlusion's bilateral blur: 5 taps, weighted 1/2 1 1 1 1/2 (it
// averages ssao.frag's 4-texel pattern out exactly) and by how close their
// depth is. Taps that get no occlusion don't count.
#version 450

layout(set = 2, binding = 0) uniform sampler2D uSrc;
layout(std140, set = 3, binding = 0) uniform Params {
    ivec2 uDir;   // one texel along the blur
};

layout(location = 0) out vec2 oAo;

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy), last = textureSize(uSrc, 0) - 1;
    vec2 c = texelFetch(uSrc, p, 0).rg;
    if (c.r < 0.0) {
        oAo = c;
        return;
    }
    float sum = c.r, wsum = 1.0;
    for (int k = 1; k <= 2; k++) {
        float g = k == 2 ? 0.5 : 1.0;
        for (int s = -1; s <= 1; s += 2) {
            vec2 t = texelFetch(uSrc, clamp(p + uDir * (k * s), ivec2(0), last), 0).rg;
            float dz = (t.g - c.g) * 120.0;   // weight halved 1.3% of the view distance apart
            float w = t.r < 0.0 ? 0.0 : g / (1.0 + dz * dz);
            sum += t.r * w;
            wsum += w;
        }
    }
    oAo = vec2(sum / wsum, c.g);
}
