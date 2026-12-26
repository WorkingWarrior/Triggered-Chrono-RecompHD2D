/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * port: read an SDL_Renderer's target back (screenshots, tests). */
#ifndef CT_RENDER_READ_H
#define CT_RENDER_READ_H

#include <stdint.h>

#include <SDL3/SDL.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The top-left w x h pixels of the current target (before a present) as
   SDL_PIXELFORMAT_ARGB8888, rows packed: png_write_bgrx's layout. bgrx
   holds w*h*4 bytes. Returns 0, or -1 (SDL_GetError). */
int render_read_bgrx(SDL_Renderer *ren, uint8_t *bgrx, int w, int h);

#ifdef __cplusplus
}
#endif

#endif
