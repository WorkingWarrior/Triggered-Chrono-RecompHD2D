// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/aoprep.frag ported, the ambient
// occlusion's input at its own size: r = view depth (map px) less the focus
// distance, g = normal index + 1 (0: gets no occlusion), + 8 for sprites,
// which don't occlude either.
#version 450

layout(set = 2, binding = 0) uniform sampler2D uDepth;   // the 3D depth buffer
layout(set = 2, binding = 1) uniform sampler2D uMat;     // g = sprite, a = normal index + 1, over 8
layout(std140, set = 3, binding = 0) uniform Params {
    vec4 uProj;     // P[0][0], P[1][1], near, far (OpenGL's, y down)
    vec2 uSize;     // this pass's target
    float uFocus;   // the depth of field's focus distance
};

layout(location = 0) out vec2 oPrep;

void main()
{
    // This texel's center falls on a corner between the picture's: take the
    // one after it, whatever the rounding.
    ivec2 size = textureSize(uDepth, 0);
    ivec2 p = min(ivec2(gl_FragCoord.xy / uSize * vec2(size) + 0.01), size - 1);
    float d = texelFetch(uDepth, p, 0).r;
    vec4 m = texelFetch(uMat, p, 0);
    float z = d * 2.0 - 1.0, n = uProj.z, f = uProj.w;
    float w = 2.0 * n * f / (f + n - z * (f - n));
    int ni = int(m.a * 8.0 + 0.5);
    oPrep = vec2(w - uFocus, (d >= 1.0 || ni > 6 ? 0.0 : float(ni)) + (m.g > 0.5 ? 8.0 : 0.0));
}
