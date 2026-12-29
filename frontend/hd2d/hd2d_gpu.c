/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The SDL_GPU backend (hd2d_gpu.h). Each frame is laid out for the size its
 * swapchain texture has (SDL remakes the swapchain when the window is
 * resized); only the targets sized from the picture are remade here, for the
 * picture's size.
 *
 * The 3D diorama so far: a field map's floors, walls and roofs or the world
 * map's landscape with its clouds, and the sprites on it, with the camera, a
 * depth buffer, the key light's shadows and ambient occlusion, the render
 * scale (FSR 1), and the UI over them (draw_scene), in the hd2d3d and deck3d
 * looks. What it has no geometry for stays 2D (scene3d_ready). Asset packs'
 * art: in the 2D picture where it is upscaled (pack.glsl), in 3D on the tiles
 * and sprites (tilepack.glsl) and as models (models_draw). */
#include "hd2d_gpu.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hd2d.h"
#include "hd2d_frame.h"
#include "hd2d_gpu_spv.h"   /* tools/embed_spirv.py */
#include "osd_text.h"

#define FRAME_BYTES ((Uint32)SCHED_WIDTH * SCHED_HEIGHT * 4)
#define LAYER_BYTES ((Uint32)SCHED_WIDTH * SCHED_HEIGHT)
#define VRAM_BYTES  65536u
#define PAL_BYTES   (256u * 4)
/* An s3d_mesh's buffers, for up to cap quads; ni: indices in them now. */
typedef struct {
    SDL_GPUBuffer *v, *i;
    SDL_GPUTransferBuffer *up;
    Uint32 cap, ni;
} gpu_mesh;

/* The upload buffer: the frame and its behind G-buffer, then the 3D view's
   VRAM, palette and box mask. */
#define VRAM_AT     (2 * (FRAME_BYTES + LAYER_BYTES))
#define PAL_AT      (VRAM_AT + VRAM_BYTES)
#define BOX_AT      (PAL_AT + PAL_BYTES)
#define OVERLAY_AT  (BOX_AT + LAYER_BYTES)   /* the world map's overlay, tilemap words */
#define OVERLAY_BYTES (CT_SCENE_WORLD_STRIDE * S3D_OVERLAY_ROWS * 2)
#define PACK_MAP_AT (OVERLAY_AT + OVERLAY_BYTES)   /* asset packs */
#define PACK_MAP_BYTES ((Uint32)SCHED_WIDTH * SCHED_HEIGHT * 4 * 2)
#define PACK_LUT_AT (PACK_MAP_AT + PACK_MAP_BYTES)
#define PACK_LUT_BYTES ((Uint32)PACK_LUT_W * PACK_LUT_H * 2)
#define UPLOAD_BYTES (PACK_LUT_AT + PACK_LUT_BYTES)
#define LIT_FORMAT SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT
#define MAT_FORMAT SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM
/* The upscaled 3D picture: encoded color (easu3d.frag), a = UI. */
#define UP_FORMAT  SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM
#define AO_FORMAT  SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT
#define SHOT_FORMAT SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM

#define DEPTH_USAGE (SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER)

/* The light map: a quarter of the console's size, as hd2d.c's. */
enum { EMIT_W = SCHED_WIDTH / 4, EMIT_H = SCHED_HEIGHT / 4 };

/* The shaders' uniform blocks (std140). */
typedef struct {
    float threshold;
    Sint32 ui_z, pad[2];
} emit_params;

typedef struct {
    float dir[2], pad[2];
} gauss_params;

typedef struct {
    float amount[4], light_dir[4], key[4], ambient[4], haze[4];
    Sint32 misc[4];
} layers_params;

/* scene3d.vert's. */
typedef struct {
    float mvp[16], light_mvp[16], offset[4];
} camera3d_params;

/* scene3d.frag's. */
typedef struct {
    float light[4], key[4], ambient[4], eye[4], cam[4], fog[4], depth[4], misc[4];
    float overlay[4], cloud[4], cloud_clear[4];
} scene3d_params;

/* model3d.glsl's. */
typedef struct {
    float color[4];
    Sint32 mode[4];
} model_params;

typedef struct {
    float pic[2];
    Sint32 ui_z, encode;
} ui3d_params;

typedef struct {
    float con0[4], pic[2], ao, pad;
} easu_params;

typedef struct {
    float proj[4], size[2], focus, pad;
} aoprep_params;

typedef struct {
    float view[16], proj[4], radius[3], range, kernel[16][4];
} ssao_params;

typedef struct {
    Sint32 dir[2], pad[2];
} aoblur_params;

typedef struct {
    float size[2], pic[2];
    float threshold, pad[3];
    float tilt[4];
    Sint32 pack[4];
} bright_params;

typedef struct {
    float focus[4], dof[4];
    float size[2], pic[2];
    float tilt[4];
    Sint32 pack[4];
} coc_params;

typedef struct {
    float focus[4], dof[4];
    float dir[2], radius, pad;
} dofblur_params;

typedef struct {
    float rect[4], osd_rect[4];
    float exposure, saturation, contrast, vignette;
    float grain, split, time, osd_alpha;
    Sint32 effects, debug;
    float bloom, side_dim;
    float focus[4], dof[4], tilt[4], sharp[4], text_rect[4];
    Sint32 pack[4];
} present_params;

/* The 3D view's targets, and what the picture's passes need of the frame in
   them: it stays for the crossfade when there is no scene any more. */
typedef struct {
    SDL_GPUTexture *lit, *mat, *depth;   /* rw x rh */
    int rw, rh;
    SDL_GPUTexture *up;   /* up_w x up_h, the picture's: EASU's; NULL: rendered at that size */
    int up_w, up_h;
    SDL_GPUTexture *ao[3];   /* the occlusion, its blur's scratch, aoprep.frag's; NULL: off */
    int ao_w, ao_h;
    int ok;             /* a whole frame is in them: */
    int pic_w, pic_h;   /* the picture it was drawn for */
    float ao_amt, sharp[2];
} view3d;

static struct {
    SDL_GPUDevice *dev;
    SDL_Window *win;   /* claimed */
    SDL_GPUGraphicsPipeline *p_emit, *p_gauss, *p_layers, *p_coc, *p_dofblur, *p_bright;
    SDL_GPUGraphicsPipeline *p_bright2;   /* with the plain copy too */
    SDL_GPUGraphicsPipeline *p_window, *p_shot;
    SDL_GPUGraphicsPipeline *p_window_mix, *p_shot_mix;   /* mixed over what is there (crossfade) */
    /* The 3D diorama; p_ui3d NULL: it can't be made, the 2D view stands in. */
    SDL_GPUGraphicsPipeline *p_shadow3d, *p_scene3d, *p_world3d, *p_cloud3d, *p_ui3d;
    SDL_GPUGraphicsPipeline *p_aoprep, *p_ssao, *p_aoblur;
    SDL_GPUGraphicsPipeline *p_easu, *p_ui3d_up;   /* below a render scale of 1 */
    SDL_GPUTexture *t_shadow;   /* S3D_SHADOW_SIZE a side, depth */
    SDL_GPUSampler *compare;    /* its lookup */
    SDL_GPUTextureFormat depth_format;
    SDL_GPUTexture *t_vram, *t_cgram, *t_box, *t_overlay;
    SDL_GPUTexture *t_normals;  /* the world map's ground, normals_w x normals_h; 1 x 1 before one */
    int normals_w, normals_h;
    SDL_GPUSampler *wrap;       /* its lookup */
    view3d v;
    view3d kept;   /* the window's, while a screenshot of another size draws its own */
    int have_kept;
    int said_preset, said_pct, said_ao_div;   /* last logged (scene3d_say_quality) */
    float said_sharp[2];
    gpu_mesh map, sprites;
    unsigned mesh_serial;   /* hd2d_scene's, of the mesh in map (0: none) */
    int no3d;               /* gave up: 2D for the rest of the run */
    unsigned said;          /* scene3d_ready's messages printed, a bit each */
    hd2d_scene scene;
    int refused;            /* the last frame's scene was one this backend can't draw */
    float amt;              /* the window's crossfade: 0: the 2D view, 1: 3D */
    int draw3d;             /* this frame draws g.scene (not: g.v's last one, if any) */
    float mix;              /* the mixing pipelines' constant */
    int pic3d;              /* the passes now recorded read the 3D view */
    struct {
        SDL_GPUTexture *lit, *mat, *back;   /* what the picture's passes read: 2D or 3D */
    } p;
    SDL_GPUTexture *t_color, *t_layer, *t_behind, *t_blayer, *t_lit, *t_mat, *t_back, *t_osd;
    SDL_GPUTexture *t_emit[2];   /* the light map, and its blur's scratch */
    /* Depth of field, half the picture's size: the background and foreground
       planes; bloom, a quarter and an eighth; the side fill's soft copy, an eighth.
       Each with its blur's scratch. */
    SDL_GPUTexture *t_half[2], *t_fgh[2];
    SDL_GPUTexture *t_quarter[2], *t_eighth[2], *t_soft[2];
    int pic_w, pic_h;   /* the picture they are for */
    SDL_GPUSampler *nearest, *linear;
    SDL_GPUTransferBuffer *upload;
    /* The frame between hd2d_gpu_begin and hd2d_gpu_end. */
    SDL_GPUCommandBuffer *cmd;
    SDL_GPUTexture *swap;
    Uint32 w, h;
    SDL_GPUTexture *t_cap;   /* a captured or timed frame's */
    SDL_GPUTransferBuffer *cap_buf;
    int osd_w, osd_h;   /* the message, in units (osd_text.h) */
    /* Asset packs: the atlas (an array texture, 1 x 1 without one) and its
       entries, the 2D picture's map and the 3D view's lookup. */
    SDL_GPUTexture *t_pack;
    SDL_GPUBuffer *b_rects, *b_map, *b_lut;
    SDL_GPUSampler *trilinear, *wrap_nearest, *wrap_trilinear;
    int pack_on, pack_behind;   /* this frame's map is there; so is the behind G-buffer */
    SDL_GPUGraphicsPipeline *p_model3d, *p_wmodel3d, *p_mshadow3d;
    /* Their models on the map (hd2d_models). */
    struct {
        SDL_GPUBuffer *v, *i;
        SDL_GPUTextureSamplerBinding *tex;
        hd2d_mpart *part;
        int ntex, nparts;
    } m;
    /* Triangles over the picture (hd2d_gpu_triangles), tri_cap vertices' room. */
    SDL_GPUGraphicsPipeline *p_tri_window, *p_tri_shot;
    SDL_GPUBuffer *b_tri;
    SDL_GPUTransferBuffer *tri_up;
    Uint32 tri_cap;
    SDL_GPUTexture *t_text;   /* HD text, text_w x text_h */
    int text_w, text_h;
    unsigned text_gen;        /* hd2d_frame's, of what is in it */
    int text_ok;
    SDL_GPUTransferBuffer *text_up;   /* its pixels on their way, text_cap bytes' room */
    Uint32 text_cap;
    int vsync, failed;
    long shown, skipped;
    char desc[256];
} g;

static int fail(const char *what)
{
    if (!g.failed)   /* once: a lost device fails every frame */
        fprintf(stderr, "hd2d_gpu: %s: %s\n", what, SDL_GetError());
    g.failed = 1;
    return -1;
}

static SDL_GPUTexture *make_tex(SDL_GPUTextureFormat fmt, SDL_GPUTextureUsageFlags usage, int w,
                                int h)
{
    SDL_GPUTextureCreateInfo ci = {.type = SDL_GPU_TEXTURETYPE_2D, .format = fmt, .usage = usage,
                                   .width = (Uint32)w, .height = (Uint32)h,
                                   .layer_count_or_depth = 1, .num_levels = 1};
    return SDL_CreateGPUTexture(g.dev, &ci);
}

static SDL_GPUBuffer *make_buffer(SDL_GPUBufferUsageFlags usage, Uint32 size)
{
    const SDL_GPUBufferCreateInfo ci = {.usage = usage, .size = size};
    return SDL_CreateGPUBuffer(g.dev, &ci);
}

/* buffers: storage buffers it reads. */
static SDL_GPUShader *make_shader(const uint32_t *code, size_t size, SDL_GPUShaderStage stage,
                                  Uint32 samplers, Uint32 buffers, Uint32 uniforms)
{
    SDL_GPUShaderCreateInfo ci = {.code = (const Uint8 *)code, .code_size = size,
                                  .entrypoint = "main", .format = SDL_GPU_SHADERFORMAT_SPIRV,
                                  .stage = stage, .num_samplers = samplers,
                                  .num_storage_buffers = buffers,
                                  .num_uniform_buffers = uniforms};
    return SDL_CreateGPUShader(g.dev, &ci);
}

static void release_shaders(SDL_GPUShader *const *s, size_t n)
{
    /* (Releasing NULL would replace the error the caller reports.) */
    for (size_t k = 0; k < n; k++)
        if (s[k])
            SDL_ReleaseGPUShader(g.dev, s[k]);
}

/* mix: drawn over what is there by the blend constant's share. */
static SDL_GPUGraphicsPipeline *make_pipeline_mix(SDL_GPUShader *vs, SDL_GPUShader *fs,
                                                  const SDL_GPUTextureFormat *fmt, Uint32 n,
                                                  int mix)
{
    SDL_GPUColorTargetDescription ct[3] = {0};
    for (Uint32 k = 0; k < n; k++) {
        ct[k].format = fmt[k];
        if (mix)
            ct[k].blend_state = (SDL_GPUColorTargetBlendState){
                .enable_blend = true,
                .src_color_blendfactor = SDL_GPU_BLENDFACTOR_CONSTANT_COLOR,
                .dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_CONSTANT_COLOR,
                .color_blend_op = SDL_GPU_BLENDOP_ADD,
                .src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_CONSTANT_COLOR,
                .dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_CONSTANT_COLOR,
                .alpha_blend_op = SDL_GPU_BLENDOP_ADD};
    }
    SDL_GPUGraphicsPipelineCreateInfo ci = {
        .vertex_shader = vs, .fragment_shader = fs,
        .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .target_info = {.color_target_descriptions = ct, .num_color_targets = n}};
    return SDL_CreateGPUGraphicsPipeline(g.dev, &ci);
}

