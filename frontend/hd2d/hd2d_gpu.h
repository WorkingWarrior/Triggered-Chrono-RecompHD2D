/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * HD-2D through SDL_GPU: a prototype beside the OpenGL renderer (hd2d.h),
 * which stays the default. The light sources are found and blurred into a
 * light map, the PPU's layer G-buffer is classified and lit at the console's
 * size, then come the diorama tilt, the depth of field, the bloom, the side
 * fill, the sharp upscale, the grade and the message, with the UI ungraded.
 * The look, aspect, debug view and message are hd2d.h's (hd2d_set_preset ...);
 * so are the HD text (hd2d_set_text_overlay) and the asset packs, but for
 * their atlas (hd2d_gpu_pack_atlas). Of the 3D diorama, a field map's
 * geometry and sprites are (hd2d3d, deck3d), and the world map's with its
 * clouds and entrance marks. The caller sets the scene first (hd2d_set_scene).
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

/* hd2d_pack_atlas for this backend, after hd2d_gpu_init. 0, or -1 with the
   reason on stderr and no atlas: don't hook the packs up then. */
int hd2d_gpu_pack_atlas(const uint8_t *rgba, int size, int pages, const int *rects, int n);

/* Wait for the display's refresh, or present without waiting where the
   driver can. 0, or -1 if it can't be done. */
int hd2d_gpu_set_vsync(int on);

/* A console frame, as hd2d_render's: the behind G-buffer and st may be NULL. */
typedef struct {
    const uint8_t *bgrx, *layers, *behind, *behind_layers;
    const sched_ppu_state *st;
} hd2d_source;

/* A frame for the window, at its current size (*w x *h). 1: the picture is
   recorded and overlays can draw over it (hd2d_gpu_target), then
   hd2d_gpu_end; 0: skipped (minimized, or the GPU still busy without vsync);
   -1: error; after either there is nothing to end. capture: the finished
   frame, overlays and all, will be read back; such a frame is not skipped
   for a busy GPU. */
int hd2d_gpu_begin(const hd2d_source *s, int capture, int *w, int *h);
/* Between begin and end: the frame's command buffer, no pass open, and the
   texture the picture is in, of hd2d_gpu_format. */
void hd2d_gpu_target(SDL_GPUCommandBuffer **cmd, SDL_GPUTexture **target);
/* Between begin and end: n vertices of triangles (SDL_RenderGeometry's, no
   texture), in output pixels from the top left, blended over what is there.
   The touch controls (touch_geometry). */
void hd2d_gpu_triangles(const SDL_Vertex *v, int n);
/* Submit and present. pixels: a captured frame's *w * *h * 4 bytes, B G R 0,
   else NULL. 0, or -1. */
int hd2d_gpu_end(uint8_t *pixels);

SDL_GPUDevice *hd2d_gpu_device(void);
SDL_GPUTextureFormat hd2d_gpu_format(void);

/* Draw the frame offscreen, with n vertices of hd2d_gpu_triangles over it,
   and read it back: ow * oh * 4 bytes, B G R 0. */
int hd2d_gpu_shot(const hd2d_source *s, int ow, int oh, const SDL_Vertex *v, int n, uint8_t *out);

#endif
