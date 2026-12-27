// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// scene3d_pic.frag's ambient occlusion, applied where the passes read the 3D
// picture (coc.frag, present.frag; not the bloom source). Include after
// uAoTex, ssao.frag's, blurred: r = openness (-1: none), g = depth.

// Openness at uv, whose depth of field depth is w: the 4 nearest AO
// texels, bilinear weights times how close their depth is to this pixel's.
float aoAt(vec2 uv, float w)
{
    ivec2 size = textureSize(uAoTex, 0);
    vec2 t = uv * vec2(size) - 0.5;
    vec2 fr = fract(t);
    ivec2 b = ivec2(floor(t));
    float sum = 0.0, wsum = 0.0;
    for (int k = 0; k < 4; k++) {
        ivec2 o = ivec2(k & 1, k >> 1);
        vec4 s = texelFetch(uAoTex, clamp(b + o, ivec2(0), size - 1), 0);
        float bil = (o.x == 1 ? fr.x : 1.0 - fr.x) * (o.y == 1 ? fr.y : 1.0 - fr.y);
        float dz = (s.g - w) * 80.0;   // weight halved 2% of the view distance apart
        float wt = s.r < 0.0 ? 0.0 : (bil + 1e-3) / (1.0 + dz * dz);
        sum += s.r * wt;
        wsum += wt;
    }
    return wsum > 1e-4 ? sum / wsum : 1.0;
}

// What the picture is multiplied by at uv, of depth w and material alpha a
// (normal index + 1, over 8; 0: sprites and UI, 1: the void).
float aoDim(vec2 uv, float w, float a, float strength)
{
    return strength > 0.0 && a > 0.06 && a < 0.8 ? mix(1.0, aoAt(uv, w), strength) : 1.0;
}
