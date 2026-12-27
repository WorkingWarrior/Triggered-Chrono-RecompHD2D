// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Included by scene3d.frag and shadow3d.frag with MODEL: a part of an asset
// pack's model (hd2d.h hd2d_models). MODEL_TEX: its texture's binding,
// MODEL_SET: its uniform block's.

layout(set = 2, binding = MODEL_TEX) uniform sampler2D uModelTex;
layout(std140, set = 3, binding = MODEL_SET) uniform Model {
    vec4 uModelColor;   // the part's color
    ivec4 uModelMode;   // texture on, cut-out
};
layout(location = 4) in vec3 vNrm;
layout(location = 5) in vec4 vCol;

vec4 modelTexel(vec2 uv)
{
    vec4 c = uModelColor * vCol;
    if (uModelMode.x != 0)
        c *= texture(uModelTex, uv);
    return vec4(c.rgb, uModelMode.y != 0 ? c.a : 1.0);
}