static SDL_GPUGraphicsPipeline *make_pipeline(SDL_GPUShader *vs, SDL_GPUShader *fs,
                                              const SDL_GPUTextureFormat *fmt, Uint32 n)
{
    return make_pipeline_mix(vs, fs, fmt, n, 0);
}

/* mip: between a texture's levels too, else only its first. */
static SDL_GPUSampler *make_sampler(SDL_GPUFilter f, int compare, int wrap, int mip)
{
    const SDL_GPUSamplerAddressMode at = wrap ? SDL_GPU_SAMPLERADDRESSMODE_REPEAT
                                              : SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    SDL_GPUSamplerCreateInfo ci = {
        .min_filter = f, .mag_filter = f,
        .mipmap_mode = mip ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST,
        .max_lod = mip ? 16.0f : 0.0f,
        .address_mode_u = at, .address_mode_v = at, .address_mode_w = at,
        .compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL, .enable_compare = compare != 0};
    return SDL_CreateGPUSampler(g.dev, &ci);
}

/* hd2d_gpu_triangles' pipelines, for the window and for screenshots. */
static int make_overlay_pipelines(SDL_GPUTextureFormat swap)
{
    SDL_GPUShader *sh[2] = {
        make_shader(spv_overlay_vert, sizeof spv_overlay_vert, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0,
                    1),
        make_shader(spv_overlay_frag, sizeof spv_overlay_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0,
                    0)};
    SDL_GPUColorTargetDescription ct = {
        .format = swap,
        .blend_state = {.enable_blend = true,
                        .src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA,
                        .dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
                        .color_blend_op = SDL_GPU_BLENDOP_ADD,
                        .src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO,
                        .dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE,
                        .alpha_blend_op = SDL_GPU_BLENDOP_ADD}};
    const SDL_GPUVertexBufferDescription vb = {.slot = 0, .pitch = sizeof(SDL_Vertex)};
    const SDL_GPUVertexAttribute va[2] = {
        {.location = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
         .offset = offsetof(SDL_Vertex, position)},
        {.location = 1, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
         .offset = offsetof(SDL_Vertex, color)}};
    const SDL_GPUGraphicsPipelineCreateInfo ci = {
        .vertex_shader = sh[0], .fragment_shader = sh[1],
        .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .vertex_input_state = {.vertex_buffer_descriptions = &vb, .num_vertex_buffers = 1,
                               .vertex_attributes = va, .num_vertex_attributes = 2},
        .target_info = {.color_target_descriptions = &ct, .num_color_targets = 1}};
    if (sh[0] && sh[1]) {
        g.p_tri_window = SDL_CreateGPUGraphicsPipeline(g.dev, &ci);
        ct.format = SHOT_FORMAT;
        g.p_tri_shot = g.p_tri_window ? SDL_CreateGPUGraphicsPipeline(g.dev, &ci) : NULL;
    }
    release_shaders(sh, 2);
    return g.p_tri_shot ? 0 : -1;
}

static int make_pipelines(void)
{
    SDL_GPUShader *vs = make_shader(spv_fullscreen_vert, sizeof spv_fullscreen_vert,
                                    SDL_GPU_SHADERSTAGE_VERTEX, 0, 0, 0);
    SDL_GPUShader *layers = make_shader(spv_layers_frag, sizeof spv_layers_frag,
                                        SDL_GPU_SHADERSTAGE_FRAGMENT, 5, 0, 1);
    SDL_GPUShader *emit = make_shader(spv_emit_frag, sizeof spv_emit_frag,
                                      SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 0, 1);
    SDL_GPUShader *gauss = make_shader(spv_gauss_frag, sizeof spv_gauss_frag,
                                       SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0, 1);
    SDL_GPUShader *present = make_shader(spv_present_frag, sizeof spv_present_frag,
                                         SDL_GPU_SHADERSTAGE_FRAGMENT, 14, 2, 1);
    SDL_GPUShader *coc = make_shader(spv_coc_frag, sizeof spv_coc_frag,
                                     SDL_GPU_SHADERSTAGE_FRAGMENT, 6, 2, 1);
    SDL_GPUShader *dofblur = make_shader(spv_dofblur_frag, sizeof spv_dofblur_frag,
                                         SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 0, 1);
    SDL_GPUShader *bright = make_shader(spv_bright_frag, sizeof spv_bright_frag,
                                        SDL_GPU_SHADERSTAGE_FRAGMENT, 5, 2, 1);
    const SDL_GPUTextureFormat gbuf[3] = {LIT_FORMAT, MAT_FORMAT, LIT_FORMAT},
                               planes[2] = {LIT_FORMAT, LIT_FORMAT}, shot = SHOT_FORMAT;
    const SDL_GPUTextureFormat swap = SDL_GetGPUSwapchainTextureFormat(g.dev, g.win);
    if (vs && emit && gauss && layers && coc && dofblur && bright && present) {
        g.p_emit = make_pipeline(vs, emit, gbuf, 1);
        g.p_gauss = g.p_emit ? make_pipeline(vs, gauss, gbuf, 1) : NULL;
        g.p_layers = !g.p_gauss ? NULL : make_pipeline(vs, layers, gbuf, 3);
        g.p_coc = g.p_layers ? make_pipeline(vs, coc, planes, 2) : NULL;
        g.p_dofblur = g.p_coc ? make_pipeline(vs, dofblur, planes, 2) : NULL;
        g.p_bright = g.p_dofblur ? make_pipeline(vs, bright, planes, 1) : NULL;
        g.p_bright2 = g.p_bright ? make_pipeline(vs, bright, planes, 2) : NULL;
        g.p_window = g.p_bright2 ? make_pipeline(vs, present, &swap, 1) : NULL;
        g.p_shot = g.p_window ? make_pipeline(vs, present, &shot, 1) : NULL;
        g.p_window_mix = g.p_shot ? make_pipeline_mix(vs, present, &swap, 1, 1) : NULL;
        g.p_shot_mix = g.p_window_mix ? make_pipeline_mix(vs, present, &shot, 1, 1) : NULL;
    }
    /* The pipelines keep what they need. */
    SDL_GPUShader *made[] = {vs, emit, gauss, layers, coc, dofblur, bright, present};
    release_shaders(made, sizeof made / sizeof *made);
    return g.p_shot_mix ? make_overlay_pipelines(swap) : -1;
}

