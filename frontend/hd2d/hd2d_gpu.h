/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * HD-2D through SDL_GPU: a prototype beside the OpenGL renderer (hd2d.h),
 * which stays the default. Two passes: the PPU's layer G-buffer classified
 * and lit at the console's size, then the sharp upscale, the grade and the
 * message, with the UI ungraded. The look, aspect, debug view and message are
 * hd2d.h's (hd2d_set_preset ...); depth of field, bloom, point lights, tilt,
 * side fill, the 3D diorama, asset packs and HD text are not ported.
 * Shaders: gpu_shaders/, embedded as SPIR-V, so it needs Vulkan. */
#ifndef HD2D_GPU_H
#define HD2D_GPU_H

#include <stdint.h>

#include <SDL3/SDL.h>

#include "sched.h"

/* Make the device, claim the window, build the pipelines. 0, or -1 with the
   reason on stderr and nothing left behind (the window is the caller's). */
int hd2d_gpu_init(SDL_Window *win);
/* Release everything; safe to call twice, or without a successful init. */
void hd2d_gpu_shutdown(void);

/* "vulkan, <device>, <driver>" */
const char *hd2d_gpu_describe(void);

/* Wait for the display's refresh, or present without waiting where the
   driver can. 0, or -1 if it can't be done. */
int hd2d_gpu_set_vsync(int on);

/* Draw the frame to the window at its current size and present it. 1: shown;
   0: skipped (minimized, or the GPU still busy without vsync); -1: error. */
int hd2d_gpu_present(const uint8_t *bgrx, const uint8_t *layers, const sched_ppu_state *st);

/* Draw the frame offscreen and read it back: ow * oh * 4 bytes, B G R 0. */
int hd2d_gpu_shot(const uint8_t *bgrx, const uint8_t *layers, const sched_ppu_state *st,
                  int ow, int oh, uint8_t *out);

#endif
