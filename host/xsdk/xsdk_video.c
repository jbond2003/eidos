/*
 * host/xsdk/xsdk_video.c -- the picture on the Xbox 360 (xsdk).
 *
 * SDL's console port (SDL-xenon) has no video driver of the console's own,
 * and SDL's software renderer stretching the DS screens to 1280x720 took
 * about half of every frame on the console.  So the game's few renderer
 * calls are taken over here (host/sdl.c, __XSDK__): each texture the game
 * makes in a format below is also a texture in GPU memory, SDL_UpdateTexture
 * copies the game's pixels into it, SDL_RenderTexture to the window is
 * noted, and SDL_RenderPresent has the GPU draw the noted pictures, scaled
 * and filtered as the game asked, into eDRAM, then resolve the frame into
 * the next front buffer.
 *
 * The game's textures hold bytes R, G, B, A (SDL's ABGR8888 on its
 * little-endian memory) or B, G, R, A (ARGB8888): the GPU reads those
 * bytes as they are (XSDK_FORMAT_R8G8B8A8 and _B8G8R8A8).  Each has two
 * copies in GPU memory, an update writing the one the GPU is not reading:
 * it waits for the fence of the last frame that drew that copy.
 *
 * Every 120 frames the log gets one "frame:" line of averages in ms: the
 * whole frame (present to present), the game's part (the module's code
 * between presents, uploads left out), the texture uploads, the wait for a
 * free front buffer and the GPU commands for the frame.
 */

#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "xsdk/gpu.h"
#include "xsdk/log.h"
#include "xsdk/present.h"
#include "xsdk/shader.h"
#include "xsdk/texture.h"

#include "eidos360_shaders.h"
#include "xsdk_host.h"

enum {
    BUFFERS = 3, SWAP_INTERVAL = 1, BEGIN_TIMEOUT_MS = 5000, WAIT_TIMEOUT_MS = 1000,
    COPIES = 2,
    /* pictures in a frame; the game draws two screens and a panel */
    MAX_QUADS = 16,
    /* a vertex: x, y in pixels, then u, v */
    VERTEX_FLOATS = 4, STRIDE_BYTES = VERTEX_FLOATS * 4, QUAD_VERTICES = 6,
    QUAD_BYTES = QUAD_VERTICES * STRIDE_BYTES,
    /* a frame's vertices; one block a front buffer, and one spare */
    BLOCKS = BUFFERS + 1, BLOCK_BYTES = MAX_QUADS * QUAD_BYTES,
};

static const XsdkVertexElement layout[] = {
    { .usage = XSDK_USAGE_POSITION, .format = XSDK_VERTEX_FLOAT2, .offset_bytes = 0 },
    { .usage = XSDK_USAGE_TEXCOORD, .format = XSDK_VERTEX_FLOAT2, .offset_bytes = 8 },
};

struct HostXsdkTexture {
    uint32_t w, h;
    int linear;                      /* SDL's scale mode: 0 nearest */
    int cur;                         /* the copy the last update wrote */
    int ready;                       /* an update wrote it */
    XsdkTexture copy[COPIES];
    uint32_t fence[COPIES];          /* the last frame that drew each copy */
    uint8_t *shadow;                 /* the pixels, made at a first partial update */
};

typedef struct {
    HostXsdkTexture *tex;
    int copy;
} Quad;

static struct {
    int open;
    uint32_t w, h;
    XsdkShader vertex, pixel;
    XsdkSamplerState sampler[2];     /* nearest, linear */
    XsdkBlendState blend;
    XsdkDepthStencilState depth;
    XsdkRasterState raster;
    volatile uint32_t *ring;
    uint32_t ring_address;
    uint32_t fence[BLOCKS];
    int block;
    Quad quad[MAX_QUADS];
    int quads;
    uint32_t clear_argb;
} g;

enum { STAT_FRAMES = 120 };

/* The lines for the first ten minutes (300 of them), then none: past the megabyte xsdk keeps for the log, a write that
 * grows the file stopped the game's thread for 360 ms (xsdk docs/HARDWARE.md, "The log's file grows a unit at a time").  env.txt's
 * EIDOS_360_STATS=1 keeps them coming. */
