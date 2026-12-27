/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The SDL_GPU backend (hd2d_gpu.h). Each frame is laid out for the size its
 * swapchain texture has (SDL remakes the swapchain when the window is
 * resized); only the targets sized from the picture are remade here, for the picture's size. */
#include "hd2d_gpu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hd2d_frame.h"
#include "hd2d_gpu_spv.h"   /* tools/embed_spirv.py */
#include "osd_text.h"

#define FRAME_BYTES ((Uint32)SCHED_WIDTH * SCHED_HEIGHT * 4)
#define LAYER_BYTES ((Uint32)SCHED_WIDTH * SCHED_HEIGHT)
#define LIT_FORMAT SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT
#define MAT_FORMAT SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM
#define SHOT_FORMAT SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM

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

typedef struct {
    float size[2], pic[2];
    float threshold, pad[3];
    float tilt[4];
} bright_params;

typedef struct {
    float focus[4], dof[4];
    float size[2], pic[2];
    float tilt[4];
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
    float focus[4], dof[4], tilt[4];
} present_params;

static struct {
    SDL_GPUDevice *dev;
    SDL_Window *win;   /* claimed */
    SDL_GPUGraphicsPipeline *p_emit, *p_gauss, *p_layers, *p_coc, *p_dofblur, *p_bright;
    SDL_GPUGraphicsPipeline *p_bright2;   /* with the plain copy too */
    SDL_GPUGraphicsPipeline *p_window, *p_shot;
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
    SDL_GPUTexture *t_cap;   /* a captured frame's */
    SDL_GPUTransferBuffer *cap_buf;
    int osd_w, osd_h;   /* the message, in units (osd_text.h) */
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

static SDL_GPUShader *make_shader(const uint32_t *code, size_t size, SDL_GPUShaderStage stage,
                                  Uint32 samplers, Uint32 uniforms)
{
    SDL_GPUShaderCreateInfo ci = {.code = (const Uint8 *)code, .code_size = size,
                                  .entrypoint = "main", .format = SDL_GPU_SHADERFORMAT_SPIRV,
                                  .stage = stage, .num_samplers = samplers,
                                  .num_uniform_buffers = uniforms};
    return SDL_CreateGPUShader(g.dev, &ci);
}

static SDL_GPUGraphicsPipeline *make_pipeline(SDL_GPUShader *vs, SDL_GPUShader *fs,
                                              const SDL_GPUTextureFormat *fmt, Uint32 n)
{
    SDL_GPUColorTargetDescription ct[3] = {0};
    for (Uint32 k = 0; k < n; k++)
        ct[k].format = fmt[k];
    SDL_GPUGraphicsPipelineCreateInfo ci = {
        .vertex_shader = vs, .fragment_shader = fs,
        .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .target_info = {.color_target_descriptions = ct, .num_color_targets = n}};
    return SDL_CreateGPUGraphicsPipeline(g.dev, &ci);
}

static SDL_GPUSampler *make_sampler(SDL_GPUFilter f)
{
    SDL_GPUSamplerCreateInfo ci = {
        .min_filter = f, .mag_filter = f, .mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST,
        .address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
        .address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
        .address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE};
    return SDL_CreateGPUSampler(g.dev, &ci);
}

static int make_pipelines(void)
{
    SDL_GPUShader *vs = make_shader(spv_fullscreen_vert, sizeof spv_fullscreen_vert,
                                    SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
    SDL_GPUShader *layers = make_shader(spv_layers_frag, sizeof spv_layers_frag,
                                        SDL_GPU_SHADERSTAGE_FRAGMENT, 5, 1);
    SDL_GPUShader *emit = make_shader(spv_emit_frag, sizeof spv_emit_frag,
                                      SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
    SDL_GPUShader *gauss = make_shader(spv_gauss_frag, sizeof spv_gauss_frag,
                                       SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    SDL_GPUShader *present = make_shader(spv_present_frag, sizeof spv_present_frag,
                                         SDL_GPU_SHADERSTAGE_FRAGMENT, 10, 1);
    SDL_GPUShader *coc = make_shader(spv_coc_frag, sizeof spv_coc_frag,
                                     SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1);
    SDL_GPUShader *dofblur = make_shader(spv_dofblur_frag, sizeof spv_dofblur_frag,
                                         SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
    SDL_GPUShader *bright = make_shader(spv_bright_frag, sizeof spv_bright_frag,
                                        SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1);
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
    }
    /* The pipelines keep what they need. (Releasing NULL would replace the
       error the caller reports.) */
    SDL_GPUShader *made[] = {vs, emit, gauss, layers, coc, dofblur, bright, present};
    for (size_t k = 0; k < sizeof made / sizeof *made; k++)
        if (made[k])
            SDL_ReleaseGPUShader(g.dev, made[k]);
    return g.p_shot ? 0 : -1;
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
                                          .size = 2 * (FRAME_BYTES + LAYER_BYTES)};
    if (!(g.t_color = make_tex(SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, in, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_layer = make_tex(SDL_GPU_TEXTUREFORMAT_R8_UNORM, in, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_behind = make_tex(SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, in, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_blayer = make_tex(SDL_GPU_TEXTUREFORMAT_R8_UNORM, in, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_back = make_tex(LIT_FORMAT, target, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_lit = make_tex(LIT_FORMAT, target, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_mat = make_tex(MAT_FORMAT, target, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_emit[0] = make_tex(LIT_FORMAT, target, EMIT_W, EMIT_H)) ||
        !(g.t_emit[1] = make_tex(LIT_FORMAT, target, EMIT_W, EMIT_H)) ||
        !(g.nearest = make_sampler(SDL_GPU_FILTER_NEAREST)) ||
        !(g.linear = make_sampler(SDL_GPU_FILTER_LINEAR)) ||
        !(g.upload = SDL_CreateGPUTransferBuffer(g.dev, &tb)))
        goto bad;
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

void hd2d_gpu_shutdown(void)
{
    if (g.dev) {
        if (g.cmd)   /* on the way out in the middle of a frame */
            hd2d_gpu_end(NULL);
        SDL_WaitForGPUIdle(g.dev);
        SDL_ReleaseGPUTransferBuffer(g.dev, g.upload);
        SDL_ReleaseGPUSampler(g.dev, g.nearest);
        SDL_ReleaseGPUSampler(g.dev, g.linear);
        SDL_GPUTexture *t[] = {g.t_color, g.t_layer, g.t_behind, g.t_blayer, g.t_lit, g.t_mat, g.t_back, g.t_osd, g.t_emit[0],
                               g.t_emit[1]};
        for (size_t k = 0; k < sizeof t / sizeof *t; k++)
            SDL_ReleaseGPUTexture(g.dev, t[k]);
        targets_free();
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_emit);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_gauss);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_layers);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_coc);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_dofblur);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_bright);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_bright2);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_window);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_shot);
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

static int draw(SDL_GPUCommandBuffer *cmd, SDL_GPUGraphicsPipeline *pipe,
                const SDL_GPUColorTargetInfo *targets, Uint32 n_targets,
                const SDL_GPUTextureSamplerBinding *tex, Uint32 n_tex, const void *params,
                Uint32 size)
{
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cmd, targets, n_targets, NULL);
    if (!rp)
        return -1;
    SDL_BindGPUGraphicsPipeline(rp, pipe);
    SDL_BindGPUFragmentSamplers(rp, 0, tex, n_tex);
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
static void tilt_params(const hd2d_frame *f, float tilt[4])
{
    tilt[0] = 0.5f, tilt[1] = f->focus_y, tilt[2] = f->tilt, tilt[3] = 0;
}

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
    SDL_GPUTextureSamplerBinding in[3] = {{src, g.linear}, {g.t_mat, g.nearest},
                                          {g.t_back, g.linear}};
    SDL_GPUColorTargetInfo ct[2] = {{.texture = dst, .load_op = SDL_GPU_LOADOP_DONT_CARE,
                                     .store_op = SDL_GPU_STOREOP_STORE},
                                    {.texture = plain, .load_op = SDL_GPU_LOADOP_DONT_CARE,
                                     .store_op = SDL_GPU_STOREOP_STORE}};
    return draw(cmd, plain ? g.p_bright2 : g.p_bright, ct, plain ? 2 : 1, in, 3, &bp, sizeof bp);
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
    SDL_GPUTextureSamplerBinding in[3] = {{g.t_lit, g.linear}, {g.t_back, g.linear},
                                          {g.t_mat, g.nearest}};
    if (draw(cmd, g.p_coc, to[0], 2, in, 3, &cp, sizeof cp))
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
    if (bright(cmd, f, g.t_lit, g.t_quarter[0], f->effects && sides ? g.t_quarter[1] : NULL, qw,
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

static void frame_begin(const hd2d_source *s, int w, int h, int offscreen, hd2d_frame *f)
{
    hd2d_frame_begin(s->bgrx, s->layers, s->st, w, h, offscreen, f);
    if (!has_behind(s))
        f->tilt = 0.0f;   /* nothing to reveal */
}

/* Record the whole frame, into out. The caller submits cmd whatever this returns. */
static int record(SDL_GPUCommandBuffer *cmd, SDL_GPUGraphicsPipeline *pipe, SDL_GPUTexture *out,
                  const hd2d_source *s, const hd2d_frame *f)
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
    SDL_EndGPUCopyPass(cp);

    if (light_map(cmd, f->ui_z))
        return -1;

    /* 1: classify and light, at the console's size (hd2d.c's light_pass). */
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
    if (draw(cmd, g.p_layers, gbuf, 3, in, 5, &lp, sizeof lp))
        return -1;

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
    SDL_GPUColorTargetInfo ct = {.texture = out, .load_op = SDL_GPU_LOADOP_DONT_CARE,
                                 .store_op = SDL_GPU_STOREOP_STORE};
    SDL_GPUTextureSamplerBinding pic[10] = {{g.t_lit, g.linear}, {g.t_mat, g.nearest},
                                           {g.t_color, g.nearest},
                                           {g.t_osd ? g.t_osd : g.t_mat, g.nearest},
                                           {g.t_quarter[0], g.linear},
                                           {f->bloom_quarter_only ? g.t_quarter[0]
                                                                  : g.t_eighth[0], g.linear},
                                           {g.t_back, g.linear}, {g.t_half[0], g.linear},
                                           {g.t_fgh[0], g.linear}, {g.t_soft[0], g.linear}};
    return draw(cmd, pipe, &ct, 1, pic, 10, &pp, sizeof pp);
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
   of its format and size, which hd2d_gpu_end reads and copies to the window. */
static int capture_make(void)
{
    SDL_GPUTransferBufferCreateInfo ci = {.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,
                                          .size = g.w * g.h * 4};
    g.t_cap = make_tex(hd2d_gpu_format(),
                       SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, (int)g.w,
                       (int)g.h);
    g.cap_buf = g.t_cap ? SDL_CreateGPUTransferBuffer(g.dev, &ci) : NULL;
    if (g.cap_buf)
        return 0;
    capture_free();
    return -1;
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
        return SDL_SubmitGPUCommandBuffer(cmd) ? 0 : fail("cannot submit the frame");
    }
    hd2d_frame f;
    frame_begin(s, (int)g.w, (int)g.h, 0, &f);
    if ((capture && capture_make()) ||
        record(cmd, g.p_window, g.t_cap ? g.t_cap : g.swap, s, &f)) {
        fail("cannot draw the frame");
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
    if (g.t_cap && pixels) {
        download(cmd, g.t_cap, g.cap_buf, g.w, g.h);
        r = submit_and_read(cmd, g.cap_buf,
                            hd2d_gpu_format() == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, g.w * g.h,
                            pixels);
    } else {
        r = SDL_SubmitGPUCommandBuffer(cmd) && !pixels ? 0 : -1;
    }
    if (r)
        fail("cannot submit the frame");
    else
        g.shown++;
    capture_free();
    return r;
}

int hd2d_gpu_shot(const hd2d_source *s, int ow, int oh, uint8_t *out)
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
        frame_begin(s, ow, oh, 1, &f);
        int bad = record(cmd, g.p_shot, t, s, &f);
        if (bad) {
            SDL_CancelGPUCommandBuffer(cmd);
        } else {
            download(cmd, t, b, (Uint32)ow, (Uint32)oh);
            r = submit_and_read(cmd, b, 0, (Uint32)ow * (Uint32)oh, out);
        }
    }
    if (r)
        fprintf(stderr, "hd2d_gpu: screenshot: %s\n", SDL_GetError());
    SDL_ReleaseGPUTransferBuffer(g.dev, b);
    SDL_ReleaseGPUTexture(g.dev, t);
    return r;
}
