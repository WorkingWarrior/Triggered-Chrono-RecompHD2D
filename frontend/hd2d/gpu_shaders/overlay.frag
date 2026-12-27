// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SDL_GPU backend (hd2d_gpu.c): overlay.vert's color; the pipeline blends it.
#version 450

layout(location = 0) in vec4 vCol;
layout(location = 0) out vec4 oColor;

void main() { oColor = vCol; }