static int stats_wanted(void)
{
    static int said, always = -1;

    if (always < 0) {
        const char *v = getenv("EIDOS_360_STATS");

        always = v != NULL && v[0] != '\0' && v[0] != '0';
    }
    return always || said++ < 300;
}
static struct {
    uint64_t last_end;
    uint64_t upload_now;                /* uploads since the last present */
    uint64_t frame, game, upload, wait, draw, finish;
    uint64_t worst;
    unsigned n, over_budget, long_frames;
} g_st;

static double ms(uint64_t ticks, unsigned n)
{
    return n != 0 ? (double)ticks * 1000.0 / (double)SDL_GetPerformanceFrequency() / (double)n : 0.0;
}

static void stats(uint64_t begin, uint64_t acquired, uint64_t resolved, uint64_t end)
{
    if (g_st.last_end != 0) {
        const uint64_t before = begin - g_st.last_end;
        const uint64_t elapsed = end - g_st.last_end;
        const uint64_t hz = SDL_GetPerformanceFrequency();

        g_st.frame += elapsed;
        if (elapsed > g_st.worst) g_st.worst = elapsed;
        if (elapsed > hz / 60) g_st.over_budget++;
        if (elapsed > hz / 40) g_st.long_frames++;
        g_st.game += before > g_st.upload_now ? before - g_st.upload_now : 0;
        g_st.upload += g_st.upload_now;
        g_st.wait += acquired - begin;
        g_st.draw += resolved - acquired;
        g_st.finish += end - resolved;
        if (++g_st.n == STAT_FRAMES && !stats_wanted()) {
            memset(&g_st.frame, 0, sizeof g_st - offsetof(__typeof__(g_st), frame));
        } else if (g_st.n == STAT_FRAMES) {
            xsdk_log_write("frame: %u frames: %.1f ms a frame (%.1f fps): before present %.1f, software uploads %.1f, "
                           "wait for buffer %.1f, final blit %.1f, present end %.1f, worst %.2f ms, over 1/60s %u, over 25ms %u",
                           g_st.n, ms(g_st.frame, g_st.n),
                           g_st.frame != 0 ? (double)SDL_GetPerformanceFrequency() * g_st.n / (double)g_st.frame : 0.0,
                           ms(g_st.game, g_st.n), ms(g_st.upload, g_st.n), ms(g_st.wait, g_st.n),
                           ms(g_st.draw, g_st.n), ms(g_st.finish, g_st.n), ms(g_st.worst, 1),
                           g_st.over_budget, g_st.long_frames);
            host_xsdk_gpu_report(g_st.n);
            memset(&g_st.frame, 0, sizeof g_st - offsetof(__typeof__(g_st), frame));
        }
    }
    g_st.last_end = end;
    g_st.upload_now = 0;
}

static int make_gpu_state(void)
{
    NTSTATUS st = xsdk_shader_load(&g.vertex, screen_vert.container, screen_vert.container_bytes);
    XsdkSampler s = { .mip_filter = XSDK_FILTER_POINT, .address_u = XSDK_ADDRESS_CLAMP,
                      .address_v = XSDK_ADDRESS_CLAMP, .address_w = XSDK_ADDRESS_CLAMP };
    const XsdkBlend blend = { .color_source = XSDK_BLEND_SRC_ALPHA,
                              .color_dest = XSDK_BLEND_ONE_MINUS_SRC_ALPHA,
                              .color_op = XSDK_BLEND_OP_ADD,
                              .alpha_source = XSDK_BLEND_ONE,
                              .alpha_dest = XSDK_BLEND_ONE_MINUS_SRC_ALPHA,
                              .alpha_op = XSDK_BLEND_OP_ADD,
                              .write_mask = XSDK_WRITE_ALL };

    if (NT_SUCCESS(st)) {
        st = xsdk_shader_load(&g.pixel, screen_frag.container, screen_frag.container_bytes);
    }
    if (NT_SUCCESS(st)) {
        st = xsdk_shader_set_vertex_layout(&g.vertex, layout, sizeof layout / sizeof layout[0],
                                           (const uint32_t[]){ STRIDE_BYTES });
    }
    if (!NT_SUCCESS(st)) {
        xsdk_log_write("eidos360: loading the screen shaders failed: 0x%08X", (unsigned)st);
        return -1;
    }
    s.mag_filter = s.min_filter = XSDK_FILTER_POINT;
    xsdk_texture_sampler_state(&g.sampler[0], &s);
    s.mag_filter = s.min_filter = XSDK_FILTER_LINEAR;
    xsdk_texture_sampler_state(&g.sampler[1], &s);
    xsdk_gpu_blend_state(&g.blend, &blend);
    xsdk_gpu_depth_stencil_state(&g.depth, &(const XsdkDepthStencil){ .depth_test = false });
    xsdk_gpu_raster_state(&g.raster, &(const XsdkRaster){ .cull = XSDK_CULL_NONE });
    g.ring = xsdk_gpu_alloc(BLOCKS * BLOCK_BYTES);
    if (g.ring == NULL) {
        xsdk_log_write("eidos360: xsdk_gpu_alloc(%u) for the vertices failed", (unsigned)(BLOCKS * BLOCK_BYTES));
        return -1;
    }
    g.ring_address = xsdk_gpu_address(g.ring);
    return 0;
}

