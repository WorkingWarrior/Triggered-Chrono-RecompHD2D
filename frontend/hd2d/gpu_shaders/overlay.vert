// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): colored triangles over the finished picture
// (the touch controls: touch.h), as touch_gl.c's shader. Positions are output
// pixels from the top left.
#version 450

layout(location = 0) in vec2 aPos;
layout(location = 1) in vec4 aCol;
layout(std140, set = 1, binding = 0) uniform Params {
    vec2 uSize;   // the output's
};
layout(location = 0) out vec4 vCol;

void main()
{
    gl_Position = vec4(aPos.x * 2.0 / uSize.x - 1.0, 1.0 - aPos.y * 2.0 / uSize.y, 0.0, 1.0);
    vCol = aCol;
}
