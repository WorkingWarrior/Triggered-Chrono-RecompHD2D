/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What hd2d.c works out on the CPU for a frame, for a backend other than its
 * own OpenGL one (hd2d_gpu.c): the look's settings, the scene analysis eased
 * across frames, the picture's rectangle and the on-screen message; and for
 * a map view in a 3D look, its geometry, camera and light. */
#ifndef HD2D_FRAME_H
#define HD2D_FRAME_H

#include <stdint.h>

#include "hd2d.h"
#include "scene3d.h"
#include "sched.h"

typedef struct {
    int px, py, pw, ph;               /* the picture in the output, top-left origin */
    int ui_z;                         /* z level that is UI, -1: none */
    float scene_amt;                  /* share of the scene effects, 0..1 (0: menus, or no effects) */
    float relief, shadow, ao, rim, haze, point_light;   /* scaled by the scene's share of the picture */
    float exposure, saturation, contrast, vignette, grain, split;
    float bloom, bloom_threshold;
    int bloom_quarter_only;           /* one bloom level, read for both */
    float focus_y, focus_band, focus_ramp;    /* 0 top .. 1 */
    float tilt;                       /* the foreground's enlargement; needs the behind G-buffer */
    float dof_tilt, dof_depth;        /* blur by distance from that line, and from its depth */
    float dof3_tilt, dof3_depth;      /* the same for the 3D view, whose depth is real */
    float dof_radius;                 /* in texels of the half-size targets */
    float side_dim;                   /* the side fill's brightness, 0: none (black bars) */
    int effects, debug;
    int plain;                        /* the 2D view without effects: a menu, or mode 7 */
    float time;                       /* the grain's seed, 0..1 */
    float osd_alpha;                  /* 0: no message */
    const char *osd_text;             /* a new message's text, else NULL */
    /* HD text (hd2d_set_text_overlay): text_w x text_h texels, RGBA8,
       premultiplied, NULL: none. Over output pixels text_rect (x, y, w, h). */
    const uint8_t *text;
    int text_w, text_h;
    unsigned text_gen;                /* another number: other pixels */
    float text_rect[4];
    /* Asset packs: hd2d_pack_map's map, NULL: no replacements this frame. */
    const uint16_t *pack_map;
} hd2d_frame;

/* The atlas is the backend's own (hd2d_gpu_pack_atlas): it says here how many
   entries it holds, 0: none. */
void hd2d_pack_entries(int n);
int hd2d_pack_count(void);
/* An entry as the shaders read it: its first seven numbers of eight. */
#define PACK_ENTRY_WORDS 8
/* The 3D view's replaced tiles: (VRAM address / 8, palette + 8 for sprites)
   -> atlas entry + 1. */
enum { PACK_LUT_W = 4096, PACK_LUT_H = 16 };
/* A size x size atlas page's mipmap levels. */
int hd2d_pack_levels(int size);

/* Once per rendered frame; offscreen as hd2d_render's. */
void hd2d_frame_begin(const uint8_t *bgrx, const uint8_t *layers, const sched_ppu_state *st,
                      int ow, int oh, int offscreen, hd2d_frame *f);

/* Whether the look draws hd2d_set_scene's scene, if any, in 3D. */
int hd2d_scene_wanted(const sched_ppu_state *st);
/* The crossfade between the 2D and the 3D view, per frame: 8 frames. */
#define S3D_FADE_STEP 0.125f
/* The key light's shadow map, texels a side. */
#define S3D_SHADOW_SIZE 1024
/* The most rows the world map's overlay can have, of CT_SCENE_WORLD_STRIDE tiles. */
#define S3D_OVERLAY_ROWS 128

/* The 3D diorama's view of the scene (hd2d_set_scene) for the frame f. */
typedef struct {
    const ct_scene *sc;               /* mode (CT_SCENE_FIELD or CT_SCENE_WORLD), VRAM */
    const s3d_mesh *map;
    unsigned map_serial;              /* another number: another mesh */
    const s3d_mesh *sprites;          /* this frame's, standing on the map (NULL: out of memory) */
    int sprites_ni;                   /* its indices; those after are the world map's overlay plane */
    int cloud_ni;                     /* that plane's (clouds): 0: none this frame */
    float overlay[4];                 /* the overlay's scroll and size, px (scene3d.frag's uOverlay) */
    float cloud[3], cloud_clear[2];   /* and its uCloud, uCloudClear */
    float time;                       /* seconds, for the world map's water and marks */
    int n_copies;                     /* the map is drawn at these offsets (x, z): one, or a */
    float copies[9][2];               /* wrapping world map's neighbours the view reaches */
    const uint8_t *normals;           /* the world map's ground: normals_w x normals_h RGBA8, */
    int normals_w, normals_h;         /* a normal per tile corner, wrapping; new with map_serial */
    uint8_t palette[256 * 4];         /* CGRAM, RGBA8 */
    const uint16_t *pack_lut;         /* PACK_LUT_W x PACK_LUT_H, this frame's; NULL: none */
    const hd2d_models *models;        /* asset packs', new with map_serial; NULL: none */
    const uint8_t *box;               /* per console pixel: 1 if it goes over the 3D picture as the UI does */
    float mvp[16];                    /* the camera; column-major, OpenGL's clip space, y down */
    float light_mvp[16];              /* the key light's view, for its shadow map; as mvp, y up */
    float eye[3];
    float light[3], key[3], ambient[3], around[3], fog[4], depth[4], misc[3];   /* hd2d.c's s3d_look */
    /* The size to draw the scene at: the picture's, or less (then EASU brings
       it up). Sharpening: mode (0: none, 1: CAS, 2: RCAS), CAS peak or RCAS
       strength. */
    int render_w, render_h;
    float sharp[2];
    /* Ambient occlusion: its size (render size / ao_div, 0: off), strength
       now (0 while menus ease it off), and ssao.frag's numbers. */
    int ao_div;
    float ao, ao_radius;
    float view[16], proj[4];          /* the camera's; P[0][0], P[1][1], near, far */
    int ao_samples;
    float ao_kernel[16 * 3];
} hd2d_scene;

/* After hd2d_frame_begin: 1 with o filled (valid until the next call) if the
   look draws this frame's scene in 3D, else 0. */
int hd2d_scene_begin(const uint8_t *bgrx, const uint8_t *layers, const sched_ppu_state *st,
                     const hd2d_frame *f, hd2d_scene *o);

/* hd2d_set_timing's, and what hd2d_last_ms gives from now on. */
int hd2d_timing(void);
void hd2d_note_ms(double ms);

#endif