int host_xsdk_video_open(uint32_t *w, uint32_t *h)
{
    NTSTATUS st = xsdk_gpu_open();

    if (!NT_SUCCESS(st)) {
        xsdk_log_write("eidos360: xsdk_gpu_open failed: 0x%08X", (unsigned)st);
        return -1;
    }
    if (make_gpu_state() != 0) {
        return -1;
    }
    st = xsdk_present_open(XSDK_DISPLAY_720P, BUFFERS, SWAP_INTERVAL, &g.w, &g.h);
    if (!NT_SUCCESS(st)) {
        xsdk_log_write("eidos360: xsdk_present_open failed: 0x%08X", (unsigned)st);
        return -1;
    }
    xsdk_log_write("eidos360: the frame is %ux%u, drawn by the GPU", (unsigned)g.w, (unsigned)g.h);
    g.clear_argb = 0xFF000000u;
    g.open = 1;
    if (w != NULL) {
        *w = g.w;
    }
    if (h != NULL) {
        *h = g.h;
    }
    return 0;
}

static unsigned g_presents;

int host_xsdk_frame_size(uint32_t *w, uint32_t *h)
{
    if (!g.open) {
        return 0;
    }
    *w = g.w;
    *h = g.h;
    return 1;
}

/* CPU wall times. Earlier GPU passes and uploads are part of "before
 * present"; the gpu report breaks those down and overlaps this line. */
void host_xsdk_frame_presented(uint64_t begin, uint64_t acquired, uint64_t resolved)
{
    g_presents++;
    stats(begin, acquired, resolved, SDL_GetPerformanceCounter());
}

void host_xsdk_video_close(void)
{
    if (g.open) {
        xsdk_gpu_wait(xsdk_gpu_fence(), WAIT_TIMEOUT_MS);
        xsdk_present_close();
        xsdk_gpu_close();
        g.open = 0;
    }
}

/* ------------------------------------------------------------------ */
/* Textures                                                            */
/* ------------------------------------------------------------------ */

HostXsdkTexture *host_xsdk_texture_create(uint32_t module_format, int w, int h)
{
    static const uint32_t no_alpha[4] = { XSDK_CHANNEL_RED, XSDK_CHANNEL_GREEN, XSDK_CHANNEL_BLUE, XSDK_CHANNEL_ONE };
    HostXsdkTexture *t;
    uint32_t format;
    int opaque = 0, i;

    if (!g.open || w <= 0 || h <= 0 || w > XSDK_TEXTURE_MAX_SIZE || h > XSDK_TEXTURE_MAX_SIZE) {
        return NULL;
    }
    switch (module_format) {
    case SDL_PIXELFORMAT_XBGR8888: opaque = 1; /* fall through */
    case SDL_PIXELFORMAT_ABGR8888: format = XSDK_FORMAT_R8G8B8A8; break;
    case SDL_PIXELFORMAT_XRGB8888: opaque = 1; /* fall through */
    case SDL_PIXELFORMAT_ARGB8888: format = XSDK_FORMAT_B8G8R8A8; break;
    default: {
        static int said;

        if (!said) {
            said = 1;
            xsdk_log_write("eidos360: a texture of SDL format 0x%08X is left to SDL and not shown",
                           (unsigned)module_format);
        }
        return NULL;
    }
    }
    t = (HostXsdkTexture *)calloc(1, sizeof *t);
    if (t == NULL) {
        return NULL;
    }
    xsdk_log_write("eidos360: texture %dx%d, SDL format 0x%08X", w, h, (unsigned)module_format);
    t->w = (uint32_t)w;
    t->h = (uint32_t)h;
    t->linear = 1;                    /* SDL's default scale mode */
    for (i = 0; i < COPIES; i++) {
        NTSTATUS st = xsdk_texture_create(&t->copy[i], format, t->w, t->h, 1, true);

        if (!NT_SUCCESS(st)) {
            xsdk_log_write("eidos360: xsdk_texture_create %dx%d failed: 0x%08X", w, h, (unsigned)st);
            while (i-- > 0) {
                xsdk_texture_free(&t->copy[i]);
            }
            free(t);
            return NULL;
        }
        if (opaque) {
            xsdk_texture_swizzle(&t->copy[i], no_alpha);
        }
    }
    return t;
}