/* The 3D diorama's pipelines and fixed-size textures. */
static int scene3d_make(void)
{
    /* One of the two is always there. */
    g.depth_format = SDL_GPUTextureSupportsFormat(g.dev, SDL_GPU_TEXTUREFORMAT_D32_FLOAT,
                                                  SDL_GPU_TEXTURETYPE_2D, DEPTH_USAGE)
                         ? SDL_GPU_TEXTUREFORMAT_D32_FLOAT : SDL_GPU_TEXTUREFORMAT_D24_UNORM;
    const SDL_GPUTextureUsageFlags in = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    if (!(g.t_vram = make_tex(SDL_GPU_TEXTUREFORMAT_R8G8_UNORM, in, 256, 128)) ||
        !(g.t_cgram = make_tex(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, in, 256, 1)) ||
        !(g.t_box = make_tex(SDL_GPU_TEXTUREFORMAT_R8_UNORM, in, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_overlay = make_tex(SDL_GPU_TEXTUREFORMAT_R8G8_UNORM, in, CT_SCENE_WORLD_STRIDE,
                                 S3D_OVERLAY_ROWS)))
        return -1;
    if (!(g.t_shadow = make_tex(g.depth_format, DEPTH_USAGE, S3D_SHADOW_SIZE, S3D_SHADOW_SIZE)) ||
        !(g.compare = make_sampler(SDL_GPU_FILTER_LINEAR, 1, 0, 0)) ||
        !(g.wrap = make_sampler(SDL_GPU_FILTER_LINEAR, 0, 1, 0)) ||
        !(g.wrap_nearest = make_sampler(SDL_GPU_FILTER_NEAREST, 0, 1, 0)) ||
        !(g.wrap_trilinear = make_sampler(SDL_GPU_FILTER_LINEAR, 0, 1, 1)) ||
        !(g.t_normals = make_tex(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, in, 1, 1)))
        return -1;
    SDL_GPUShader *sh[12] = {
        make_shader(spv_scene3d_vert, sizeof spv_scene3d_vert, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0,
                    1),
        make_shader(spv_scene3d_frag, sizeof spv_scene3d_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 7,
                    2, 1),
        make_shader(spv_fullscreen_vert, sizeof spv_fullscreen_vert, SDL_GPU_SHADERSTAGE_VERTEX, 0,
                    0, 0),
        make_shader(spv_ui3d_frag, sizeof spv_ui3d_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 0, 1),
        make_shader(spv_shadow3d_frag, sizeof spv_shadow3d_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 2,
                    1, 1),
        make_shader(spv_aoprep_frag, sizeof spv_aoprep_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 0,
                    1),
        make_shader(spv_ssao_frag, sizeof spv_ssao_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0, 1),
        make_shader(spv_aoblur_frag, sizeof spv_aoblur_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0,
                    1),
        make_shader(spv_easu3d_frag, sizeof spv_easu3d_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 0,
                    1),
        make_shader(spv_model3d_vert, sizeof spv_model3d_vert, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0,
                    1),
        make_shader(spv_model3d_frag, sizeof spv_model3d_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 7, 0,
                    2),
        make_shader(spv_modelshadow_frag, sizeof spv_modelshadow_frag,
                    SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0, 1)};
    int have = 1;
    for (int k = 0; k < 12; k++)
        have &= sh[k] != NULL;
    if (have) {
        const SDL_GPUTextureFormat fmt[2] = {LIT_FORMAT, MAT_FORMAT};
        const SDL_GPUColorTargetDescription ct[2] = {{.format = fmt[0]}, {.format = fmt[1]}};
        const SDL_GPUVertexBufferDescription vb = {.slot = 0, .pitch = sizeof(s3d_vertex)};
        const SDL_GPUVertexAttribute va[3] = {
            {.location = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
             .offset = offsetof(s3d_vertex, x)},
            {.location = 1, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
             .offset = offsetof(s3d_vertex, u)},
            {.location = 2, .format = SDL_GPU_VERTEXELEMENTFORMAT_UINT,
             .offset = offsetof(s3d_vertex, tile)}};
        /* An asset pack's model: a normal and a color for the tile. */
        const SDL_GPUVertexBufferDescription mvb = {.slot = 0, .pitch = sizeof(hd2d_mvertex)};
        const SDL_GPUVertexAttribute mva[4] = {
            {.location = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
             .offset = offsetof(hd2d_mvertex, x)},
            {.location = 1, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
             .offset = offsetof(hd2d_mvertex, u)},
            {.location = 3, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
             .offset = offsetof(hd2d_mvertex, nx)},
            {.location = 4, .format = SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM,
             .offset = offsetof(hd2d_mvertex, rgba)}};
        SDL_GPUGraphicsPipelineCreateInfo ci = {
            .vertex_shader = sh[0], .fragment_shader = sh[1],
            .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
            .vertex_input_state = {.vertex_buffer_descriptions = &vb, .num_vertex_buffers = 1,
                                   .vertex_attributes = va, .num_vertex_attributes = 3},
            .rasterizer_state = {.enable_depth_clip = true},
            .depth_stencil_state = {.compare_op = SDL_GPU_COMPAREOP_LESS,
                                    .enable_depth_test = true, .enable_depth_write = true},
            .target_info = {.color_target_descriptions = ct, .num_color_targets = 2,
                            .depth_stencil_format = g.depth_format,
                            .has_depth_stencil_target = true}};
        g.p_scene3d = SDL_CreateGPUGraphicsPipeline(g.dev, &ci);
        SDL_GPUGraphicsPipelineCreateInfo mi = ci;
        mi.vertex_shader = sh[9];
        mi.fragment_shader = sh[10];
        mi.vertex_input_state = (SDL_GPUVertexInputState){
            .vertex_buffer_descriptions = &mvb, .num_vertex_buffers = 1,
            .vertex_attributes = mva, .num_vertex_attributes = 4};
        g.p_model3d = g.p_scene3d ? SDL_CreateGPUGraphicsPipeline(g.dev, &mi) : NULL;
        /* The world map's front layer is on the same corners as its back one,
           drawn right after it. */
        ci.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
        g.p_world3d = g.p_model3d ? SDL_CreateGPUGraphicsPipeline(g.dev, &ci) : NULL;
        mi.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
        g.p_wmodel3d = g.p_world3d ? SDL_CreateGPUGraphicsPipeline(g.dev, &mi) : NULL;
        /* Its overlay plane: blended over by its opacity, the alphas (the
           depth, the ground's normal) and the depth buffer kept. */
        SDL_GPUColorTargetDescription over[2] = {ct[0], ct[1]};
        for (int k = 0; k < 2; k++)
            over[k].blend_state = (SDL_GPUColorTargetBlendState){
                .enable_blend = true,
                .src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA,
                .dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
                .color_blend_op = SDL_GPU_BLENDOP_ADD,
                .src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO,
                .dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE,
                .alpha_blend_op = SDL_GPU_BLENDOP_ADD};
        ci.target_info.color_target_descriptions = over;
        ci.depth_stencil_state.enable_depth_write = false;
        g.p_cloud3d = g.p_wmodel3d ? SDL_CreateGPUGraphicsPipeline(g.dev, &ci) : NULL;
        ci.depth_stencil_state.enable_depth_write = true;
        ci.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS;
        /* The shadow map: depth alone, pushed back a little (hd2d.c's
           glPolygonOffset). */
        ci.fragment_shader = sh[4];
        ci.rasterizer_state.enable_depth_bias = true;
        ci.rasterizer_state.depth_bias_slope_factor = 1.5f;
        ci.rasterizer_state.depth_bias_constant_factor = 2.0f;
        ci.target_info = (SDL_GPUGraphicsPipelineTargetInfo){
            .depth_stencil_format = g.depth_format, .has_depth_stencil_target = true};
        g.p_shadow3d = g.p_cloud3d ? SDL_CreateGPUGraphicsPipeline(g.dev, &ci) : NULL;
        ci.vertex_shader = sh[9];
        ci.fragment_shader = sh[11];
        ci.vertex_input_state = mi.vertex_input_state;
        g.p_mshadow3d = g.p_shadow3d ? SDL_CreateGPUGraphicsPipeline(g.dev, &ci) : NULL;
        const SDL_GPUTextureFormat ao = AO_FORMAT, up = UP_FORMAT;
        g.p_aoprep = g.p_mshadow3d ? make_pipeline(sh[2], sh[5], &ao, 1) : NULL;
        g.p_ssao = g.p_aoprep ? make_pipeline(sh[2], sh[6], &ao, 1) : NULL;
        g.p_aoblur = g.p_ssao ? make_pipeline(sh[2], sh[7], &ao, 1) : NULL;
        g.p_easu = g.p_aoblur ? make_pipeline(sh[2], sh[8], &up, 1) : NULL;
        g.p_ui3d_up = g.p_easu ? make_pipeline(sh[2], sh[3], &up, 1) : NULL;
        g.p_ui3d = g.p_ui3d_up ? make_pipeline(sh[2], sh[3], fmt, 2) : NULL;
    }
    release_shaders(sh, 12);
    return g.p_ui3d ? 0 : -1;
}

/* w x h RGBA8 texels a layer into t, layer after layer, then its mipmaps: a
   command buffer of its own each, waited for but for the last, so a large
   atlas needs one layer's staging memory. */
static int image_upload(SDL_GPUTexture *t, const uint8_t *rgba, int w, int h, int layers,
                        int levels)
{
    const size_t size = (size_t)w * (size_t)h * 4;
    const SDL_GPUTransferBufferCreateInfo ci = {.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                                                .size = (Uint32)size};
    SDL_GPUTransferBuffer *b = SDL_CreateGPUTransferBuffer(g.dev, &ci);
    int ok = b != NULL;
    for (int k = 0; k < layers && ok; k++) {
        void *p = SDL_MapGPUTransferBuffer(g.dev, b, false);
        SDL_GPUCommandBuffer *cmd = p ? SDL_AcquireGPUCommandBuffer(g.dev) : NULL;
        if (p) {
            memcpy(p, rgba + size * (size_t)k, size);
            SDL_UnmapGPUTransferBuffer(g.dev, b);
        }
        SDL_GPUCopyPass *cp = cmd ? SDL_BeginGPUCopyPass(cmd) : NULL;
        if (cp) {
            const SDL_GPUTextureTransferInfo src = {.transfer_buffer = b};
            const SDL_GPUTextureRegion dst = {.texture = t, .layer = (Uint32)k, .w = (Uint32)w,
                                              .h = (Uint32)h, .d = 1};
            SDL_UploadToGPUTexture(cp, &src, &dst, false);
            SDL_EndGPUCopyPass(cp);
        }
        const int last = k == layers - 1;
        if (cp && last && levels > 1)
            SDL_GenerateMipmapsForGPUTexture(cmd, t);
        ok = cp != NULL;
        if (cmd && last) {
            ok &= SDL_SubmitGPUCommandBuffer(cmd);
        } else if (cmd) {
            SDL_GPUFence *f = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
            ok &= f && SDL_WaitForGPUFences(g.dev, true, &f, 1);
            if (f)
                SDL_ReleaseGPUFence(g.dev, f);
        }
    }
    if (b)
        SDL_ReleaseGPUTransferBuffer(g.dev, b);   /* freed once the copy is done */
    return ok ? 0 : -1;
}

/* A texture for image_upload; type: 2D or 2D_ARRAY. */
static SDL_GPUTexture *make_image(SDL_GPUTextureType type, int w, int h, int layers, int levels)
{
    const SDL_GPUTextureCreateInfo ci = {
        .type = type, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
        .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER |
                 (levels > 1 ? SDL_GPU_TEXTUREUSAGE_COLOR_TARGET : 0),
        .width = (Uint32)w, .height = (Uint32)h, .layer_count_or_depth = (Uint32)layers,
        .num_levels = (Uint32)levels};
    return SDL_CreateGPUTexture(g.dev, &ci);
}

/* The atlas and its entries are these from now on. */
static void pack_atlas_set(SDL_GPUTexture *t, SDL_GPUBuffer *rects)
{
    if (g.t_pack)
        SDL_ReleaseGPUTexture(g.dev, g.t_pack);   /* (freed once no frame uses them) */
    if (g.b_rects)
        SDL_ReleaseGPUBuffer(g.dev, g.b_rects);
    g.t_pack = t;
    g.b_rects = rects;
}

/* No atlas: the shaders have something bound that they never read. */
static int pack_atlas_none(void)
{
    SDL_GPUTexture *t = make_image(SDL_GPU_TEXTURETYPE_2D_ARRAY, 1, 1, 1, 1);
    SDL_GPUBuffer *b = t ? make_buffer(SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ,
                                       PACK_ENTRY_WORDS * 2) : NULL;
    if (b) {
        pack_atlas_set(t, b);
        return 0;
    }
    if (t)
        SDL_ReleaseGPUTexture(g.dev, t);
    return -1;
}

/* size bytes into b (made with it), through cp. */
static int buffer_upload(SDL_GPUCopyPass *cp, SDL_GPUBuffer *b, const void *data, Uint32 size)
{
    const SDL_GPUTransferBufferCreateInfo ci = {.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                                                .size = size};
    SDL_GPUTransferBuffer *up = SDL_CreateGPUTransferBuffer(g.dev, &ci);
    void *p = up ? SDL_MapGPUTransferBuffer(g.dev, up, false) : NULL;
    if (p) {
        memcpy(p, data, size);
        SDL_UnmapGPUTransferBuffer(g.dev, up);
        SDL_UploadToGPUBuffer(cp, &(SDL_GPUTransferBufferLocation){.transfer_buffer = up},
                              &(SDL_GPUBufferRegion){.buffer = b, .size = size}, false);
    }
    if (up)
        SDL_ReleaseGPUTransferBuffer(g.dev, up);   /* freed once the copy is done */
    return p ? 0 : -1;
}

/* The atlas entries: PACK_ENTRY_WORDS 16-bit numbers each (packrect.glsl). */
static int rects_upload(SDL_GPUBuffer *b, const int *rects, int n)
{
    const size_t count = (size_t)n * PACK_ENTRY_WORDS;
    uint16_t *w = malloc(count * sizeof *w);
    SDL_GPUCommandBuffer *cmd = w ? SDL_AcquireGPUCommandBuffer(g.dev) : NULL;
    SDL_GPUCopyPass *cp = cmd ? SDL_BeginGPUCopyPass(cmd) : NULL;
    int bad = !cp;
    if (cp) {
        for (size_t k = 0; k < count; k++)
            w[k] = (uint16_t)rects[k];
        bad = buffer_upload(cp, b, w, (Uint32)(count * sizeof *w));
        SDL_EndGPUCopyPass(cp);
    }
    free(w);
    return (cmd && !SDL_SubmitGPUCommandBuffer(cmd)) || bad ? -1 : 0;
}

int hd2d_gpu_pack_atlas(const uint8_t *rgba, int size, int pages, const int *rects, int n)
{
    if (!g.dev)
        return -1;
    const int had = hd2d_pack_count() > 0;
    hd2d_pack_entries(0);
    if (!rgba || n <= 0 || size <= 0 || pages <= 0)
        return had ? pack_atlas_none() : 0;   /* (the old one's memory back) */
    if (had && pack_atlas_none())   /* before the new one is made */
        return -1;
    const int levels = hd2d_pack_levels(size);
    SDL_GPUTexture *t = make_image(SDL_GPU_TEXTURETYPE_2D_ARRAY, size, size, pages, levels);
    SDL_GPUBuffer *b = t ? make_buffer(SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ,
                                       (Uint32)n * PACK_ENTRY_WORDS * 2) : NULL;
    if (b && !image_upload(t, rgba, size, size, pages, levels) && !rects_upload(b, rects, n)) {
        pack_atlas_set(t, b);
        hd2d_pack_entries(n);
        return 0;
    }
    fprintf(stderr, "hd2d_gpu: asset packs: no atlas of %d x %dx%d: %s\n", pages, size, size,
            SDL_GetError());
    if (b)
        SDL_ReleaseGPUBuffer(g.dev, b);
    if (t)
        SDL_ReleaseGPUTexture(g.dev, t);
    return -1;
}

static void describe(void)
{
    const char *name = NULL, *driver = NULL;
#ifdef SDL_PROP_GPU_DEVICE_NAME_STRING   /* SDL 3.4 */
    SDL_PropertiesID p = SDL_GetGPUDeviceProperties(g.dev);
    name = SDL_GetStringProperty(p, SDL_PROP_GPU_DEVICE_NAME_STRING, NULL);
    driver = SDL_GetStringProperty(p, SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING, NULL);
#endif
    snprintf(g.desc, sizeof g.desc, "%s, %s, %s", SDL_GetGPUDeviceDriver(g.dev),
             name ? name : "unnamed device", driver ? driver : "unnamed driver");
}

int hd2d_gpu_init(SDL_Window *win)
{
    hd2d_gpu_shutdown();
    /* CT_HD2D_GPU_DEBUG=1: SDL's checks, and Vulkan's validation layers where installed. */
    const char *dbg = getenv("CT_HD2D_GPU_DEBUG");
    const char *step = "no SDL_GPU device";
    g.dev = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, dbg && *dbg == '1', NULL);
    if (!g.dev)
        goto bad;
    step = "cannot claim the window";
    if (!SDL_ClaimWindowForGPUDevice(g.dev, win))
        goto bad;
    g.win = win;
    g.vsync = 1;   /* a claimed window's default */
    step = "cannot make the pipelines";
    if (make_pipelines())
        goto bad;
    step = "cannot make the textures";
    const SDL_GPUTextureUsageFlags in = SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                   target = in | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    SDL_GPUTransferBufferCreateInfo tb = {.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                                          .size = UPLOAD_BYTES};
    if (!(g.t_color = make_tex(SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, in, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_layer = make_tex(SDL_GPU_TEXTUREFORMAT_R8_UNORM, in, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_behind = make_tex(SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, in, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_blayer = make_tex(SDL_GPU_TEXTUREFORMAT_R8_UNORM, in, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_back = make_tex(LIT_FORMAT, target, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_lit = make_tex(LIT_FORMAT, target, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_mat = make_tex(MAT_FORMAT, target, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_emit[0] = make_tex(LIT_FORMAT, target, EMIT_W, EMIT_H)) ||
        !(g.t_emit[1] = make_tex(LIT_FORMAT, target, EMIT_W, EMIT_H)) ||
        !(g.nearest = make_sampler(SDL_GPU_FILTER_NEAREST, 0, 0, 0)) ||
        !(g.linear = make_sampler(SDL_GPU_FILTER_LINEAR, 0, 0, 0)) ||
        !(g.trilinear = make_sampler(SDL_GPU_FILTER_LINEAR, 0, 0, 1)) ||
        !(g.b_map = make_buffer(SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, PACK_MAP_BYTES)) ||
        !(g.b_lut = make_buffer(SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, PACK_LUT_BYTES)) ||
        pack_atlas_none() ||
        !(g.upload = SDL_CreateGPUTransferBuffer(g.dev, &tb)))
        goto bad;
    if (scene3d_make())
        fprintf(stderr, "hd2d_gpu: no 3D diorama, its looks stay 2D: %s\n", SDL_GetError());
    describe();
    return 0;
bad:
    fail(step);
    hd2d_gpu_shutdown();
    return -1;
}

static void targets_free(void)
{
    SDL_GPUTexture *t[] = {g.t_half[0], g.t_half[1], g.t_fgh[0], g.t_fgh[1],
                           g.t_quarter[0], g.t_quarter[1], g.t_eighth[0], g.t_eighth[1],
                           g.t_soft[0], g.t_soft[1]};
    for (size_t k = 0; k < sizeof t / sizeof *t; k++)
        if (t[k])
            SDL_ReleaseGPUTexture(g.dev, t[k]);
    memset(g.t_half, 0, sizeof g.t_half);
    memset(g.t_fgh, 0, sizeof g.t_fgh);
    memset(g.t_quarter, 0, sizeof g.t_quarter);
    memset(g.t_eighth, 0, sizeof g.t_eighth);
    memset(g.t_soft, 0, sizeof g.t_soft);
    g.pic_w = g.pic_h = 0;
}

static void mesh_free(gpu_mesh *b)
{
    if (b->v)
        SDL_ReleaseGPUBuffer(g.dev, b->v);   /* (freed once no frame uses them) */
    if (b->i)
        SDL_ReleaseGPUBuffer(g.dev, b->i);
    if (b->up)
        SDL_ReleaseGPUTransferBuffer(g.dev, b->up);
    memset(b, 0, sizeof *b);
}

/* The asset packs' models of the last map. */
static void models_free(void)
{
    for (int k = 0; k < g.m.ntex; k++)
        if (g.m.tex[k].texture)
            SDL_ReleaseGPUTexture(g.dev, g.m.tex[k].texture);
    if (g.m.v)
        SDL_ReleaseGPUBuffer(g.dev, g.m.v);
    if (g.m.i)
        SDL_ReleaseGPUBuffer(g.dev, g.m.i);
    free(g.m.tex);
    free(g.m.part);
    memset(&g.m, 0, sizeof g.m);
}

static void scene3d_targets_free(void)
{
    SDL_GPUTexture *t[] = {g.v.lit, g.v.mat, g.v.depth, g.v.up, g.v.ao[0], g.v.ao[1], g.v.ao[2]};
    for (size_t k = 0; k < sizeof t / sizeof *t; k++)
        if (t[k])
            SDL_ReleaseGPUTexture(g.dev, t[k]);
    memset(&g.v, 0, sizeof g.v);
}

/* The 3D view's targets, made when it first draws: rw x rh, the upscaled
   picture's uw x uh and the ambient occlusion's aw x ah (0: none). */
static int scene3d_resize(int rw, int rh, int uw, int uh, int aw, int ah)
{
    if (rw == g.v.rw && rh == g.v.rh && uw == g.v.up_w && uh == g.v.up_h && aw == g.v.ao_w &&
        ah == g.v.ao_h)
        return 0;
    scene3d_targets_free();
    const SDL_GPUTextureUsageFlags use =
        SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    int ok = (g.v.lit = make_tex(LIT_FORMAT, use, rw, rh)) &&
             (g.v.mat = make_tex(MAT_FORMAT, use, rw, rh)) &&
             (g.v.depth = make_tex(g.depth_format, DEPTH_USAGE, rw, rh)) &&
             (!uw || (g.v.up = make_tex(UP_FORMAT, use, uw, uh)));
    for (int k = 0; ok && aw > 0 && k < 3; k++)
        ok = (g.v.ao[k] = make_tex(AO_FORMAT, use, aw, ah)) != NULL;
    if (!ok) {
        scene3d_targets_free();
        return -1;
    }
    g.v.rw = rw;
    g.v.rh = rh;
    g.v.up_w = uw;
    g.v.up_h = uh;
    g.v.ao_w = aw;
    g.v.ao_h = ah;
    return 0;
}

static int part(int size, int div) { return size / div < 1 ? 1 : size / div; }

/* The depth-of-field, bloom and side fill targets follow the picture's size. */
static int targets_resize(int pw, int ph)
{
    if (pw == g.pic_w && ph == g.pic_h)
        return 0;
    targets_free();   /* (SDL waits for the frames still using them) */
    const SDL_GPUTextureUsageFlags use =
        SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    for (int k = 0; k < 2; k++)
        if (!(g.t_half[k] = make_tex(LIT_FORMAT, use, part(pw, 2), part(ph, 2))) ||
            !(g.t_fgh[k] = make_tex(LIT_FORMAT, use, part(pw, 2), part(ph, 2))) ||
            !(g.t_quarter[k] = make_tex(LIT_FORMAT, use, part(pw, 4), part(ph, 4))) ||
            !(g.t_eighth[k] = make_tex(LIT_FORMAT, use, part(pw, 8), part(ph, 8))) ||
            !(g.t_soft[k] = make_tex(LIT_FORMAT, use, part(pw, 8), part(ph, 8)))) {
            targets_free();
            return -1;
        }
    g.pic_w = pw;
    g.pic_h = ph;
    return 0;
}

static void triangles_free(void)
{
    if (g.b_tri)
        SDL_ReleaseGPUBuffer(g.dev, g.b_tri);
    if (g.tri_up)
        SDL_ReleaseGPUTransferBuffer(g.dev, g.tri_up);
    g.b_tri = NULL;
    g.tri_up = NULL;
    g.tri_cap = 0;
}

void hd2d_gpu_shutdown(void)
{
    if (g.dev) {
        if (g.cmd)   /* on the way out in the middle of a frame */
            hd2d_gpu_end(NULL);
        SDL_WaitForGPUIdle(g.dev);
        SDL_ReleaseGPUTransferBuffer(g.dev, g.upload);
        SDL_ReleaseGPUTransferBuffer(g.dev, g.text_up);
        SDL_ReleaseGPUSampler(g.dev, g.nearest);
        SDL_ReleaseGPUSampler(g.dev, g.linear);
        SDL_GPUTexture *t[] = {g.t_color, g.t_layer, g.t_behind, g.t_blayer, g.t_lit, g.t_mat, g.t_back, g.t_osd, g.t_emit[0],
                               g.t_emit[1]};
        for (size_t k = 0; k < sizeof t / sizeof *t; k++)
            SDL_ReleaseGPUTexture(g.dev, t[k]);
        if (g.t_text)
            SDL_ReleaseGPUTexture(g.dev, g.t_text);
        targets_free();
        scene3d_targets_free();
        SDL_ReleaseGPUTexture(g.dev, g.t_vram);
        SDL_ReleaseGPUTexture(g.dev, g.t_cgram);
        SDL_ReleaseGPUTexture(g.dev, g.t_box);
        SDL_ReleaseGPUTexture(g.dev, g.t_overlay);
        SDL_ReleaseGPUTexture(g.dev, g.t_normals);
        SDL_ReleaseGPUSampler(g.dev, g.wrap);
        mesh_free(&g.map);
        mesh_free(&g.sprites);
        models_free();
        pack_atlas_set(NULL, NULL);
        SDL_ReleaseGPUBuffer(g.dev, g.b_map);
        SDL_ReleaseGPUBuffer(g.dev, g.b_lut);
        SDL_ReleaseGPUSampler(g.dev, g.trilinear);
        SDL_ReleaseGPUSampler(g.dev, g.wrap_nearest);
        SDL_ReleaseGPUSampler(g.dev, g.wrap_trilinear);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_model3d);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_wmodel3d);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_mshadow3d);
        SDL_ReleaseGPUTexture(g.dev, g.t_shadow);
        SDL_ReleaseGPUSampler(g.dev, g.compare);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_aoprep);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_ssao);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_aoblur);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_easu);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_ui3d_up);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_shadow3d);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_scene3d);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_world3d);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_cloud3d);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_ui3d);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_emit);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_gauss);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_layers);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_coc);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_dofblur);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_bright);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_bright2);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_window);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_shot);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_window_mix);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_shot_mix);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_tri_window);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_tri_shot);
        triangles_free();
        if (g.win)
            SDL_ReleaseWindowFromGPUDevice(g.dev, g.win);
        SDL_DestroyGPUDevice(g.dev);
        if (g.shown || g.skipped)
            fprintf(stderr, "hd2d_gpu: %ld frames presented, %ld skipped; released\n", g.shown,
                    g.skipped);
    }
    memset(&g, 0, sizeof g);
}

