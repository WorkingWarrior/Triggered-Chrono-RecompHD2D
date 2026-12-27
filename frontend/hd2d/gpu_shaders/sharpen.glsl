// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// scene3d_pic.frag's sharpening of the 3D picture, where the present pass
// reads it: CAS at the native render scale, FSR's RCAS after EASU. Skipped
// next to the UI, so text boxes keep clean edges. Include after planes.glsl
// and ffx_fsr1_cas.glsl.

const float SRTM_MAX = 1.0 - 1.0 / 32768.0;

// The picture's pixel p in 0..1 (FSR's reversible tonemap takes highlights
// over 1 in and out), a = UI.
vec4 encodedAt(ivec2 p, bool up)
{
    p = clamp(p, ivec2(0), textureSize(uLit, 0) - 1);
    vec4 t = texelFetch(uLit, p, 0);
    return up ? t : vec4(FsrSrtmF(t.rgb), texelFetch(uMat, p, 0).r);
}

// c, the picture's color at uv, sharpened. sharp: mode (0: none, 1: CAS,
// 2: RCAS), CAS peak or RCAS strength.
vec3 sharpened(vec3 c, vec2 uv, float ui, vec2 sharp, bool up)
{
    if (sharp.x < 0.5 || ui > 0.5)
        return c;
    ivec2 p = ivec2(uv * vec2(textureSize(uLit, 0)));
    vec4 b = encodedAt(p + ivec2(0, -1), up), d = encodedAt(p + ivec2(-1, 0), up);
    vec4 f = encodedAt(p + ivec2(1, 0), up), h = encodedAt(p + ivec2(0, 1), up);
    if (max(max(b.a, d.a), max(f.a, h.a)) >= 0.5)
        return c;
    vec3 e = FsrSrtmF(c);
    e = sharp.x > 1.5 ? FsrRcasF(b.rgb, d.rgb, e, f.rgb, h.rgb, sharp.y)
                      : CasFilterF(b.rgb, d.rgb, e, f.rgb, h.rgb, sharp.y);
    return FsrSrtmInvF(min(e, vec3(SRTM_MAX)));
}
