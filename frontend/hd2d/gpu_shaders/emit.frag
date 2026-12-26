// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c), pass 0, at a quarter of the console's size:
// shaders/emit.frag ported, the light sources found in the frame (flames,
// lamps, windows, magic; never the UI). Blurred by gauss.frag, it is the
// point-light map layers.frag reads. Keep it the same as the original.
#version 450

layout(set = 2, binding = 0) uniform sampler2D uColor;    // B8G8R8A8: .rgb is RGB
layout(set = 2, binding = 1) uniform sampler2D uLayer;    // R8_UNORM: layers.frag's layerAt
layout(std140, set = 3, binding = 0) uniform Params {
    float uThreshold;   // brightness above which a pixel emits
    int uUiZ;           // z level treated as UI, -1: none
};

layout(location = 0) out vec4 oColor;

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

void main()
{
    ivec2 size = textureSize(uColor, 0);
    ivec2 base = ivec2(gl_FragCoord.xy) * 4;
    // Brightness of the surroundings (a 24x24 window, every 3rd pixel):
    // a light source stands out from it; a sunlit field doesn't.
    float local = 0.0;
    for (int dy = -10; dy <= 11; dy += 3)
        for (int dx = -10; dx <= 11; dx += 3)
            local += luma(texelFetch(uColor, clamp(base + ivec2(dx, dy), ivec2(0), size - 1), 0).rgb);
    local /= 64.0;
    vec3 sum = vec3(0.0);
    for (int dy = 0; dy < 4; dy++)
        for (int dx = 0; dx < 4; dx++) {
            ivec2 p = min(base + ivec2(dx, dy), size - 1);
            uint l = uint(texelFetch(uLayer, p, 0).r * 255.0 + 0.5);
            if (int(l >> 4) == uUiZ && (l & 7u) < 4u)
                continue;
            vec3 c = texelFetch(uColor, p, 0).rgb;
            float y = luma(c);
            float sat = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
            float w = smoothstep(uThreshold, uThreshold + 0.15, y) * (0.1 + 1.5 * sat) *
                      smoothstep(0.18, 0.4, y - local);
            sum += c * w;
        }
    oColor = vec4(sum / 16.0, 1.0);
}