const char *hd2d_gpu_describe(void) { return g.desc; }

int hd2d_gpu_set_vsync(int on)
{
    if (!g.dev)
        return -1;
    SDL_GPUPresentMode m = SDL_GPU_PRESENTMODE_VSYNC;
    if (!on) {
        if (SDL_WindowSupportsGPUPresentMode(g.dev, g.win, SDL_GPU_PRESENTMODE_MAILBOX))
            m = SDL_GPU_PRESENTMODE_MAILBOX;
        else if (SDL_WindowSupportsGPUPresentMode(g.dev, g.win, SDL_GPU_PRESENTMODE_IMMEDIATE))
            m = SDL_GPU_PRESENTMODE_IMMEDIATE;
    }
    if (!SDL_SetGPUSwapchainParameters(g.dev, g.win, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, m))
        return fail("cannot set the present mode");
    g.vsync = on;
    fprintf(stderr, "hd2d_gpu: present mode %s\n", m == SDL_GPU_PRESENTMODE_MAILBOX ? "mailbox"
            : m == SDL_GPU_PRESENTMODE_IMMEDIATE ? "immediate" : "vsync");
    return on || m != SDL_GPU_PRESENTMODE_VSYNC ? 0 : -1;
}

static void copy_to(SDL_GPUCopyPass *cp, SDL_GPUTransferBuffer *b, Uint32 offset, SDL_GPUTexture *t,
                    int w, int h)
{
    SDL_GPUTextureTransferInfo src = {.transfer_buffer = b, .offset = offset};
    SDL_GPUTextureRegion dst = {.texture = t, .w = (Uint32)w, .h = (Uint32)h, .d = 1};
    SDL_UploadToGPUTexture(cp, &src, &dst, true);
}

/* A new message's mask into a texture of its size. Without one, no message. */
static void osd_upload(SDL_GPUCopyPass *cp, const char *text)
{
    uint8_t *mask;
    int w, h;
    SDL_ReleaseGPUTexture(g.dev, g.t_osd);
    g.t_osd = NULL;
    if (osd_text_mask(text, &mask, &w, &h))
        return;
    SDL_GPUTransferBufferCreateInfo ci = {.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                                          .size = (Uint32)w * (Uint32)h};
    SDL_GPUTransferBuffer *b = SDL_CreateGPUTransferBuffer(g.dev, &ci);
    void *p = b ? SDL_MapGPUTransferBuffer(g.dev, b, false) : NULL;
    if (p) {
        memcpy(p, mask, (size_t)w * h);
        SDL_UnmapGPUTransferBuffer(g.dev, b);
        g.t_osd = make_tex(SDL_GPU_TEXTUREFORMAT_R8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, w, h);
        if (g.t_osd)
            copy_to(cp, b, 0, g.t_osd, w, h);
        g.osd_w = w / OSD_OS;
        g.osd_h = h / OSD_OS;
    }
    SDL_ReleaseGPUTransferBuffer(g.dev, b);   /* freed once the copy is done */
    free(mask);
}

/* Room for size bytes of HD text. A buffer too small is let go: SDL frees it
   once the frames still reading it are done. 0, or -1 without one. */
static int text_room(Uint32 size)
{
    if (size <= g.text_cap)
        return 0;
    SDL_ReleaseGPUTransferBuffer(g.dev, g.text_up);
    const SDL_GPUTransferBufferCreateInfo ci = {.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                                                .size = size};
    g.text_up = SDL_CreateGPUTransferBuffer(g.dev, &ci);
    g.text_cap = g.text_up ? size : 0;
    return g.text_up ? 0 : -1;
}

/* The HD text's pixels, when they are other ones than g.t_text holds. */
static void text_upload(SDL_GPUCopyPass *cp, const hd2d_frame *f)
{
    if (g.text_ok && g.text_gen == f->text_gen)
        return;
    g.text_ok = 0;
    if (g.t_text && (g.text_w != f->text_w || g.text_h != f->text_h)) {
        SDL_ReleaseGPUTexture(g.dev, g.t_text);
        g.t_text = NULL;
    }
    if (!g.t_text)
        g.t_text = make_tex(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER,
                            f->text_w, f->text_h);
    const Uint32 size = (Uint32)f->text_w * (Uint32)f->text_h * 4;
    /* Cycled: a letter a frame, the frames still being drawn keep theirs. */
    void *p = g.t_text && !text_room(size) ? SDL_MapGPUTransferBuffer(g.dev, g.text_up, true)
                                           : NULL;
    if (p) {
        memcpy(p, f->text, size);
        SDL_UnmapGPUTransferBuffer(g.dev, g.text_up);
        copy_to(cp, g.text_up, 0, g.t_text, f->text_w, f->text_h);
        g.text_w = f->text_w;
        g.text_h = f->text_h;
        g.text_gen = f->text_gen;
        g.text_ok = 1;
    } else {
        fprintf(stderr, "hd2d_gpu: no memory for the HD text: %s\n", SDL_GetError());
    }
}

static int draw(SDL_GPUCommandBuffer *cmd, SDL_GPUGraphicsPipeline *pipe,
                const SDL_GPUColorTargetInfo *targets, Uint32 n_targets,
                const SDL_GPUTextureSamplerBinding *tex, Uint32 n_tex, const void *params,
                Uint32 size)
{
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cmd, targets, n_targets, NULL);
    if (!rp)
        return -1;
    SDL_BindGPUGraphicsPipeline(rp, pipe);
    if (pipe == g.p_window_mix || pipe == g.p_shot_mix)
        SDL_SetGPUBlendConstants(rp, (SDL_FColor){g.mix, g.mix, g.mix, g.mix});
    SDL_BindGPUFragmentSamplers(rp, 0, tex, n_tex);
    /* (for pack.glsl; the passes without it ignore them) */
    SDL_BindGPUFragmentStorageBuffers(rp, 0, (SDL_GPUBuffer *const[2]){g.b_map, g.b_rects}, 2);
    SDL_PushGPUFragmentUniformData(cmd, 0, params, size);
    SDL_DrawGPUPrimitives(rp, 3, 1, 0, 0);
    SDL_EndGPURenderPass(rp);
    return 0;
}

/* One H and V blur of t[0], w x h, by way of t[1]. */
static int blur(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *const t[2], int w, int h)
{
    for (int k = 0; k < 2; k++) {
        gauss_params gp = {.dir = {k ? 0.0f : 1.0f / (float)w, k ? 1.0f / (float)h : 0.0f}};
        SDL_GPUTextureSamplerBinding src = {t[k], g.linear};
        SDL_GPUColorTargetInfo ct = {.texture = t[!k], .load_op = SDL_GPU_LOADOP_DONT_CARE,
                                     .store_op = SDL_GPU_STOREOP_STORE};
        if (draw(cmd, g.p_gauss, &ct, 1, &src, 1, &gp, sizeof gp))
            return -1;
    }
    return 0;
}

/* 0: light sources, blurred (twice, H and V) -> the light map in t_emit[0]. */
static int light_map(SDL_GPUCommandBuffer *cmd, int ui_z)
{
    SDL_GPUColorTargetInfo ct = {.texture = g.t_emit[0], .load_op = SDL_GPU_LOADOP_DONT_CARE,
                                 .store_op = SDL_GPU_STOREOP_STORE};
    SDL_GPUTextureSamplerBinding in[2] = {{g.t_color, g.nearest}, {g.t_layer, g.nearest}};
    emit_params ep = {.threshold = 0.66f, .ui_z = ui_z};
    if (draw(cmd, g.p_emit, &ct, 1, in, 2, &ep, sizeof ep))
        return -1;
    return blur(cmd, g.t_emit, EMIT_W, EMIT_H) || blur(cmd, g.t_emit, EMIT_W, EMIT_H) ? -1 : 0;
}

