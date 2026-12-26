// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// upscale.frag's planes(), without the tilt. Include after sharp.glsl and
// the samplers uLit, uLitBack (linear) and uMat (nearest).
//
// The picture pixel whose center is uv: scene = the composite (rgb, depth),
// back = the background plane (rgb), a = foreground coverage; mat = uMat
// there. scale: output pixels per console pixel.
void planes(vec2 uv, vec2 scale, out vec4 scene, out vec4 back, out vec4 mat)
{
    const int C_FORE = 3;
    vec2 suv = sharpUV(uv, vec2(textureSize(uLit, 0)), scale);
    mat = texture(uMat, uv);
    scene = texture(uLit, suv);
    back = vec4(texture(uLitBack, suv).rgb, int(mat.b * 8.0 + 0.5) == C_FORE ? 1.0 : 0.0);
}
