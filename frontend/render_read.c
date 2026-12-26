/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * port: render_read.h. */
#include "render_read.h"

int render_read_bgrx(SDL_Renderer *ren, uint8_t *bgrx, int w, int h)
{
    SDL_Rect r = {0, 0, w, h};
    SDL_Surface *s = SDL_RenderReadPixels(ren, &r);   /* ours to destroy; its own format and pitch */
    if (!s)
        return -1;
    int ok = 0;
    if (s->w == w && s->h == h)
        ok = SDL_ConvertPixels(w, h, s->format, s->pixels, s->pitch, SDL_PIXELFORMAT_ARGB8888,
                               bgrx, w * 4);
    else   /* SDL clips to the target */
        SDL_SetError("read back %dx%d, not %dx%d", s->w, s->h, w, h);
    SDL_DestroySurface(s);
    return ok ? 0 : -1;
}