/* The shaders' uTilt (planes.glsl). */
/* planes.glsl's, and in w the ambient occlusion's strength (ao.glsl; EASU
   applied it below a render scale of 1). */
static void tilt_params(const hd2d_frame *f, float tilt[4])
{
    tilt[0] = 0.5f, tilt[1] = f->focus_y, tilt[2] = f->tilt;
    tilt[3] = g.pic3d && g.v.ao[0] && !g.v.up ? g.v.ao_amt : 0.0f;
}

/* The shaders' uPack (pack.glsl): the map is the 2D picture's. */
static void pack_params(Sint32 pack[4])
{
    pack[0] = g.pack_on && !g.pic3d;
    pack[1] = g.pack_behind;
}

/* What ao.glsl reads: any texture where its strength is 0. */
static SDL_GPUTexture *ao_tex(void) { return g.v.ao[0] ? g.v.ao[0] : g.t_mat; }

/* The bloom source from the picture (pw x ph), or with pw 0 a copy of a
   smaller target (threshold < 0), into dst, w x h. plain, if not NULL, gets
   the picture unmasked too. */
static int bright(SDL_GPUCommandBuffer *cmd, const hd2d_frame *f, SDL_GPUTexture *src,
                  SDL_GPUTexture *dst, SDL_GPUTexture *plain, int w, int h, int pw, int ph,
                  float threshold)
{
    bright_params bp = {.size = {(float)w, (float)h}, .pic = {(float)pw, (float)ph},
                        .threshold = threshold};
    tilt_params(f, bp.tilt);
    pack_params(bp.pack);
    SDL_GPUTextureSamplerBinding in[5] = {{src, g.linear}, {g.p.mat, g.nearest},
                                          {g.p.back, g.linear}, {g.t_pack, g.trilinear},
                                          {g.t_behind, g.nearest}};
    SDL_GPUColorTargetInfo ct[2] = {{.texture = dst, .load_op = SDL_GPU_LOADOP_DONT_CARE,
                                     .store_op = SDL_GPU_STOREOP_STORE},
                                    {.texture = plain, .load_op = SDL_GPU_LOADOP_DONT_CARE,
                                     .store_op = SDL_GPU_STOREOP_STORE}};
    return draw(cmd, plain ? g.p_bright2 : g.p_bright, ct, plain ? 2 : 1, in, 5, &bp, sizeof bp);
}

/* The shaders' uFocus and uDof (dof.glsl); the focal plane is at depth 0.5,
   the foreground at layers.frag's depthOf(C_FORE). */
static void focus_params(const hd2d_frame *f, float focus[4], float dof[4])
{
    focus[0] = f->focus_y, focus[1] = f->focus_band, focus[2] = f->focus_ramp, focus[3] = 0.5f;
    dof[0] = f->dof_tilt, dof[1] = f->dof_depth, dof[2] = 0.22f, dof[3] = 0;
}

/* 2: depth of field: the blur amount and both planes at half size, then the
   variable blur, H and V -> t_half[0], t_fgh[0]. */
static int depth_of_field(SDL_GPUCommandBuffer *cmd, const hd2d_frame *f)
{
    int w = part(f->pw, 2), h = part(f->ph, 2);
    coc_params cp = {.size = {(float)w, (float)h}, .pic = {(float)f->pw, (float)f->ph}};
    focus_params(f, cp.focus, cp.dof);
    tilt_params(f, cp.tilt);
    pack_params(cp.pack);
    SDL_GPUColorTargetInfo to[2][2];
    memset(to, 0, sizeof to);
    for (int k = 0; k < 2; k++) {
        to[k][0].texture = g.t_half[k];
        to[k][1].texture = g.t_fgh[k];
        for (int i = 0; i < 2; i++) {
            to[k][i].load_op = SDL_GPU_LOADOP_DONT_CARE;
            to[k][i].store_op = SDL_GPU_STOREOP_STORE;
        }
    }
    SDL_GPUTextureSamplerBinding in[6] = {{g.p.lit, g.linear}, {g.p.back, g.linear},
                                          {g.p.mat, g.nearest}, {ao_tex(), g.nearest},
                                          {g.t_pack, g.trilinear}, {g.t_behind, g.nearest}};
    if (draw(cmd, g.p_coc, to[0], 2, in, 6, &cp, sizeof cp))
        return -1;
    for (int k = 0; k < 2; k++) {
        dofblur_params bp = {.dir = {k ? 0.0f : 1.0f / (float)w, k ? 1.0f / (float)h : 0.0f},
                             .radius = f->dof_radius};
        focus_params(f, bp.focus, bp.dof);
        SDL_GPUTextureSamplerBinding src[2] = {{g.t_half[k], g.linear}, {g.t_fgh[k], g.linear}};
        if (draw(cmd, g.p_dofblur, to[!k], 2, src, 2, &bp, sizeof bp))
            return -1;
    }
    return 0;
}

/* 3: bloom, two levels, and the soft copy that fills the sides, as hd2d.c's
   post; each only if wanted. One pass reads the picture for both. */
static int bloom_and_sides(SDL_GPUCommandBuffer *cmd, const hd2d_frame *f)
{
    int qw = part(f->pw, 4), qh = part(f->ph, 4), ew = part(f->pw, 8), eh = part(f->ph, 8);
    int sides = f->side_dim > 0.0f;
    if (!f->effects && !sides)
        return 0;
    /* t_quarter[1], the bloom blur's scratch, holds the plain copy until the
       soft copy is made; without bloom there is only that copy. */
    if (bright(cmd, f, g.p.lit, g.t_quarter[0], f->effects && sides ? g.t_quarter[1] : NULL, qw,
               qh, f->pw, f->ph, f->effects ? f->bloom_threshold : -1.0f))
        return -1;
    if (sides) {
        if (bright(cmd, f, g.t_quarter[f->effects ? 1 : 0], g.t_soft[0], NULL, ew, eh, 0, 0, -1.0f))
            return -1;
        for (int k = 0; k < 3; k++)
            if (blur(cmd, g.t_soft, ew, eh))
                return -1;
    }
    if (!f->effects)
        return 0;
    if (blur(cmd, g.t_quarter, qw, qh))
        return -1;
    if (f->bloom_quarter_only)
        return 0;
    return bright(cmd, f, g.t_quarter[0], g.t_eighth[0], NULL, ew, eh, 0, 0, -1.0f) ||
           blur(cmd, g.t_eighth, ew, eh) ? -1 : 0;
}

static int has_behind(const hd2d_source *s) { return s->behind && s->behind_layers; }

/* Say once per look and reason why a 3D look shows what it does. */
static void scene3d_say(int bit, const char *what)
{
    if (!(g.said >> bit & 1))
        fprintf(stderr, "hd2d_gpu: %s: %s\n", hd2d_preset_name(hd2d_preset()), what);
    g.said |= 1u << bit;
}

/* Say what the 3D view is drawn with, when that changes: the render scale (not
   its size alone, which follows the window's), the occlusion and the
   sharpening, as the look or the user's settings have them. */
static void scene3d_say_quality(const hd2d_frame *f)
{
    const hd2d_scene *o = &g.scene;
    const int pct = (o->render_w * 100 + f->pw / 2) / f->pw;
    if (pct == g.said_pct && o->ao_div == g.said_ao_div &&
        !memcmp(o->sharp, g.said_sharp, sizeof o->sharp))
        return;
    g.said_pct = pct;
    g.said_ao_div = o->ao_div;
    memcpy(g.said_sharp, o->sharp, sizeof o->sharp);
    char ao[32] = "off", sharp[32] = "off";
    if (o->ao_div)
        snprintf(ao, sizeof ao, "1/%d size", o->ao_div);
    if (o->sharp[0] > 1.5f)
        snprintf(sharp, sizeof sharp, "RCAS %.2f", o->sharp[1]);
    else if (o->sharp[0] > 0.5f)
        snprintf(sharp, sizeof sharp, "CAS");
    fprintf(stderr,
            "hd2d_gpu: %s: render scale %d%%: %dx%d, picture %dx%d%s; ambient occlusion %s; "
            "sharpening %s\n",
            hd2d_preset_name(hd2d_preset()), pct, o->render_w, o->render_h, f->pw, f->ph,
            g.v.up ? ", FSR 1" : "", ao, sharp);
}

/* Whether the frame is a 3D view this backend can draw, g.scene then
   describes it. What it can't draw yet stays the 2D view. */
static int scene3d_ready(const hd2d_source *s, const hd2d_frame *f, int offscreen)
{
    g.refused = 0;
    if (!g.p_ui3d || g.no3d || !s->st ||
        !hd2d_scene_begin(s->bgrx, s->layers, s->st, f, &g.scene))
        return 0;
    g.refused = 1;
    if (g.said_preset != hd2d_preset()) {   /* another look: say it all again */
        g.said_preset = hd2d_preset();
        g.said = 0;
        g.said_pct = 0;
    }
    const int world = g.scene.sc->mode == CT_SCENE_WORLD;
    if (!g.scene.map->ni) {
        if (world)
            scene3d_say(0, "no tiles or cells for the world map: 2D view");
        return 0;
    }
    if (!g.scene.sprites) {
        scene3d_say(1, "no memory for the sprites: 2D view");
        return 0;
    }
    const int rw = g.scene.render_w, rh = g.scene.render_h, div = g.scene.ao_div;
    const int up = rw != f->pw || rh != f->ph;
    if (offscreen && g.v.ok && (f->pw != g.v.pic_w || f->ph != g.v.pic_h)) {
        g.kept = g.v;
        g.have_kept = 1;
        memset(&g.v, 0, sizeof g.v);
    }
    if (scene3d_resize(rw, rh, up ? f->pw : 0, up ? f->ph : 0, div ? part(rw, div) : 0,
                       div ? part(rh, div) : 0)) {
        scene3d_say(3, "no memory for its targets: 2D view");
        return 0;
    }
    if (world)
        scene3d_say(g.scene.sprites_ni ? 6 : 7, g.scene.sprites_ni
                        ? "3D: drawing the world map and its sprites"
                        : "3D: drawing the world map, no sprite on screen");
    else if (g.scene.sprites_ni)
        scene3d_say(4, "3D: drawing the map and its sprites");
    else
        scene3d_say(2, "3D: drawing the map, no sprite on screen");
    if (g.scene.cloud_ni)
        scene3d_say(8, "3D: with the world map's clouds");
    scene3d_say_quality(f);
    g.refused = 0;
    return 1;
}

/* A step of the crossfade, for each frame of the window: towards the 3D view
   while there is a scene to draw, else away from it. */
static void fade_step(int to3d)
{
    g.amt = to3d ? fminf(g.amt + S3D_FADE_STEP, 1.0f) : fmaxf(g.amt - S3D_FADE_STEP, 0.0f);
}

/* The frame's numbers, and how much of it is the 3D view (returned). With no
   scene left (a battle starting) its last frame fades out, unless the window's
   size changed or it was lost. A screenshot shows the window's crossfade as
   it is, without a step. */
static float frame_begin(const hd2d_source *s, int w, int h, int offscreen, hd2d_frame *f)
{
    hd2d_frame_begin(s->bgrx, s->layers, s->st, w, h, offscreen, f);
    if (!has_behind(s))
        f->tilt = 0.0f;   /* nothing to reveal */
    g.draw3d = scene3d_ready(s, f, offscreen);
    const int same = f->pw == g.v.pic_w && f->ph == g.v.pic_h;
    if (!hd2d_wants_scene() || (!g.draw3d && !(g.v.ok && (same || offscreen)))) {
        if (!offscreen)
            g.amt = 0.0f;
        return 0.0f;
    }
    if (!offscreen) {
        fade_step(g.draw3d);
        return g.amt;
    }
    /* (the window may not have seen this scene come or go yet) */
    return g.draw3d ? fmaxf(g.amt, S3D_FADE_STEP) : fminf(g.amt, 1.0f - S3D_FADE_STEP);
}

/* A mesh into b, whose buffers are remade when it doesn't fit. Room for
   `spare` more quads is made with them. */
static int mesh_upload(SDL_GPUCopyPass *cp, gpu_mesh *b, const s3d_mesh *m, int spare)
{
    const Uint32 quad_v = 4 * sizeof *m->v, quad_i = 6 * sizeof *m->idx;
    const Uint32 n = (Uint32)m->ni / 6;
    b->ni = 0;
    if (!n)
        return 0;
    if (n > b->cap) {
        mesh_free(b);
        const Uint32 cap = n + (Uint32)spare;
        b->v = SDL_CreateGPUBuffer(g.dev, &(SDL_GPUBufferCreateInfo){
                                              .usage = SDL_GPU_BUFFERUSAGE_VERTEX,
                                              .size = cap * quad_v});
        b->i = SDL_CreateGPUBuffer(g.dev, &(SDL_GPUBufferCreateInfo){
                                              .usage = SDL_GPU_BUFFERUSAGE_INDEX,
                                              .size = cap * quad_i});
        b->up = SDL_CreateGPUTransferBuffer(g.dev, &(SDL_GPUTransferBufferCreateInfo){
                                                       .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                                                       .size = cap * (quad_v + quad_i)});
        if (!b->v || !b->i || !b->up) {
            mesh_free(b);
            return -1;
        }
        b->cap = cap;
    }
    /* Cycled: frames still being drawn keep what they were given. */
    uint8_t *p = SDL_MapGPUTransferBuffer(g.dev, b->up, true);
    if (!p)
        return -1;
    memcpy(p, m->v, n * quad_v);
    memcpy(p + n * quad_v, m->idx, n * quad_i);
    SDL_UnmapGPUTransferBuffer(g.dev, b->up);
    SDL_UploadToGPUBuffer(cp, &(SDL_GPUTransferBufferLocation){.transfer_buffer = b->up},
                          &(SDL_GPUBufferRegion){.buffer = b->v, .size = n * quad_v}, true);
    SDL_UploadToGPUBuffer(cp, &(SDL_GPUTransferBufferLocation){.transfer_buffer = b->up,
                                                               .offset = n * quad_v},
                          &(SDL_GPUBufferRegion){.buffer = b->i, .size = n * quad_i}, true);
    b->ni = n * 6;
    return 0;
}