static void wait_copy(HostXsdkTexture *t, int i)
{
    if (t->fence[i] != 0) {
        NTSTATUS st = xsdk_gpu_wait(t->fence[i], WAIT_TIMEOUT_MS);

        if (!NT_SUCCESS(st)) {
            xsdk_log_write("eidos360: xsdk_gpu_wait for a texture failed: 0x%08X", (unsigned)st);
        }
        t->fence[i] = 0;
    }
}

void host_xsdk_texture_destroy(HostXsdkTexture *t)
{
    int i;

    if (t == NULL) {
        return;
    }
    for (i = 0; i < g.quads; i++) {
        if (g.quad[i].tex == t) {
            g.quad[i].tex = NULL;
        }
    }
    for (i = 0; i < COPIES; i++) {
        wait_copy(t, i);
        xsdk_texture_free(&t->copy[i]);
    }
    free(t->shadow);
    free(t);
}

void host_xsdk_texture_scale(HostXsdkTexture *t, int mode)
{
    if (t != NULL) {
        t->linear = mode != 0;      /* SDL_SCALEMODE_NEAREST is 0 */
    }
}

/* EIDOS_360_SHOT=N in env.txt: the pixels of each texture updated at
 * every Nth present (the first 24 pictures), as the game handed them over, saved beside default.xex as
 * shot_<n>_<w>x<h>.bmp (a check of the game's own picture against what the
 * TV shows). */
static unsigned g_presents;
static int g_shot_at = -1;

static void put32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void shot(const HostXsdkTexture *t, const void *pixels, int pitch)
{
    static int count;
    char path[96];
    uint8_t head[54];
    uint8_t *row;
    SDL_IOStream *f;
    uint32_t x, y;

    if (g_shot_at < 0) {
        const char *e = getenv("EIDOS_360_SHOT");

        g_shot_at = e != NULL ? atoi(e) : 0;
    }
    if (g_shot_at <= 0 || g_presents == 0 || g_presents % (unsigned)g_shot_at != 0 || count >= 24) {
        return;
    }
    snprintf(path, sizeof path, "game:/shot_%u_%ux%u_%d.bmp", g_presents, (unsigned)t->w, (unsigned)t->h, count++);
    f = SDL_IOFromFile(path, "wb");
    row = (uint8_t *)malloc((size_t)t->w * 4u);
    if (f == NULL || row == NULL) {
        xsdk_log_write("eidos360: cannot write %s", path);
        if (f != NULL) {
            SDL_CloseIO(f);
        }
        free(row);
        return;
    }
    memset(head, 0, sizeof head);
    head[0] = 'B';
    head[1] = 'M';
    put32le(head + 2, 54u + t->w * t->h * 4u);
    put32le(head + 10, 54);
    put32le(head + 14, 40);
    put32le(head + 18, t->w);
    put32le(head + 22, (uint32_t)-(int32_t)t->h);   /* top-down */
    head[26] = 1;
    head[28] = 32;
    SDL_WriteIO(f, head, sizeof head);
    for (y = 0; y < t->h; y++) {
        const uint8_t *s = (const uint8_t *)pixels + (size_t)y * (size_t)pitch;

        for (x = 0; x < t->w; x++) {          /* R, G, B, A (or B, G, R, A) to B, G, R, A */
            int bgra = t->copy[0].format == XSDK_FORMAT_B8G8R8A8;

            row[x * 4 + 0] = s[x * 4 + (bgra ? 0 : 2)];
            row[x * 4 + 1] = s[x * 4 + 1];
            row[x * 4 + 2] = s[x * 4 + (bgra ? 2 : 0)];
            row[x * 4 + 3] = s[x * 4 + 3];
        }
        SDL_WriteIO(f, row, t->w * 4u);
    }
    SDL_CloseIO(f);
    free(row);
    xsdk_log_write("eidos360: saved %s", path);
}

