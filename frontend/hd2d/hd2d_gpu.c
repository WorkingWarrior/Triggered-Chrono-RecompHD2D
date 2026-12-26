/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The SDL_GPU backend (hd2d_gpu.h). Every target but the swapchain and the
 * screenshots' is the console's size, so a resized window needs nothing
 * remade here: SDL remakes the swapchain, and each frame is laid out for the
 * size its swapchain texture has. */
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

/* The shaders' uniform blocks (std140). */
typedef struct {
    float amount[4], light_dir[4], key[4], ambient[4], haze[4];
    Sint32 misc[4];
} layers_params;

typedef struct {
    float rect[4], osd_rect[4];
    float exposure, saturation, contrast, vignette;
    float grain, split, time, osd_alpha;
    Sint32 effects, debug, pad[2];
} present_params;

static struct {
    SDL_GPUDevice *dev;
    SDL_Window *win;   /* claimed */
    SDL_GPUGraphicsPipeline *p_layers, *p_window, *p_shot;
    SDL_GPUTexture *t_color, *t_layer, *t_lit, *t_mat, *t_osd;
    SDL_GPUSampler *nearest, *linear;
    SDL_GPUTransferBuffer *upload;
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
    SDL_GPUColorTargetDescription ct[2] = {{.format = fmt[0]}, {.format = fmt[n - 1]}};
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
                                        SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
    SDL_GPUShader *present = make_shader(spv_present_frag, sizeof spv_present_frag,
                                         SDL_GPU_SHADERSTAGE_FRAGMENT, 4, 1);
    const SDL_GPUTextureFormat gbuf[2] = {LIT_FORMAT, MAT_FORMAT}, shot = SHOT_FORMAT;
    const SDL_GPUTextureFormat swap = SDL_GetGPUSwapchainTextureFormat(g.dev, g.win);
    if (vs && layers && present) {
        g.p_layers = make_pipeline(vs, layers, gbuf, 2);
        g.p_window = g.p_layers ? make_pipeline(vs, present, &swap, 1) : NULL;
        g.p_shot = g.p_window ? make_pipeline(vs, present, &shot, 1) : NULL;
    }
    /* The pipelines keep what they need. (Releasing NULL would replace the
       error the caller reports.) */
    SDL_GPUShader *made[3] = {vs, layers, present};
    for (int k = 0; k < 3; k++)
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
                                          .size = FRAME_BYTES + LAYER_BYTES};
    if (!(g.t_color = make_tex(SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, in, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_layer = make_tex(SDL_GPU_TEXTUREFORMAT_R8_UINT, in, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_lit = make_tex(LIT_FORMAT, target, SCHED_WIDTH, SCHED_HEIGHT)) ||
        !(g.t_mat = make_tex(MAT_FORMAT, target, SCHED_WIDTH, SCHED_HEIGHT)) ||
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

void hd2d_gpu_shutdown(void)
{
    if (g.dev) {
        SDL_WaitForGPUIdle(g.dev);
        SDL_ReleaseGPUTransferBuffer(g.dev, g.upload);
        SDL_ReleaseGPUSampler(g.dev, g.nearest);
        SDL_ReleaseGPUSampler(g.dev, g.linear);
        SDL_GPUTexture *t[] = {g.t_color, g.t_layer, g.t_lit, g.t_mat, g.t_osd};
        for (size_t k = 0; k < sizeof t / sizeof *t; k++)
            SDL_ReleaseGPUTexture(g.dev, t[k]);
        SDL_ReleaseGPUGraphicsPipeline(g.dev, g.p_layers);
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

/* Record the whole frame, into out. The caller submits cmd whatever this returns. */
static int record(SDL_GPUCommandBuffer *cmd, SDL_GPUGraphicsPipeline *pipe, SDL_GPUTexture *out,
                  const uint8_t *bgrx, const uint8_t *layers, const hd2d_frame *f)
{
    uint8_t *p = SDL_MapGPUTransferBuffer(g.dev, g.upload, true);
    if (!p)
        return -1;
    memcpy(p, bgrx, FRAME_BYTES);
    memcpy(p + FRAME_BYTES, layers, LAYER_BYTES);
    SDL_UnmapGPUTransferBuffer(g.dev, g.upload);
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
    if (!cp)
        return -1;
    copy_to(cp, g.upload, 0, g.t_color, SCHED_WIDTH, SCHED_HEIGHT);
    copy_to(cp, g.upload, FRAME_BYTES, g.t_layer, SCHED_WIDTH, SCHED_HEIGHT);
    if (f->osd_text)
        osd_upload(cp, f->osd_text);
    SDL_EndGPUCopyPass(cp);

    /* 1: classify and light, at the console's size (hd2d.c's light_pass). */
    layers_params lp = {.amount = {f->relief, f->shadow, f->ao, f->rim},
                        .light_dir = {-0.5f, -0.65f, 0.58f, 0},
                        .key = {0.55f, 0.51f, 0.44f, 0},
                        .ambient = {0.47f, 0.5f, 0.58f, 0},
                        .haze = {0.75f, 0.82f, 0.95f, f->haze},
                        .misc = {f->ui_z, 3, 4, 0}};
    SDL_GPUColorTargetInfo gbuf[2] = {
        {.texture = g.t_lit, .load_op = SDL_GPU_LOADOP_DONT_CARE, .store_op = SDL_GPU_STOREOP_STORE,
         .cycle = true},
        {.texture = g.t_mat, .load_op = SDL_GPU_LOADOP_DONT_CARE, .store_op = SDL_GPU_STOREOP_STORE,
         .cycle = true}};
    SDL_GPUTextureSamplerBinding in[2] = {{g.t_color, g.nearest}, {g.t_layer, g.nearest}};
    if (draw(cmd, g.p_layers, gbuf, 2, in, 2, &lp, sizeof lp))
        return -1;

    /* 2: upscale, grade, message, at the output size. */
    float unit = (float)(f->ph / 180 > 2 ? f->ph / 180 : 2);
    present_params pp = {
        .rect = {(float)f->px, (float)f->py, (float)f->pw, (float)f->ph},
        .osd_rect = {f->px + unit * 4, f->py + unit * 4, g.osd_w * unit, g.osd_h * unit},
        .exposure = f->exposure, .saturation = f->saturation, .contrast = f->contrast,
        .vignette = f->vignette, .grain = f->grain, .split = f->split, .time = f->time,
        .osd_alpha = g.t_osd ? f->osd_alpha : 0.0f, .effects = f->effects, .debug = f->debug};
    SDL_GPUColorTargetInfo ct = {.texture = out, .load_op = SDL_GPU_LOADOP_DONT_CARE,
                                 .store_op = SDL_GPU_STOREOP_STORE};
    SDL_GPUTextureSamplerBinding pic[4] = {{g.t_lit, g.linear}, {g.t_mat, g.nearest},
                                           {g.t_color, g.nearest},
                                           {g.t_osd ? g.t_osd : g.t_mat, g.nearest}};
    return draw(cmd, pipe, &ct, 1, pic, 4, &pp, sizeof pp);
}

int hd2d_gpu_present(const uint8_t *bgrx, const uint8_t *layers, const sched_ppu_state *st)
{
    if (!g.dev)
        return -1;
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g.dev);
    if (!cmd)
        return fail("no command buffer");
    SDL_GPUTexture *out = NULL;
    Uint32 w = 0, h = 0;
    /* Paced by the timer, a busy GPU costs a picture, not the game's time. */
    bool ok = g.vsync ? SDL_WaitAndAcquireGPUSwapchainTexture(cmd, g.win, &out, &w, &h)
                      : SDL_AcquireGPUSwapchainTexture(cmd, g.win, &out, &w, &h);
    if (!ok) {
        SDL_CancelGPUCommandBuffer(cmd);
        return fail("no swapchain texture");
    }
    int bad = 0, drawn = 0;
    if (out && w >= 8 && h >= 8) {
        hd2d_frame f;
        hd2d_frame_begin(bgrx, layers, st, (int)w, (int)h, 0, &f);
        bad = record(cmd, g.p_window, out, bgrx, layers, &f);
        drawn = !bad;
    }
    if (bad)
        fail("cannot draw the frame");
    if (!SDL_SubmitGPUCommandBuffer(cmd))
        return fail("cannot submit the frame");
    if (bad)
        return -1;
    drawn ? g.shown++ : g.skipped++;
    return drawn;
}

int hd2d_gpu_shot(const uint8_t *bgrx, const uint8_t *layers, const sched_ppu_state *st,
                  int ow, int oh, uint8_t *out)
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
        hd2d_frame_begin(bgrx, layers, st, ow, oh, 1, &f);
        int bad = record(cmd, g.p_shot, t, bgrx, layers, &f);
        SDL_GPUCopyPass *cp = bad ? NULL : SDL_BeginGPUCopyPass(cmd);
        if (cp) {
            SDL_GPUTextureRegion src = {.texture = t, .w = (Uint32)ow, .h = (Uint32)oh, .d = 1};
            SDL_GPUTextureTransferInfo dst = {.transfer_buffer = b};
            SDL_DownloadFromGPUTexture(cp, &src, &dst);
            SDL_EndGPUCopyPass(cp);
        }
        SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
        const uint8_t *p = NULL;
        if (cp && fence && SDL_WaitForGPUFences(g.dev, true, &fence, 1))
            p = SDL_MapGPUTransferBuffer(g.dev, b, false);
        if (p) {
            memcpy(out, p, ci.size);
            for (Uint32 k = 3; k < ci.size; k += 4)
                out[k] = 0;
            SDL_UnmapGPUTransferBuffer(g.dev, b);
            r = 0;
        }
        SDL_ReleaseGPUFence(g.dev, fence);
    }
    if (r)
        fprintf(stderr, "hd2d_gpu: screenshot: %s\n", SDL_GetError());
    SDL_ReleaseGPUTransferBuffer(g.dev, b);
    SDL_ReleaseGPUTexture(g.dev, t);
    return r;
}
