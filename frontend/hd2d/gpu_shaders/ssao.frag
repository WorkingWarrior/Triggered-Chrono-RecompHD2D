// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): shaders/ssao.frag ported (its comment says
// how it works): a hemisphere of samples around each surface point, in view
// space, tested against aoprep.frag's depths. Out: r = openness, or -1 where
// this gets none (sprites, the void); g = the depth of field's depth.
#version 450

layout(set = 2, binding = 0) uniform sampler2D uPrep;   // nearest: aoprep.frag's
layout(std140, set = 3, binding = 0) uniform Params {
    mat4 uView;
    vec4 uProj;         // P[0][0], P[1][1], near, far (OpenGL's, y down)
    vec3 uRadius;       // radius (map px), samples, the focus distance
    float uRange;       // the depth of field's depth range
    vec4 uKernel[16];   // the samples, in radii (tangent, bitangent, normal)
};

layout(location = 0) out vec2 oAo;

const vec3 NORMALS[6] = vec3[6](vec3(0.0, 1.0, 0.0), vec3(0.0, 0.0, 1.0), vec3(1.0, 0.0, 0.0),
                                vec3(-1.0, 0.0, 0.0), vec3(0.0, 0.0, -1.0),
                                vec3(0.0, 0.5, 0.866));

vec3 viewPos(vec2 uv, float w)
{
    vec2 ndc = uv * 2.0 - 1.0;
    return vec3(ndc.x * w / uProj.x, ndc.y * w / uProj.y, -w);
}

// A 4x4 ordered pattern: the blur after this pass is as wide, so it
// averages the 16 rotations out.
float pattern(ivec2 p)
{
    int k = (p.x & 3) * 4 + (p.y & 3);
    const float B[16] = float[16](0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0, 3.0, 11.0, 1.0,
                                  9.0, 15.0, 7.0, 13.0, 5.0);
    return (B[k] + 0.5) / 16.0;
}

void main()
{
    vec2 c = texelFetch(uPrep, ivec2(gl_FragCoord.xy), 0).rg;
    int ni = int(c.g + 0.5) - 1;
    float w = c.r + uRadius.z;
    vec3 P = viewPos(gl_FragCoord.xy / vec2(textureSize(uPrep, 0)), w);
    float depth = clamp(0.5 + (length(P) - uRadius.z) / uRange, 0.0, 1.0);
    if (ni < 0 || ni > 5) {
        oAo = vec2(-1.0, depth);
        return;
    }
    vec3 n = normalize(mat3(uView) * NORMALS[ni]);
    // Lift the origin off the surface a little: the depth buffer's own
    // quantization then doesn't read as occlusion.
    float radius = uRadius.x;
    P += n * (0.04 * radius);

    float a = pattern(ivec2(gl_FragCoord.xy)) * 6.2831853;
    vec3 r = vec3(cos(a), sin(a), 0.0);
    vec3 t = r - n * dot(r, n);
    t = dot(t, t) < 1e-4 ? normalize(cross(n, vec3(0.0, 0.0, 1.0))) : normalize(t);
    vec3 b = cross(n, t);

    // The kernel (hd2d.c s3d_ao_kernel): a golden-angle spiral over the
    // disc lifted to a cosine-weighted hemisphere, z along the normal, in
    // units of the radius; nearer samples are denser (they matter more).
    int count = int(uRadius.y);
    float occ = 0.0;
    for (int k = 0; k < 16; k++) {
        if (k >= count)
            break;
        vec3 h = uKernel[k].xyz * radius;
        vec3 s = P + t * h.x + b * h.y + n * h.z;
        vec2 uv = vec2(s.x * uProj.x, s.y * uProj.y) / -s.z * 0.5 + 0.5;
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
            continue;
        vec2 at = texture(uPrep, uv).rg;
        if (at.g > 7.5)   // sprites stand on the floor but don't occlude it
            continue;
        float sw = at.r + uRadius.z;
        float in_front = -s.z - sw;   // > 0: the scene is nearer than the sample
        float range = smoothstep(0.0, 1.0, radius / max(abs(w - sw), 1e-3));
        occ += step(0.02 * radius, in_front) * range;
    }
    oAo = vec2(1.0 - occ / float(count), depth);
}