/* The world map's normals, which come with its mesh. */
static int normals_upload(SDL_GPUCopyPass *cp)
{
    const int w = g.scene.normals_w, h = g.scene.normals_h;
    const Uint32 size = (Uint32)w * (Uint32)h * 4;
    if (w != g.normals_w || h != g.normals_h) {
        SDL_GPUTexture *t = make_tex(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                     SDL_GPU_TEXTUREUSAGE_SAMPLER, w, h);
        if (!t)
            return -1;
        SDL_ReleaseGPUTexture(g.dev, g.t_normals);
        g.t_normals = t;
        g.normals_w = w;
        g.normals_h = h;
    }
    SDL_GPUTransferBuffer *up = SDL_CreateGPUTransferBuffer(
        g.dev, &(SDL_GPUTransferBufferCreateInfo){.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                                                  .size = size});
    void *p = up ? SDL_MapGPUTransferBuffer(g.dev, up, false) : NULL;
    if (p) {
        memcpy(p, g.scene.normals, size);
        SDL_UnmapGPUTransferBuffer(g.dev, up);
        copy_to(cp, up, 0, g.t_normals, w, h);
    }
    if (up)
        SDL_ReleaseGPUTransferBuffer(g.dev, up);   /* (once the copy is done) */
    return p ? 0 : -1;
}

/* The asset packs' models on this map; without room for them it goes without. */
static void models_upload(SDL_GPUCopyPass *cp, const hd2d_models *m)
{
    models_free();
    if (!m)
        return;
    const Uint32 nv = (Uint32)m->nv * sizeof *m->v, ni = (Uint32)m->ni * sizeof *m->idx;
    g.m.v = make_buffer(SDL_GPU_BUFFERUSAGE_VERTEX, nv);
    g.m.i = make_buffer(SDL_GPU_BUFFERUSAGE_INDEX, ni);
    g.m.part = malloc((size_t)m->nparts * sizeof *g.m.part);
    g.m.tex = calloc((size_t)m->ntex + 1, sizeof *g.m.tex);
    int ok = g.m.v && g.m.i && g.m.part && g.m.tex && !buffer_upload(cp, g.m.v, m->v, nv) &&
             !buffer_upload(cp, g.m.i, m->idx, ni);
    for (int k = 0; k < m->ntex && ok; k++) {
        const hd2d_mtex *t = &m->tex[k];
        int levels = 1;
        while (t->linear && (t->w >> levels || t->h >> levels))
            levels++;
        SDL_GPUTexture *tex = make_image(SDL_GPU_TEXTURETYPE_2D, t->w, t->h, 1, levels);
        g.m.tex[k] = (SDL_GPUTextureSamplerBinding){tex, t->linear ? g.wrap_trilinear
                                                                   : g.wrap_nearest};
        g.m.ntex = k + 1;
        ok = tex && !image_upload(tex, t->rgba, t->w, t->h, 1, levels);
    }
    if (!ok) {
        fprintf(stderr, "hd2d_gpu: asset packs: no room for this map's models: %s\n",
                SDL_GetError());
        models_free();
        return;
    }
    memcpy(g.m.part, m->part, (size_t)m->nparts * sizeof *g.m.part);
    g.m.nparts = m->nparts;
}

/* The map's mesh when it is another one, the sprites' every frame. */
static int scene3d_upload(SDL_GPUCopyPass *cp)
{
    if (g.mesh_serial != g.scene.map_serial) {
        g.mesh_serial = 0;
        if (mesh_upload(cp, &g.map, g.scene.map, 0) ||
            (g.scene.normals && normals_upload(cp)))
            return -1;
        models_upload(cp, g.scene.models);
        g.mesh_serial = g.scene.map_serial;
    }
    return mesh_upload(cp, &g.sprites, g.scene.sprites, 256);
}

/* The indices from first to end. */
static void mesh_draw(SDL_GPURenderPass *rp, const gpu_mesh *b, Uint32 first, Uint32 end)
{
    end = end < b->ni ? end : b->ni;
    if (end <= first)
        return;
    SDL_BindGPUVertexBuffers(rp, 0, &(SDL_GPUBufferBinding){.buffer = b->v}, 1);
    SDL_BindGPUIndexBuffer(rp, &(SDL_GPUBufferBinding){.buffer = b->i},
                           SDL_GPU_INDEXELEMENTSIZE_32BIT);
    SDL_DrawGPUIndexedPrimitives(rp, end - first, 1, first, 0, 0);
}

/* The scene's map, from index first on, at each of its places, and the
   sprites. c.offset is this function's. */
static void scene_draw(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *rp, camera3d_params *c,
                       Uint32 first)
{
    for (int k = 0; k <= g.scene.n_copies; k++) {
        const int spr = k == g.scene.n_copies;
        c->offset[0] = spr ? 0.0f : g.scene.copies[k][0];
        c->offset[2] = spr ? 0.0f : g.scene.copies[k][1];
        SDL_PushGPUVertexUniformData(cmd, 0, c, sizeof *c);
        if (spr)
            mesh_draw(rp, &g.sprites, 0, (Uint32)g.scene.sprites_ni);
        else
            mesh_draw(rp, &g.map, first, g.map.ni);
    }
}

/* The asset packs' models at each of the map's places, with a pipeline whose
   fragment shader has model3d.glsl's texture and uniforms at those slots. */
static void models_draw(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *rp, camera3d_params *c,
                        Uint32 tex_slot, Uint32 uniform_slot)
{
    SDL_BindGPUVertexBuffers(rp, 0, &(SDL_GPUBufferBinding){.buffer = g.m.v}, 1);
    SDL_BindGPUIndexBuffer(rp, &(SDL_GPUBufferBinding){.buffer = g.m.i},
                           SDL_GPU_INDEXELEMENTSIZE_32BIT);
    for (int k = 0; k < g.scene.n_copies; k++) {
        c->offset[0] = g.scene.copies[k][0];
        c->offset[2] = g.scene.copies[k][1];
        SDL_PushGPUVertexUniformData(cmd, 0, c, sizeof *c);
        for (int i = 0; i < g.m.nparts; i++) {
            const hd2d_mpart *pt = &g.m.part[i];
            const int tex = pt->tex >= 0 && pt->tex < g.m.ntex;
            if (pt->count <= 0)
                continue;
            model_params mp = {.mode = {tex, pt->cutout}};
            memcpy(mp.color, pt->color, sizeof mp.color);
            const SDL_GPUTextureSamplerBinding none = {g.t_cgram, g.nearest};
            SDL_BindGPUFragmentSamplers(rp, tex_slot, tex ? &g.m.tex[pt->tex] : &none, 1);
            SDL_PushGPUFragmentUniformData(cmd, uniform_slot, &mp, sizeof mp);
            SDL_DrawGPUIndexedPrimitives(rp, (Uint32)pt->count, 1, (Uint32)pt->first, 0, 0);
        }
    }
}

static void vec4_of(float *o, const float *v) { memcpy(o, v, 3 * sizeof *o); }

/* OpenGL's clip space, z -w..w, to SDL_GPU's, z 0..w, with y the other way
   up. (Our y down becomes its y up; the light's y up becomes y down, which
   keeps the shadow map's rows as OpenGL has them.) */
static void clip_of(float *o, const float *in)
{
    for (int c = 0; c < 4; c++) {
        const float *m = &in[c * 4];
        o[c * 4 + 0] = m[0];
        o[c * 4 + 1] = -m[1];
        o[c * 4 + 2] = 0.5f * (m[2] + m[3]);
        o[c * 4 + 3] = m[3];
    }
}

/* The key light's shadow map: what stands up (walls, roofs, sprites). */
static int draw_shadow(SDL_GPUCommandBuffer *cmd, const float *light_mvp)
{
    const SDL_GPUDepthStencilTargetInfo dt = {
        .texture = g.t_shadow, .clear_depth = 1.0f, .load_op = SDL_GPU_LOADOP_CLEAR,
        .store_op = SDL_GPU_STOREOP_STORE, .stencil_load_op = SDL_GPU_LOADOP_DONT_CARE,
        .stencil_store_op = SDL_GPU_STOREOP_DONT_CARE, .cycle = true};
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cmd, NULL, 0, &dt);
    if (!rp)
        return -1;
    camera3d_params cam = {0};   /* (light_mvp goes unused here) */
    memcpy(cam.mvp, light_mvp, sizeof cam.mvp);
    memcpy(cam.light_mvp, light_mvp, sizeof cam.light_mvp);
    const Sint32 world[4] = {g.scene.sc->mode == CT_SCENE_WORLD};
    SDL_BindGPUGraphicsPipeline(rp, g.p_shadow3d);
    SDL_BindGPUFragmentSamplers(rp, 0,
                                (SDL_GPUTextureSamplerBinding[2]){{g.t_vram, g.nearest},
                                                                  {g.t_pack, g.trilinear}}, 2);
    SDL_BindGPUFragmentStorageBuffers(rp, 0, &g.b_rects, 1);
    SDL_PushGPUFragmentUniformData(cmd, 0, world, sizeof world);
    scene_draw(cmd, rp, &cam, (Uint32)g.scene.map->ni_floor);
    if (g.m.nparts) {
        SDL_BindGPUGraphicsPipeline(rp, g.p_mshadow3d);
        models_draw(cmd, rp, &cam, 0, 0);
    }
    SDL_EndGPURenderPass(rp);
    return 0;
}

/* The ambient occlusion into t_ao[0], from the 3D view's depth and material:
   its input, the occlusion, its blur both ways (hd2d.c's s3d_render). The
   passes that read the picture apply it (ao.glsl). */
static int ambient_occlusion(SDL_GPUCommandBuffer *cmd, const hd2d_scene *s)
{
    SDL_GPUColorTargetInfo ct[3];
    memset(ct, 0, sizeof ct);
    for (int k = 0; k < 3; k++) {
        ct[k].texture = g.v.ao[k];
        ct[k].load_op = SDL_GPU_LOADOP_DONT_CARE;
        ct[k].store_op = SDL_GPU_STOREOP_STORE;
    }
    aoprep_params pp = {.size = {(float)g.v.ao_w, (float)g.v.ao_h}, .focus = s->depth[0]};
    memcpy(pp.proj, s->proj, sizeof pp.proj);
    const SDL_GPUTextureSamplerBinding in[2] = {{g.v.depth, g.nearest}, {g.v.mat, g.nearest}};
    if (draw(cmd, g.p_aoprep, &ct[2], 1, in, 2, &pp, sizeof pp))
        return -1;

    ssao_params ap = {.radius = {s->ao_radius, (float)s->ao_samples, s->depth[0]},
                      .range = s->depth[1]};
    memcpy(ap.view, s->view, sizeof ap.view);
    memcpy(ap.proj, s->proj, sizeof ap.proj);
    for (int k = 0; k < s->ao_samples; k++)
        vec4_of(ap.kernel[k], &s->ao_kernel[k * 3]);
    const SDL_GPUTextureSamplerBinding prep = {g.v.ao[2], g.nearest};
    if (draw(cmd, g.p_ssao, &ct[0], 1, &prep, 1, &ap, sizeof ap))
        return -1;
    for (int k = 0; k < 2; k++) {
        const aoblur_params bp = {.dir = {!k, k}};
        const SDL_GPUTextureSamplerBinding src = {g.v.ao[k], g.nearest};
        if (draw(cmd, g.p_aoblur, &ct[!k], 1, &src, 1, &bp, sizeof bp))
            return -1;
    }
    return 0;
}

/* Below a render scale of 1: the 3D view, with its ambient occlusion, up to
   the picture's size into t_up (FSR 1's EASU; con0 is FsrEasuCon's). The
   present pass sharpens it (RCAS). */
static int upscale(SDL_GPUCommandBuffer *cmd, const hd2d_frame *f)
{
    const float sx = (float)g.v.rw / (float)f->pw, sy = (float)g.v.rh / (float)f->ph;
    const easu_params ep = {.con0 = {sx, sy, 0.5f * sx - 0.5f, 0.5f * sy - 0.5f},
                            .pic = {(float)f->pw, (float)f->ph},
                            .ao = g.v.ao[0] ? g.scene.ao : 0.0f};
    const SDL_GPUTextureSamplerBinding in[3] = {{g.v.lit, g.nearest}, {g.v.mat, g.nearest},
                                                {ao_tex(), g.nearest}};
    const SDL_GPUColorTargetInfo ct = {.texture = g.v.up, .load_op = SDL_GPU_LOADOP_DONT_CARE,
                                       .store_op = SDL_GPU_STOREOP_STORE, .cycle = true};
    return draw(cmd, g.p_easu, &ct, 1, in, 3, &ep, sizeof ep);
}

/* 1, for a 3D view: the shadow map, then the map's surfaces and the sprites
   with the camera and a depth buffer into t3_lit and t3_mat, then the UI flat
   over them (hd2d.c's s3d_render). */
