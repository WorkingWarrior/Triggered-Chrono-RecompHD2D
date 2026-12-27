// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/ui3d.frag ported. Over the 3D
// picture: the console frame's UI, flat and sharp, and the console pixels
// the scene doesn't hold (uBox). Everything else is discarded.
#version 450

layout(set = 2, binding = 0) uniform sampler2D uColor;   // the console's frame
layout(set = 2, binding = 1) uniform sampler2D uLayer;   // its layer G-buffer
layout(set = 2, binding = 2) uniform sampler2D uBox;     // not 0: the console's pixel, whatever its layer
layout(std140, set = 3, binding = 0) uniform Params {
    vec2 uPic;   // the picture in output pixels
    int uUiZ;    // z level that is UI, -1: none
    int uEncode; // 1: into the upscaled picture (easu3d.frag's encoding, a = UI)
};

layout(location = 0) out vec4 oLit;
layout(location = 1) out vec4 oMat;

void main()
{
    ivec2 size = textureSize(uLayer, 0);
    ivec2 p = clamp(ivec2(gl_FragCoord.xy / uPic * vec2(size)), ivec2(0), size - 1);
    uint l = uint(texelFetch(uLayer, p, 0).r * 255.0 + 0.5);
    bool ui = uUiZ >= 0 && int(l >> 4) == uUiZ && int(l & 7u) < 4;
    if (!ui && texelFetch(uBox, p, 0).r == 0.0)
        discard;
    vec3 c = texelFetch(uColor, p, 0).rgb;
    oLit = uEncode == 1 ? vec4(c / (max(c.r, max(c.g, c.b)) + 1.0), 1.0) : vec4(c, 0.5);
    oMat = vec4(1.0, 0.0, 5.0 / 8.0, 0.0);
}
