// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/coc.frag ported, at half the
// picture's size: the two planes downsampled, and the background plane's
// blur amount. The UI's is 0 and actors' is small. The foreground is kept
// apart with its coverage, so it blurs out over what is behind it.
#version 450
#extension GL_GOOGLE_include_directive : require
#include "sharp.glsl"
#include "dof.glsl"

layout(set = 2, binding = 0) uniform sampler2D uLit;       // linear: composite, a = depth
layout(set = 2, binding = 1) uniform sampler2D uLitBack;   // linear: background, a = depth
layout(set = 2, binding = 2) uniform sampler2D uMat;       // nearest: r = UI, g = actor
layout(set = 2, binding = 3) uniform sampler2D uAoTex;     // ao.glsl
layout(std140, set = 3, binding = 0) uniform Params {
    vec4 uFocus;   // dof.glsl
    vec4 uDof;
    vec2 uSize;    // this pass's target
    vec2 uPic;     // the picture in output pixels
    vec4 uTilt;    // planes.glsl; w: ambient occlusion (0: off)
    ivec4 uPack;   // pack.glsl
};

layout(location = 0) out vec4 oBg;   // rgb, a = blur amount
layout(location = 1) out vec4 oFg;   // premultiplied rgb, a = coverage

#define PACK_AT 4
#include "planes.glsl"
#include "ao.glsl"

// The planes as a bilinear read of picture-size targets holding them.
void planesLinear(vec2 uv, out vec4 scene, out vec4 back)
{
    vec4 m;
    if (upscaled(uTilt.xyz)) {   // (at the picture's size, so the sampler does it)
        planes(uv, vec2(1.0), uTilt.xyz, scene, back, m);
        return;
    }
    vec2 x = uv * uPic - 0.5;
    vec2 i0 = floor(x);
    vec2 f = x - i0;
    vec2 lo = (clamp(i0, vec2(0.0), uPic - 1.0) + 0.5) / uPic;
    vec2 hi = (clamp(i0 + 1.0, vec2(0.0), uPic - 1.0) + 0.5) / uPic;
    vec2 scale = uPic / vec2(textureSize(uLit, 0));
    vec4 s00, s10, s01, s11, b00, b10, b01, b11;
    planes(lo, scale, uTilt.xyz, s00, b00, m);
    planes(vec2(hi.x, lo.y), scale, uTilt.xyz, s10, b10, m);
    planes(vec2(lo.x, hi.y), scale, uTilt.xyz, s01, b01, m);
    planes(hi, scale, uTilt.xyz, s11, b11, m);
    scene = mix(mix(s00, s10, f.x), mix(s01, s11, f.x), f.y);
    back = mix(mix(b00, b10, f.x), mix(b01, b11, f.x), f.y);
}

void main()
{
    vec2 uv = gl_FragCoord.xy / uSize;
    vec4 s, b;
    planesLinear(uv, s, b);
    vec4 m = matAt(uv, uTilt.xyz);
    b.rgb *= aoDim(uv, s.a, m.a, uTilt.w);   // (3D: one plane, no foreground)
    float coc = cocAt(uv.y, texture(uLitBack, uv).a, uFocus, uDof.xyz);
    // Actors stay mostly readable wherever they stand.
    coc *= mix(1.0, 0.3, m.g);
    coc *= 1.0 - m.r;
    oBg = vec4(b.rgb, clamp(coc, 0.0, 1.0));
    oFg = vec4(s.rgb * b.a, b.a);
}