/* The game's pixels, rows pitch bytes apart, for rect (NULL: the whole
 * texture) into the copy the GPU is not reading. */
void host_xsdk_texture_update(HostXsdkTexture *t, const SDL_Rect *rect, const void *pixels, int pitch)
{
    uint64_t t0 = SDL_GetPerformanceCounter();
    int next;

    if (t == NULL || pixels == NULL) {
        return;
    }
    next = t->cur ^ 1;
    if (rect == NULL || (rect->x == 0 && rect->y == 0 && rect->w == (int)t->w && rect->h == (int)t->h)) {
        if (t->shadow != NULL) {
            uint32_t y;

            for (y = 0; y < t->h; y++) {
                memcpy(t->shadow + (size_t)y * t->w * 4u, (const uint8_t *)pixels + (size_t)y * (size_t)pitch,
                       (size_t)t->w * 4u);
            }
        }
        shot(t, pixels, pitch);
        wait_copy(t, next);
        xsdk_texture_upload(&t->copy[next], 0, pixels, (uint32_t)pitch);
    } else {
        /* a part: kept in a copy of the whole picture, which goes up whole */
        int x0 = rect->x < 0 ? 0 : rect->x, y0 = rect->y < 0 ? 0 : rect->y;
        int x1 = rect->x + rect->w, y1 = rect->y + rect->h, y;

        if (x1 > (int)t->w) {
            x1 = (int)t->w;
        }
        if (y1 > (int)t->h) {
            y1 = (int)t->h;
        }
        if (t->shadow == NULL) {
            t->shadow = (uint8_t *)calloc((size_t)t->w * t->h, 4);
            if (t->shadow == NULL) {
                return;
            }
            if (t->ready) {
                xsdk_texture_download_rows(&t->copy[t->cur], 0, 0, t->h, t->shadow, t->w * 4u);
            }
        }
        for (y = y0; y < y1 && x1 > x0; y++) {
            memcpy(t->shadow + ((size_t)y * t->w + (size_t)x0) * 4u,
                   (const uint8_t *)pixels + (size_t)(y - rect->y) * (size_t)pitch + (size_t)(x0 - rect->x) * 4u,
                   (size_t)(x1 - x0) * 4u);
        }
        wait_copy(t, next);
        xsdk_texture_upload(&t->copy[next], 0, t->shadow, t->w * 4u);
    }
    xsdk_gpu_invalidate(t->copy[next].address, t->copy[next].size_bytes);
    t->cur = next;
    t->ready = 1;
    g_st.upload_now += SDL_GetPerformanceCounter() - t0;
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

void host_xsdk_clear(uint8_t r, uint8_t gr, uint8_t b, uint8_t a)
{
    g.clear_argb = (uint32_t)a << 24 | (uint32_t)r << 16 | (uint32_t)gr << 8 | b;
    g.quads = 0;
}

static void put(volatile uint32_t *v, float x, float y, float u, float w)
{
    union { float f; uint32_t u; } c;

    c.f = x; v[0] = c.u;
    c.f = y; v[1] = c.u;
    c.f = u; v[2] = c.u;
    c.f = w; v[3] = c.u;
}

/* src in the texture's pixels and dst in the renderer's output's (ow x oh),
 * NULL for the whole of each, as SDL_RenderTexture takes them. */
void host_xsdk_draw(HostXsdkTexture *t, const SDL_FRect *src, const SDL_FRect *dst, int ow, int oh)
{
    volatile uint32_t *v;
    float sx = (float)g.w / (float)(ow > 0 ? ow : (int)g.w), sy = (float)g.h / (float)(oh > 0 ? oh : (int)g.h);
    float x0, y0, x1, y1, u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;

    if (!g.open || t == NULL || !t->ready || g.quads >= MAX_QUADS) {
        return;
    }
    if (dst != NULL) {
        x0 = dst->x * sx;
        y0 = dst->y * sy;
        x1 = (dst->x + dst->w) * sx;
        y1 = (dst->y + dst->h) * sy;
    } else {
        x0 = y0 = 0.0f;
        x1 = (float)g.w;
        y1 = (float)g.h;
    }
    if (src != NULL) {
        u0 = src->x / (float)t->w;
        v0 = src->y / (float)t->h;
        u1 = (src->x + src->w) / (float)t->w;
        v1 = (src->y + src->h) / (float)t->h;
    }
    v = g.ring + (g.block * BLOCK_BYTES + g.quads * QUAD_BYTES) / 4;
    put(v + 0, x0, y0, u0, v0);
    put(v + 4, x1, y0, u1, v0);
    put(v + 8, x0, y1, u0, v1);
    put(v + 12, x0, y1, u0, v1);
    put(v + 16, x1, y0, u1, v0);
    put(v + 20, x1, y1, u1, v1);
    g.quad[g.quads].tex = t;
    g.quad[g.quads].copy = t->cur;
    g.quads++;
}

void host_xsdk_present(void)
{
    uint64_t start = SDL_GetPerformanceCounter(), t1, t2;
    const float to_clip[4] = { 2.0f / (float)g.w, -2.0f / (float)g.h, -1.0f, 1.0f };
    uint32_t address, fence, block_address;
    NTSTATUS st;
    int i;

    if (!g.open) {
        return;
    }
    st = xsdk_present_begin(&address, BEGIN_TIMEOUT_MS);
    t1 = SDL_GetPerformanceCounter();
    if (!NT_SUCCESS(st)) {
        static int said;

        if (!said) {
            said = 1;
            xsdk_log_write("eidos360: xsdk_present_begin failed: 0x%08X", (unsigned)st);
        }
        g.quads = 0;
        return;
    }
    block_address = g.ring_address + (uint32_t)g.block * BLOCK_BYTES;
    xsdk_gpu_invalidate(block_address, BLOCK_BYTES);
    /* a resolve leaves no target, shaders or state behind */
    xsdk_gpu_set_target(g.w, g.h);
    /* pixel centres on whole coordinates: half a pixel up and left (xsdk_sdlgpu.c, set_viewport) */
    xsdk_gpu_set_viewport(-0.5f, -0.5f, (float)g.w, (float)g.h, 0.f, 1.f);
    xsdk_gpu_set_shaders(&g.vertex, &g.pixel);
    xsdk_built_shader_set_literals(&screen_vert);
    xsdk_built_shader_set_literals(&screen_frag);
    xsdk_gpu_set_vertex_constants(SCREEN_VERT_PUSH, to_clip, SCREEN_VERT_PUSH_REGISTERS);
    xsdk_gpu_set_blend(&g.blend);
    xsdk_gpu_set_depth_stencil(&g.depth);
    xsdk_gpu_set_raster(&g.raster);
    for (i = 0; i < g.quads; i++) {
        HostXsdkTexture *t = g.quad[i].tex;

        if (t == NULL) {
            continue;
        }
        xsdk_gpu_set_texture(SCREEN_FRAG_SAMPLER_0_0, &t->copy[g.quad[i].copy], &g.sampler[t->linear ? 1 : 0]);
        xsdk_gpu_set_vertices(0, block_address + (uint32_t)i * QUAD_BYTES, QUAD_BYTES);
        xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_LIST, QUAD_VERTICES);
    }
    /* the frame into the front buffer, then eDRAM cleared for the next */
    xsdk_gpu_resolve(address, g.w, g.h, g.clear_argb);
    t2 = SDL_GetPerformanceCounter();
    xsdk_present_end();
    fence = xsdk_gpu_fence();
    for (i = 0; i < g.quads; i++) {
        if (g.quad[i].tex != NULL) {
            g.quad[i].tex->fence[g.quad[i].copy] = fence;
        }
    }
    g.fence[g.block] = fence;
    g.block = (g.block + 1) % BLOCKS;
    if (g.fence[g.block] != 0) {
        st = xsdk_gpu_wait(g.fence[g.block], WAIT_TIMEOUT_MS);
        if (!NT_SUCCESS(st)) {
            xsdk_log_write("eidos360: xsdk_gpu_wait for the vertices failed: 0x%08X", (unsigned)st);
        }
        g.fence[g.block] = 0;
    }
    g.quads = 0;
    g_presents++;
    stats(start, t1, t2, SDL_GetPerformanceCounter());
}