static int draw_scene(SDL_GPUCommandBuffer *cmd, const hd2d_frame *f)
{
    const hd2d_scene *s = &g.scene;
    const int world = s->sc->mode == CT_SCENE_WORLD;
    camera3d_params cam = {0};
    clip_of(cam.mvp, s->mvp);
    clip_of(cam.light_mvp, s->light_mvp);
    if (draw_shadow(cmd, cam.light_mvp))
        return -1;
    scene3d_params sp = {.cam = {(float)s->sc->camera_x, (float)s->sc->camera_y, (float)world}};
    vec4_of(sp.light, s->light);
    vec4_of(sp.key, s->key);
    vec4_of(sp.ambient, s->ambient);
    vec4_of(sp.eye, s->eye);
    vec4_of(sp.misc, s->misc);
    sp.misc[3] = 1.0f / S3D_SHADOW_SIZE;
    memcpy(sp.fog, s->fog, sizeof sp.fog);
    memcpy(sp.depth, s->depth, sizeof sp.depth);

    sp.light[3] = s->pack_lut != NULL;
    sp.cloud_clear[3] = s->time;
    if (s->cloud_ni) {
        memcpy(sp.overlay, s->overlay, sizeof sp.overlay);
        vec4_of(sp.cloud, s->cloud);
        memcpy(sp.cloud_clear, s->cloud_clear, sizeof s->cloud_clear);
        sp.cloud_clear[2] = (float)s->sc->layer[2].chr_base;
    }

    const SDL_FColor around = {s->around[0], s->around[1], s->around[2], 1.0f};
    SDL_GPUColorTargetInfo ct[2] = {
        {.texture = g.v.lit, .clear_color = around, .load_op = SDL_GPU_LOADOP_CLEAR,
         .store_op = SDL_GPU_STOREOP_STORE, .cycle = true},
        {.texture = g.v.mat, .clear_color = around, .load_op = SDL_GPU_LOADOP_CLEAR,
         .store_op = SDL_GPU_STOREOP_STORE, .cycle = true}};
    const SDL_GPUDepthStencilTargetInfo dt = {
        .texture = g.v.depth, .clear_depth = 1.0f, .load_op = SDL_GPU_LOADOP_CLEAR,
        .store_op = s->ao > 0.0f ? SDL_GPU_STOREOP_STORE : SDL_GPU_STOREOP_DONT_CARE,
        .stencil_load_op = SDL_GPU_LOADOP_DONT_CARE,
        .stencil_store_op = SDL_GPU_STOREOP_DONT_CARE, .cycle = true};
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cmd, ct, 2, &dt);
    if (!rp)
        return -1;
    const SDL_GPUTextureSamplerBinding tex[7] = {{g.t_vram, g.nearest}, {g.t_cgram, g.nearest},
                                                 {g.t_emit[0], g.linear}, {g.t_shadow, g.compare},
                                                 {g.t_normals, g.wrap}, {g.t_overlay, g.nearest},
                                                 {g.t_pack, g.trilinear}};
    SDL_GPUBuffer *const pack[2] = {g.b_rects, g.b_lut};
    if (g.m.nparts) {   /* the asset packs' models, first, as hd2d.c */
        SDL_BindGPUGraphicsPipeline(rp, world ? g.p_wmodel3d : g.p_model3d);
        SDL_BindGPUFragmentSamplers(rp, 0, tex, 7);
        SDL_PushGPUFragmentUniformData(cmd, 0, &sp, sizeof sp);
        models_draw(cmd, rp, &cam, 6, 1);
    }
    SDL_BindGPUGraphicsPipeline(rp, world ? g.p_world3d : g.p_scene3d);
    SDL_BindGPUFragmentSamplers(rp, 0, tex, 7);
    SDL_BindGPUFragmentStorageBuffers(rp, 0, pack, 2);
    SDL_PushGPUFragmentUniformData(cmd, 0, &sp, sizeof sp);
    scene_draw(cmd, rp, &cam, 0);
    if (s->cloud_ni) {   /* over the ground and the sprites, under the UI */
        sp.cam[3] = 1.0f;
        SDL_BindGPUGraphicsPipeline(rp, g.p_cloud3d);
        SDL_BindGPUFragmentSamplers(rp, 0, tex, 7);
        SDL_BindGPUFragmentStorageBuffers(rp, 0, pack, 2);
        SDL_PushGPUFragmentUniformData(cmd, 0, &sp, sizeof sp);
        mesh_draw(rp, &g.sprites, (Uint32)s->sprites_ni, (Uint32)(s->sprites_ni + s->cloud_ni));
    }
    SDL_EndGPURenderPass(rp);

    /* (before the UI covers the material) */
    if (s->ao > 0.0f && ambient_occlusion(cmd, s))
        return -1;

    if (g.v.up && upscale(cmd, f))
        return -1;

    /* The UI, at the picture's size whatever the render scale. */
    for (int k = 0; k < 2; k++) {
        ct[k].load_op = SDL_GPU_LOADOP_LOAD;
        ct[k].cycle = false;
    }
    if (g.v.up)
        ct[0].texture = g.v.up;
    const ui3d_params up = {.pic = {(float)f->pw, (float)f->ph},
                            .ui_z = world ? -1 : f->ui_z,   /* (its BG3 is clouds) */
                            .encode = g.v.up != NULL};
    const SDL_GPUTextureSamplerBinding ui[3] = {{g.t_color, g.nearest}, {g.t_layer, g.nearest},
                                                {g.t_box, g.nearest}};
    return draw(cmd, g.v.up ? g.p_ui3d_up : g.p_ui3d, ct, g.v.up ? 1 : 2, ui, 3, &up, sizeof up);
}

/* 1: classify and light, at the console's size (hd2d.c's light_pass). */
static int light_layers(SDL_GPUCommandBuffer *cmd, const hd2d_frame *f)
{
    layers_params lp = {.amount = {f->relief, f->shadow, f->ao, f->rim},
                        .light_dir = {-0.5f, -0.65f, 0.58f, f->point_light},
                        .key = {0.55f, 0.51f, 0.44f, 0},
                        .ambient = {0.47f, 0.5f, 0.58f, 0},
                        .haze = {0.75f, 0.82f, 0.95f, f->haze},
                        .misc = {f->ui_z, 3, 4, 0}};
    SDL_GPUColorTargetInfo gbuf[3] = {
        {.texture = g.t_lit, .load_op = SDL_GPU_LOADOP_DONT_CARE, .store_op = SDL_GPU_STOREOP_STORE,
         .cycle = true},
        {.texture = g.t_mat, .load_op = SDL_GPU_LOADOP_DONT_CARE, .store_op = SDL_GPU_STOREOP_STORE,
         .cycle = true},
        {.texture = g.t_back, .load_op = SDL_GPU_LOADOP_DONT_CARE, .store_op = SDL_GPU_STOREOP_STORE,
         .cycle = true}};
    SDL_GPUTextureSamplerBinding in[5] = {{g.t_color, g.nearest}, {g.t_layer, g.nearest},
                                          {g.t_emit[0], g.linear}, {g.t_behind, g.nearest},
                                          {g.t_blayer, g.nearest}};
    return draw(cmd, g.p_layers, gbuf, 3, in, 5, &lp, sizeof lp);
}

/* n 16-bit words, low byte first. */
static void put_words(uint8_t *o, const uint16_t *w, Uint32 n)
{
    for (Uint32 k = 0; k < n; k++) {
        o[2 * k] = (uint8_t)w[k];
        o[2 * k + 1] = (uint8_t)(w[k] >> 8);
    }
}

/* 2-4: the passes that read the picture, the 2D view or (is3d) the 3D one,
   into out; mix < 1: mixed over what is there by that much. */
static int picture(SDL_GPUCommandBuffer *cmd, SDL_GPUGraphicsPipeline *pipe, SDL_GPUTexture *out,
                   const hd2d_frame *f, int is3d, float mix)
{
    hd2d_frame plain;
    if (!is3d && f->plain) {
        plain = *f;
        plain.effects = 0;
        f = &plain;
    }
    g.pic3d = is3d;
    g.p.lit = !is3d ? g.t_lit : g.v.up ? g.v.up : g.v.lit;
    g.p.mat = is3d ? g.v.mat : g.t_mat;
    g.p.back = is3d ? g.v.lit : g.t_back;

    if (targets_resize(f->pw, f->ph) ||
        (f->effects && depth_of_field(cmd, f)) || bloom_and_sides(cmd, f))
        return -1;

    /* 4: upscale, depth of field, bloom, side fill, grade, message, at the output size. */
    float unit = (float)(f->ph / 180 > 2 ? f->ph / 180 : 2);
    present_params pp = {
        .rect = {(float)f->px, (float)f->py, (float)f->pw, (float)f->ph},
        .osd_rect = {f->px + unit * 4, f->py + unit * 4, g.osd_w * unit, g.osd_h * unit},
        .exposure = f->exposure, .saturation = f->saturation, .contrast = f->contrast,
        .vignette = f->vignette, .grain = f->grain, .split = f->split, .time = f->time,
        .osd_alpha = g.t_osd ? f->osd_alpha : 0.0f, .effects = f->effects, .debug = f->debug,
        .bloom = f->bloom, .side_dim = f->side_dim};
    focus_params(f, pp.focus, pp.dof);
    tilt_params(f, pp.tilt);
    pack_params(pp.pack);
    /* (sharpening works on the output's pixels: not for a screenshot of another size) */
    if (is3d && f->pw == g.v.pic_w && f->ph == g.v.pic_h)
        memcpy(pp.sharp, g.v.sharp, sizeof g.v.sharp);
    const int text = f->text && g.text_ok;
    if (text)
        memcpy(pp.text_rect, f->text_rect, sizeof pp.text_rect);
    SDL_GPUColorTargetInfo ct = {.texture = out,
                                 .load_op = mix < 1.0f ? SDL_GPU_LOADOP_LOAD
                                                       : SDL_GPU_LOADOP_DONT_CARE,
                                 .store_op = SDL_GPU_STOREOP_STORE};
    SDL_GPUTextureSamplerBinding pic[14] = {{g.p.lit, g.linear}, {g.p.mat, g.nearest},
                                           {g.t_color, g.nearest},
                                           {g.t_osd ? g.t_osd : g.t_mat, g.nearest},
                                           {g.t_quarter[0], g.linear},
                                           {f->bloom_quarter_only ? g.t_quarter[0]
                                                                  : g.t_eighth[0], g.linear},
                                           {g.p.back, g.linear}, {g.t_half[0], g.linear},
                                           {g.t_fgh[0], g.linear}, {g.t_soft[0], g.linear},
                                           {ao_tex(), g.nearest},
                                           {text ? g.t_text : g.t_mat, g.linear},
                                           {g.t_pack, g.trilinear}, {g.t_behind, g.nearest}};
    g.mix = mix;
    return draw(cmd, pipe, &ct, 1, pic, 14, &pp, sizeof pp);
}

/* Record the whole frame, into out; mix: how much of it is the 3D view; pipe
   and pipe_mix: present.frag's for out, the second mixing over it. The caller
   submits cmd whatever this returns. */
static int record(SDL_GPUCommandBuffer *cmd, SDL_GPUGraphicsPipeline *pipe,
                  SDL_GPUGraphicsPipeline *pipe_mix, SDL_GPUTexture *out, const hd2d_source *s,
                  const hd2d_frame *f, float mix)
{
    /* Without the behind G-buffer the front layer stands in for it, as in
       hd2d.c. */
    int have_behind = has_behind(s);
    const Uint32 behind_at = FRAME_BYTES + LAYER_BYTES;
    uint8_t *p = SDL_MapGPUTransferBuffer(g.dev, g.upload, true);
    if (!p)
        return -1;
    memcpy(p, s->bgrx, FRAME_BYTES);
    memcpy(p + FRAME_BYTES, s->layers, LAYER_BYTES);
    memcpy(p + behind_at, have_behind ? s->behind : s->bgrx, FRAME_BYTES);
    memcpy(p + behind_at + FRAME_BYTES, have_behind ? s->behind_layers : s->layers, LAYER_BYTES);
    if (g.draw3d) {
        put_words(p + VRAM_AT, g.scene.sc->vram, VRAM_BYTES / 2);
        if (g.scene.cloud_ni)
            put_words(p + OVERLAY_AT, g.scene.sc->layer[2].tiles,
                      CT_SCENE_WORLD_STRIDE * (Uint32)g.scene.sc->overlay_h);
        memcpy(p + PAL_AT, g.scene.palette, PAL_BYTES);
        memcpy(p + BOX_AT, g.scene.box, LAYER_BYTES);
        if (g.scene.pack_lut)
            memcpy(p + PACK_LUT_AT, g.scene.pack_lut, PACK_LUT_BYTES);
    }
    g.pack_on = f->pack_map != NULL;
    g.pack_behind = have_behind;
    if (g.pack_on)
        memcpy(p + PACK_MAP_AT, f->pack_map, PACK_MAP_BYTES);
    SDL_UnmapGPUTransferBuffer(g.dev, g.upload);
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
    if (!cp)
        return -1;
    copy_to(cp, g.upload, 0, g.t_color, SCHED_WIDTH, SCHED_HEIGHT);
    copy_to(cp, g.upload, FRAME_BYTES, g.t_layer, SCHED_WIDTH, SCHED_HEIGHT);
    copy_to(cp, g.upload, behind_at, g.t_behind, SCHED_WIDTH, SCHED_HEIGHT);
    copy_to(cp, g.upload, behind_at + FRAME_BYTES, g.t_blayer, SCHED_WIDTH, SCHED_HEIGHT);
    if (f->osd_text)
        osd_upload(cp, f->osd_text);
    if (f->text)
        text_upload(cp, f);
    if (g.pack_on)
        SDL_UploadToGPUBuffer(cp, &(SDL_GPUTransferBufferLocation){.transfer_buffer = g.upload,
                                                                   .offset = PACK_MAP_AT},
                              &(SDL_GPUBufferRegion){.buffer = g.b_map, .size = PACK_MAP_BYTES},
                              true);
    int bad = 0;
    if (g.draw3d) {
        if (g.scene.pack_lut)
            SDL_UploadToGPUBuffer(cp, &(SDL_GPUTransferBufferLocation){.transfer_buffer = g.upload,
                                                                       .offset = PACK_LUT_AT},
                                  &(SDL_GPUBufferRegion){.buffer = g.b_lut,
                                                         .size = PACK_LUT_BYTES}, true);
        copy_to(cp, g.upload, VRAM_AT, g.t_vram, 256, 128);
        copy_to(cp, g.upload, PAL_AT, g.t_cgram, 256, 1);
        copy_to(cp, g.upload, BOX_AT, g.t_box, SCHED_WIDTH, SCHED_HEIGHT);
        if (g.scene.cloud_ni)
            copy_to(cp, g.upload, OVERLAY_AT, g.t_overlay, CT_SCENE_WORLD_STRIDE,
                    g.scene.sc->overlay_h);
        bad = scene3d_upload(cp);
    }
    SDL_EndGPUCopyPass(cp);
    if (bad) {   /* this frame is lost, the next ones are 2D */
        scene3d_say(5, "no memory for its geometry: 2D view");
        g.no3d = 1;
        g.v.ok = 0;
        return -1;
    }

    if (light_map(cmd, f->ui_z))
        return -1;

    /* The 2D view, and over it the 3D one or its last frame; crossfading,
       both, each through all the passes. The message is in both, so it keeps
       its strength. */
    if (mix < 1.0f && (light_layers(cmd, f) || picture(cmd, pipe, out, f, 0, 1.0f)))
        return -1;
    if (mix <= 0.0f)
        return 0;
    if (g.draw3d) {
        g.v.ok = 0;
        if (draw_scene(cmd, f))
            return -1;
        g.v.ok = 1;
        g.v.pic_w = f->pw;
        g.v.pic_h = f->ph;
        g.v.ao_amt = g.scene.ao;
        memcpy(g.v.sharp, g.scene.sharp, sizeof g.v.sharp);
    }
    hd2d_frame f3 = *f;
    f3.tilt = g.v.up ? -2.0f : -1.0f;   /* planes.glsl: one plane */
    f3.dof_tilt = f->dof3_tilt;
    f3.dof_depth = f->dof3_depth;
    return picture(cmd, mix < 1.0f ? pipe_mix : pipe, out, &f3, 1, mix);
}

