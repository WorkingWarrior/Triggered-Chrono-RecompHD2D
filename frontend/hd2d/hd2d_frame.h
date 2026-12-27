/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What hd2d.c works out on the CPU for a frame, for a backend other than its
 * own OpenGL one (hd2d_gpu.c): the look's settings, the scene analysis eased
 * across frames, the picture's rectangle and the on-screen message. */
#ifndef HD2D_FRAME_H
#define HD2D_FRAME_H

#include <stdint.h>

#include "sched.h"

typedef struct {
    int px, py, pw, ph;               /* the picture in the output, top-left origin */
    int ui_z;                         /* z level that is UI, -1: none */
    float relief, shadow, ao, rim, haze, point_light;   /* scaled by the scene's share of the picture */
    float exposure, saturation, contrast, vignette, grain, split;
    float bloom, bloom_threshold;
    int bloom_quarter_only;           /* one bloom level, read for both */
    float focus_y, focus_band, focus_ramp;    /* 0 top .. 1 */
    float tilt;                       /* the foreground's enlargement; needs the behind G-buffer */
    float dof_tilt, dof_depth;        /* blur by distance from that line, and from its depth */
    float dof_radius;                 /* in texels of the half-size targets */
    float side_dim;                   /* the side fill's brightness, 0: none (black bars) */
    int effects, debug;
    float time;                       /* the grain's seed, 0..1 */
    float osd_alpha;                  /* 0: no message */
    const char *osd_text;             /* a new message's text, else NULL */
} hd2d_frame;

/* Once per rendered frame; offscreen as hd2d_render's. */
void hd2d_frame_begin(const uint8_t *bgrx, const uint8_t *layers, const sched_ppu_state *st,
                      int ow, int oh, int offscreen, hd2d_frame *f);

#endif