SDL_GPUDevice *hd2d_gpu_device(void) { return g.dev; }

SDL_GPUTextureFormat hd2d_gpu_format(void)
{
    return g.dev ? SDL_GetGPUSwapchainTextureFormat(g.dev, g.win) : SDL_GPU_TEXTUREFORMAT_INVALID;
}

static void capture_free(void)
{
    if (g.t_cap)
        SDL_ReleaseGPUTexture(g.dev, g.t_cap);
    if (g.cap_buf)
        SDL_ReleaseGPUTransferBuffer(g.dev, g.cap_buf);
    g.t_cap = NULL;
    g.cap_buf = NULL;
}

/* The swapchain can't be read back: a captured frame is drawn into a texture
   of its format and size, which hd2d_gpu_end reads and copies to the window.
   read 0: only copied (a timed frame). */
static int capture_make(int read)
{
    SDL_GPUTransferBufferCreateInfo ci = {.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,
                                          .size = g.w * g.h * 4};
    g.t_cap = make_tex(hd2d_gpu_format(),
                       SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, (int)g.w,
                       (int)g.h);
    g.cap_buf = g.t_cap && read ? SDL_CreateGPUTransferBuffer(g.dev, &ci) : NULL;
    if (g.t_cap && (g.cap_buf || !read))
        return 0;
    capture_free();
    return -1;
}

/* The picture with hd2d_set_timing on, into t_cap: on its own, so that the
   clock has what hd2d_render's has: the analysis, the uploads and the drawing,
   not the wait for the window's texture nor the menu or the overlays. */
static int record_timed(const hd2d_source *s)
{
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g.dev);
    if (!cmd)
        return -1;
    if (!SDL_WaitForGPUIdle(g.dev)) {
        SDL_CancelGPUCommandBuffer(cmd);
        return -1;
    }
    const uint64_t t0 = SDL_GetPerformanceCounter();
    hd2d_frame f;
    const float mix = frame_begin(s, (int)g.w, (int)g.h, 0, &f);
    if (record(cmd, g.p_window, g.p_window_mix, g.t_cap, s, &f, mix)) {
        SDL_CancelGPUCommandBuffer(cmd);
        return -1;
    }
    SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    if (!fence)
        return -1;
    const bool ok = SDL_WaitForGPUFences(g.dev, true, &fence, 1);
    hd2d_note_ms((double)(SDL_GetPerformanceCounter() - t0) * 1000.0 /
                 (double)SDL_GetPerformanceFrequency());
    SDL_ReleaseGPUFence(g.dev, fence);
    return ok ? 0 : -1;
}

/* begin's picture. 0, or -1. */
static int begin_picture(SDL_GPUCommandBuffer *cmd, const hd2d_source *s, int capture)
{
    const int timed = hd2d_timing();
    if ((capture || timed) && capture_make(capture))
        return -1;
    if (timed)
        return record_timed(s);
    hd2d_frame f;
    const float mix = frame_begin(s, (int)g.w, (int)g.h, 0, &f);
    return record(cmd, g.p_window, g.p_window_mix, g.t_cap ? g.t_cap : g.swap, s, &f, mix);
}

int hd2d_gpu_begin(const hd2d_source *s, int capture, int *w, int *h)
{
    if (!g.dev || g.cmd)
        return -1;
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g.dev);
    if (!cmd)
        return fail("no command buffer");
    g.swap = NULL;
    /* Paced by the timer, a busy GPU costs a picture, not the game's time. */
    bool ok = g.vsync || capture
                  ? SDL_WaitAndAcquireGPUSwapchainTexture(cmd, g.win, &g.swap, &g.w, &g.h)
                  : SDL_AcquireGPUSwapchainTexture(cmd, g.win, &g.swap, &g.w, &g.h);
    if (!ok) {
        fail("no swapchain texture");
        SDL_CancelGPUCommandBuffer(cmd);
        return -1;
    }
    if (!g.swap || g.w < 8 || g.h < 8) {
        g.skipped++;
        /* The crossfade keeps the game's time. */
        fade_step(hd2d_scene_wanted(s->st) && s->st && g.p_ui3d && !g.no3d && !g.refused);
        return SDL_SubmitGPUCommandBuffer(cmd) ? 0 : fail("cannot submit the frame");
    }
    if (begin_picture(cmd, s, capture)) {
        fail("cannot draw the frame");
        g.v.ok = 0;
        g.text_ok = 0;
        SDL_SubmitGPUCommandBuffer(cmd);   /* (one with a swapchain texture can't be cancelled) */
        capture_free();
        return -1;
    }
    g.cmd = cmd;
    *w = (int)g.w;
    *h = (int)g.h;
    return 1;
}

void hd2d_gpu_target(SDL_GPUCommandBuffer **cmd, SDL_GPUTexture **target)
{
    *cmd = g.cmd;
    *target = !g.cmd ? NULL : g.t_cap ? g.t_cap : g.swap;
}

/* hd2d_gpu_triangles into t, w x h. 0, or -1 with nothing drawn. */
static int triangles(SDL_GPUCommandBuffer *cmd, SDL_GPUGraphicsPipeline *pipe, SDL_GPUTexture *t,
                     int w, int h, const SDL_Vertex *v, int n)
{
    if (n < 3)
        return 0;
    const Uint32 size = (Uint32)n * sizeof *v;
    if ((Uint32)n > g.tri_cap) {
        triangles_free();
        const Uint32 cap = (Uint32)n + (Uint32)n / 2;   /* (it changes as fingers press) */
        const SDL_GPUTransferBufferCreateInfo ci = {.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                                                    .size = cap * sizeof *v};
        g.b_tri = make_buffer(SDL_GPU_BUFFERUSAGE_VERTEX, ci.size);
        g.tri_up = g.b_tri ? SDL_CreateGPUTransferBuffer(g.dev, &ci) : NULL;
        if (!g.tri_up) {
            triangles_free();
            return -1;
        }
        g.tri_cap = cap;
    }
    /* Cycled: frames still being drawn keep what they were given. */
    void *p = SDL_MapGPUTransferBuffer(g.dev, g.tri_up, true);
    if (!p)
        return -1;
    memcpy(p, v, size);
    SDL_UnmapGPUTransferBuffer(g.dev, g.tri_up);
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
    if (!cp)
        return -1;
    SDL_UploadToGPUBuffer(cp, &(SDL_GPUTransferBufferLocation){.transfer_buffer = g.tri_up},
                          &(SDL_GPUBufferRegion){.buffer = g.b_tri, .size = size}, true);
    SDL_EndGPUCopyPass(cp);
    const SDL_GPUColorTargetInfo ct = {.texture = t, .load_op = SDL_GPU_LOADOP_LOAD,
                                       .store_op = SDL_GPU_STOREOP_STORE};
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cmd, &ct, 1, NULL);
    if (!rp)
        return -1;
    const float out[4] = {(float)w, (float)h};
    SDL_BindGPUGraphicsPipeline(rp, pipe);
    SDL_BindGPUVertexBuffers(rp, 0, &(SDL_GPUBufferBinding){.buffer = g.b_tri}, 1);
    SDL_PushGPUVertexUniformData(cmd, 0, out, sizeof out);
    SDL_DrawGPUPrimitives(rp, (Uint32)n, 1, 0, 0);
    SDL_EndGPURenderPass(rp);
    return 0;
}

void hd2d_gpu_triangles(const SDL_Vertex *v, int n)
{
    if (g.cmd && triangles(g.cmd, g.p_tri_window, g.t_cap ? g.t_cap : g.swap, (int)g.w, (int)g.h,
                           v, n))
        fail("cannot draw the touch controls");
}

static void download(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *t, SDL_GPUTransferBuffer *b,
                     Uint32 w, Uint32 h)
{
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
    if (!cp)
        return;
    SDL_GPUTextureRegion src = {.texture = t, .w = w, .h = h, .d = 1};
    SDL_GPUTextureTransferInfo dst = {.transfer_buffer = b};
    SDL_DownloadFromGPUTexture(cp, &src, &dst);
    SDL_EndGPUCopyPass(cp);
}

/* Submit cmd, wait for it, and take the n pixels it downloaded as B G R 0. */
static int submit_and_read(SDL_GPUCommandBuffer *cmd, SDL_GPUTransferBuffer *b, int rgba,
                           Uint32 n, uint8_t *out)
{
    SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    if (!fence)
        return -1;
    const uint8_t *p = SDL_WaitForGPUFences(g.dev, true, &fence, 1)
                           ? SDL_MapGPUTransferBuffer(g.dev, b, false) : NULL;
    SDL_ReleaseGPUFence(g.dev, fence);
    if (!p)
        return -1;
    for (Uint32 k = 0; k < n * 4; k += 4) {
        out[k] = p[k + (rgba ? 2 : 0)];
        out[k + 1] = p[k + 1];
        out[k + 2] = p[k + (rgba ? 0 : 2)];
        out[k + 3] = 0;
    }
    SDL_UnmapGPUTransferBuffer(g.dev, b);
    return 0;
}

int hd2d_gpu_end(uint8_t *pixels)
{
    if (!g.cmd)
        return -1;
    SDL_GPUCommandBuffer *cmd = g.cmd;
    g.cmd = NULL;
    int r = 0;
    if (g.t_cap) {
        SDL_GPUBlitInfo bi = {.source = {.texture = g.t_cap, .w = g.w, .h = g.h},
                              .destination = {.texture = g.swap, .w = g.w, .h = g.h},
                              .load_op = SDL_GPU_LOADOP_DONT_CARE,
                              .filter = SDL_GPU_FILTER_NEAREST};
        SDL_BlitGPUTexture(cmd, &bi);
    }
    if (g.cap_buf && pixels) {
        download(cmd, g.t_cap, g.cap_buf, g.w, g.h);
        r = submit_and_read(cmd, g.cap_buf,
                            hd2d_gpu_format() == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, g.w * g.h,
                            pixels);
    } else {
        r = SDL_SubmitGPUCommandBuffer(cmd) && !pixels ? 0 : -1;
    }
    if (r) {
        fail("cannot submit the frame");
        g.v.ok = 0;
        g.text_ok = 0;
    } else {
        g.shown++;
    }
    capture_free();
    return r;
}

int hd2d_gpu_shot(const hd2d_source *s, int ow, int oh, const SDL_Vertex *v, int n, uint8_t *out)
{
    if (!g.dev || ow < 8 || oh < 8)
        return -1;
    int r = -1;
    SDL_GPUTransferBufferCreateInfo ci = {.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,
                                          .size = (Uint32)ow * (Uint32)oh * 4};
    SDL_GPUTexture *t = make_tex(SHOT_FORMAT, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, ow, oh);
    SDL_GPUTransferBuffer *b = SDL_CreateGPUTransferBuffer(g.dev, &ci);
    SDL_GPUCommandBuffer *cmd = t && b ? SDL_AcquireGPUCommandBuffer(g.dev) : NULL;
    if (cmd) {
        hd2d_frame f;
        const float mix = frame_begin(s, ow, oh, 1, &f);
        int bad = record(cmd, g.p_shot, g.p_shot_mix, t, s, &f, mix) ||
                  triangles(cmd, g.p_tri_shot, t, ow, oh, v, n);
        if (bad) {
            SDL_CancelGPUCommandBuffer(cmd);
        } else {
            download(cmd, t, b, (Uint32)ow, (Uint32)oh);
            r = submit_and_read(cmd, b, 0, (Uint32)ow * (Uint32)oh, out);
        }
    }
    if (r) {
        fprintf(stderr, "hd2d_gpu: screenshot: %s\n", SDL_GetError());
        g.v.ok = 0;
        g.text_ok = 0;
    }
    if (g.have_kept) {
        scene3d_targets_free();
        g.v = g.kept;
        g.have_kept = 0;
    }
    SDL_ReleaseGPUTransferBuffer(g.dev, b);
    SDL_ReleaseGPUTexture(g.dev, t);
    return r;
}
