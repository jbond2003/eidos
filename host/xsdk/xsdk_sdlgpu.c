/*
 * host/xsdk/xsdk_sdlgpu.c -- the module's SDL3 GPU imports on the Xbox 360's
 * own GPU (Xenos, through xsdk), in place of host/sdl_gpu.c, which hands
 * them to SDL: SDL-xenon has no GPU driver.  So eidos's SDL3 GPU backend
 * (engine/platform/plat_sdlgpu*.c) draws the two screens, their 3D layer
 * and the DS 3D itself on the GPU, as it does on a PC.
 *
 * How SDL's GPU model lands on Xenos:
 *
 *   shaders     the module hands over its SPIR-V (the only format said to
 *               be supported); each is matched against the SPIR-V in
 *               shaders_gen.h and stands for a GLSL port in
 *               host/xsdk/shaders/, compiled for Xenos at build time (no
 *               integer arithmetic there).  A shader with no port is
 *               refused, and the module leaves that feature to the CPU.
 *   uniforms    the module's cbuffers (little-endian words, ints among
 *               them) become float constants in each port's push block
 *               (pack_uniforms).
 *   textures    tiled Xenos textures, two copies each for the ones the CPU
 *               writes, so an upload never writes one the GPU may read.
 *   passes      a render pass draws into eDRAM (its targets one after
 *               another, then depth/stencil); a clear is a draw over the
 *               whole target, a load draws the texture back unless eDRAM
 *               still holds it; the end resolves each stored target into
 *               its texture.
 *   buffers     vertex and index buffers in GPU memory, three copies each,
 *               every word swapped to the console's byte order on upload.
 *   commands    run as they come (a command buffer only marks a fence at
 *               its submit); the swapchain is the TV's frame, and a blit
 *               to it presents.
 *   downloads   copied out of the texture once the GPU passed the fence of
 *               the submit that drew it, when the module maps the buffer.
 *
 * Every struct the module passes is read field by field with host_ld32 and
 * friends (its memory is little-endian here).
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "xsdk/gpu.h"
#include "xsdk/log.h"
#include "xsdk/present.h"
#include "xsdk/shader.h"
#include "xsdk/texture.h"

#include "host.h"
#include "eidos360_shaders.h"
#include "xsdk_host.h"
#include "../../engine/ui/menu_batch.h"
#include "../../engine/platform/shaders/shaders_gen.h"

/* xsdk's pixel centres sit on whole coordinates (D3D9's; xsdk docs/scope/57-text-and-ui.md, "Pixel centres"), SDL
 * GPU's on halves: every viewport goes half a pixel up and left, so a quad's edges fall between pixels and a 1:1
 * copy samples each texel at its centre (at its corner, a point sample took either neighbour: text broke up). */
static void set_viewport(float x, float y, float w, float h, float min_depth, float max_depth)
{
    xsdk_gpu_set_viewport(x - 0.5f, y - 0.5f, w, h, min_depth, max_depth);
}

#define H(h) host_handle_ptr(h)
#define OBJ(p) host_handle_of((void *)(p))

/* ------------------------------------------------------------------ */
/* The module's layouts (wasm32: 4-byte pointers and handles)          */
/* ------------------------------------------------------------------ */

typedef struct WShaderCI {
    u32 code_size, code, entrypoint, format, stage;
    u32 num_samplers, num_storage_textures, num_storage_buffers, num_uniform_buffers, props;
} WShaderCI;
typedef struct WVertexInputState {
    u32 vertex_buffer_descriptions, num_vertex_buffers, vertex_attributes, num_vertex_attributes;
} WVertexInputState;
typedef struct WTargetInfo {
    u32 color_target_descriptions, num_color_targets, depth_stencil_format;
    u8 has_depth_stencil_target, p1, p2, p3;
} WTargetInfo;
typedef struct WPipelineCI {
    u32 vertex_shader, fragment_shader;
    WVertexInputState vertex_input_state;
    u32 primitive_type;
    SDL_GPURasterizerState rasterizer_state;
    SDL_GPUMultisampleState multisample_state;
    SDL_GPUDepthStencilState depth_stencil_state;
    WTargetInfo target_info;
    u32 props;
} WPipelineCI;
typedef struct WColorTargetInfo {
    u32 texture, mip_level, layer_or_depth_plane;
    SDL_FColor clear_color;
    u32 load_op, store_op, resolve_texture, resolve_mip_level, resolve_layer;
    u8 cycle, cycle_resolve_texture, p1, p2;
} WColorTargetInfo;
typedef struct WDepthStencilTargetInfo {
    u32 texture;
    float clear_depth;
    u32 load_op, store_op, stencil_load_op, stencil_store_op;
    u8 cycle, clear_stencil, mip_level, layer;
} WDepthStencilTargetInfo;
typedef struct WBlitRegion { u32 texture, mip_level, layer_or_depth_plane, x, y, w, h; } WBlitRegion;
typedef struct WBlitInfo {
    WBlitRegion source, destination;
    u32 load_op;
    SDL_FColor clear_color;
    u32 flip_mode, filter;
    u8 cycle, p1, p2, p3;
} WBlitInfo;
typedef struct WTextureTransferInfo { u32 transfer_buffer, offset, pixels_per_row, rows_per_layer; } WTextureTransferInfo;
typedef struct WTransferBufferLocation { u32 transfer_buffer, offset; } WTransferBufferLocation;
typedef struct WTextureRegion { u32 texture, mip_level, layer, x, y, z, w, h, d; } WTextureRegion;
typedef struct WBufferRegion { u32 buffer, offset, size; } WBufferRegion;

#define SIZE_IS(T, n) typedef char T##_size[(sizeof(T) == (n)) ? 1 : -1]
SIZE_IS(WShaderCI, 40);
SIZE_IS(WPipelineCI, 132);
SIZE_IS(WColorTargetInfo, 52);
SIZE_IS(WDepthStencilTargetInfo, 28);
SIZE_IS(WBlitInfo, 88);
SIZE_IS(SDL_GPUTextureCreateInfo, 36);
SIZE_IS(SDL_GPUSamplerCreateInfo, 52);
SIZE_IS(SDL_GPUBufferCreateInfo, 12);
SIZE_IS(SDL_GPUTransferBufferCreateInfo, 12);
SIZE_IS(SDL_GPUVertexBufferDescription, 16);
SIZE_IS(SDL_GPUVertexAttribute, 16);
SIZE_IS(SDL_GPUColorTargetDescription, 36);
SIZE_IS(SDL_GPURasterizerState, 28);
SIZE_IS(SDL_GPUDepthStencilState, 44);

/* a field of the module's struct at address a */
#define F32(a, T, f) host_ld32((a) + (u32)offsetof(T, f))
#define FF(a, T, f) host_ldf((a) + (u32)offsetof(T, f))
#define F8(a, T, f) (*(const u8 *)host_ptr((a) + (u32)offsetof(T, f), 1))

static int said_once(const char *what)
{
    static const char *said[64];
    int i;

    for (i = 0; i < 64 && said[i] != NULL; i++) {
        if (said[i] == what) {
            return 1;
        }
    }
    if (i < 64) {
        said[i] = what;
    }
    return 0;
}
#define SAY_ONCE(...)                                  \
    do {                                               \
        static const char k_once[] = "x";              \
        if (!said_once(k_once)) {                      \
            xsdk_log_write(__VA_ARGS__);               \
        }                                              \
    } while (0)

/* ------------------------------------------------------------------ */
/* Objects                                                             */
/* ------------------------------------------------------------------ */

enum { COPIES = 3, SUBMITS = 8 };

/* the shaders with a port, by how their uniforms are laid out */
enum { PK_RAW, PK_ROW1_INT, PK_G3D, PK_WORLD, PK_EDGE, PK_FOG };

typedef struct {
    const unsigned char *spirv;
    size_t spirv_n;
    int stage;                          /* SDL_GPUShaderStage */
    const XsdkBuiltShader *built;
    int push, push_regs;                /* the port's push block, or push_regs 0 */
    int vertex_base;                    /* the vertex shader's base register, -1: none */
    int pack;                           /* PK_* */
    /* a vertex shader: the usage and index of the module's attribute at
     * locations 0..2, as the port's locations take them */
    u32 usage[3], usage_index[3];
    const char *name;
} ShaderDef;

static const ShaderDef k_defs[] = {
    { present_vs_spirv, sizeof present_vs_spirv, SDL_GPU_SHADERSTAGE_VERTEX, &present_vert, PRESENT_VERT_PUSH,
      PRESENT_VERT_PUSH_REGISTERS, PRESENT_VERT_VERTEX_BASE_0_0, PK_RAW, { 0 }, { 0 }, "present vs" },
    { present_fs_spirv, sizeof present_fs_spirv, SDL_GPU_SHADERSTAGE_FRAGMENT, &present_frag, PRESENT_FRAG_PUSH,
      PRESENT_FRAG_PUSH_REGISTERS, -1, PK_RAW, { 0 }, { 0 }, "present" },
    { blur_fs_spirv, sizeof blur_fs_spirv, SDL_GPU_SHADERSTAGE_FRAGMENT, &blur_frag, BLUR_FRAG_PUSH,
      BLUR_FRAG_PUSH_REGISTERS, -1, PK_RAW, { 0 }, { 0 }, "blur" },
    { canvas_fs_spirv, sizeof canvas_fs_spirv, SDL_GPU_SHADERSTAGE_FRAGMENT, &canvas_frag, 0, 0, -1, PK_RAW,
      { 0 }, { 0 }, "canvas" },
    { capture_fs_spirv, sizeof capture_fs_spirv, SDL_GPU_SHADERSTAGE_FRAGMENT, &capture_frag, CAPTURE_FRAG_PUSH,
      CAPTURE_FRAG_PUSH_REGISTERS, -1, PK_ROW1_INT, { 0 }, { 0 }, "capture" },
    { comp3d_fs_spirv, sizeof comp3d_fs_spirv, SDL_GPU_SHADERSTAGE_FRAGMENT, &comp3d_frag, COMP3D_FRAG_PUSH,
      COMP3D_FRAG_PUSH_REGISTERS, -1, PK_ROW1_INT, { 0 }, { 0 }, "comp3d" },
    { world_fs_spirv, sizeof world_fs_spirv, SDL_GPU_SHADERSTAGE_FRAGMENT, &world_frag, WORLD_FRAG_PUSH,
      WORLD_FRAG_PUSH_REGISTERS, -1, PK_WORLD, { 0 }, { 0 }, "world" },
    /* g3d's module attributes: 0 pos, 1 st, 2 rgb; the port reads pos at
     * POSITION, rgb at COLOR, st at TEXCOORD */
    { g3d_vs_spirv, sizeof g3d_vs_spirv, SDL_GPU_SHADERSTAGE_VERTEX, &g3d_vert, 0, 0, -1, PK_RAW,
      { XSDK_USAGE_POSITION, XSDK_USAGE_TEXCOORD, XSDK_USAGE_COLOR }, { 0, 0, 0 }, "g3d vs" },
    { g3d_fs_spirv, sizeof g3d_fs_spirv, SDL_GPU_SHADERSTAGE_FRAGMENT, &g3d_frag, G3D_FRAG_PUSH,
      G3D_FRAG_PUSH_REGISTERS, -1, PK_G3D, { 0 }, { 0 }, "g3d" },
    /* the post passes over the 3D frame: a triangle over the target, the
     * frame's colour, ID and depth in slots 0 to 2 */
    { edge_vs_spirv, sizeof edge_vs_spirv, SDL_GPU_SHADERSTAGE_VERTEX, &edge_vert, 0, 0, EDGE_VERT_VERTEX_BASE_0_0,
      PK_RAW, { 0 }, { 0 }, "edge vs" },
    { edge_fs_spirv, sizeof edge_fs_spirv, SDL_GPU_SHADERSTAGE_FRAGMENT, &edge_frag, EDGE_FRAG_PUSH,
      EDGE_FRAG_PUSH_REGISTERS, -1, PK_EDGE, { 0 }, { 0 }, "edge" },
    { fog_fs_spirv, sizeof fog_fs_spirv, SDL_GPU_SHADERSTAGE_FRAGMENT, &fog_frag, FOG_FRAG_PUSH,
      FOG_FRAG_PUSH_REGISTERS, -1, PK_FOG, { 0 }, { 0 }, "fog" },
    { depthclear_fs_spirv, sizeof depthclear_fs_spirv, SDL_GPU_SHADERSTAGE_FRAGMENT, &depthclear_frag,
      DEPTHCLEAR_FRAG_PUSH, DEPTHCLEAR_FRAG_PUSH_REGISTERS, -1, PK_RAW, { 0 }, { 0 }, "depthclear" },
};
#define NDEFS ((int)(sizeof k_defs / sizeof k_defs[0]))

typedef struct { const ShaderDef *def; } XShader;

typedef struct XTex {
    u32 sdl_format, usage;
    u32 w, h;
    int depth;                          /* a depth-stencil target: eDRAM only */
    int swap;                           /* the TV's frame */
    int ncopies, cur;
    XsdkTexture copy[COPIES];
    u32 used[COPIES];                   /* the submit serial that last read or wrote each */
    u32 target_format;                  /* XSDK_TARGET_* */
    u8 *shadow;                         /* what the CPU uploaded, whole (not a target's: UploadToGPUTexture) */
} XTex;

typedef struct {
    XsdkSamplerState state;
} XSampler;

typedef struct {
    u32 size, usage;
    int cur;
    volatile uint32_t *mem[COPIES];
    u32 addr[COPIES];
    u32 used[COPIES];
} XBuf;

typedef struct {
    u32 size, usage;
    u32 block;                          /* the module's block, made at the first map */
    /* a download waiting: the texture copy, its rows, where in the block */
    XTex *dl_tex;
    int dl_copy;
    u32 dl_x, dl_y, dl_w, dl_h, dl_offset, dl_row_px;
    u32 dl_serial;
} XTb;

typedef struct {
    const ShaderDef *vdef, *fdef;
    XsdkShader vs, ps;
    int ok;
    u32 prim;
    u32 pitch;
    int has_vb;
    u32 ntargets;
    XsdkBlendState blend[4];
    int uses_constant;
    XsdkDepthStencil ds;
    int has_ds;
    XsdkRasterState raster;
} XPipe;

typedef struct { u32 serial; } XFence;

static XTex g_swap = { .swap = 1 };
static u32 g_frame_w, g_frame_h;
static XsdkSamplerState g_point, g_linear;
static XsdkShader g_copy_vs, g_copy_ps, g_clear_vs, g_clear_ps;
static XsdkBlendState g_noblend[4], g_nowrite;
static XsdkDepthStencilState g_nodepth;
static XsdkRasterState g_noraster;

/* submits: serial n's fence, once submitted */
static u32 g_serial = 1;
static u32 g_fence_of[SUBMITS];
static u32 g_fence_serial[SUBMITS];

/* the pass and the bindings */
static struct {
    int on, ok;
    int tiled;                          /* recorded once, run a band at a time (past eDRAM) */
    float clear[3][4];
    u32 w, h, n;
    XTex *ct[4];
    int store[4];
    XTex *ds;
    XPipe *pipe;
    int shaders_set;                    /* the pipe's shaders are the GPU's */
    u32 stencil_ref;
    float blendc[4];
    XTex *tex[8];
    XSampler *smp[8];
    XBuf *vb;
    u32 vb_offset;
    XBuf *ib;
    u32 ib_offset;
    int ib32;
} g_p;

/* what eDRAM holds since the last pass: one target from tile 0 */
static struct {
    XTex *tex;
    int copy;
    u32 w, h;
} g_edram;

static u8 g_vu[4096], g_fu[4096];
static u32 g_vu_n, g_fu_n;

/* ------------------------------------------------------------------ */
/* Submits and fences                                                  */
/* ------------------------------------------------------------------ */

/* What the CPU waited on the GPU for, and what it asked of it, a report a
 * few seconds (host_xsdk_gpu_report, from xsdk_video.c's frame line). */
enum { W_READ, W_UPLOAD, W_RING, W_FENCE, W_OTHER, W_KINDS };
static struct {
    uint64_t wait_ns[W_KINDS];
    u32 waits[W_KINDS];
    uint64_t upload_ns, upload_bytes;
    u32 draws, passes, banded, submits, menu_rects, menu_batches, direct;
} g_st;
static int g_why = W_OTHER;

static void gwait(uint32_t fence)
{
    if (xsdk_gpu_fence_done(fence)) {
        return;
    }
    {
        const Uint64 t0 = SDL_GetTicksNS();

        xsdk_gpu_wait(fence, 1000);
        g_st.wait_ns[g_why] += SDL_GetTicksNS() - t0;
        g_st.waits[g_why]++;
    }
}

void host_xsdk_gpu_report(unsigned frames)
{
    static const char *const names[W_KINDS] = { "read back", "upload", "ring", "fences", "other" };
    char line[400];
    int at = 0, i;

    if (frames == 0 || (g_st.passes == 0 && g_st.submits == 0)) {
        return;
    }
    at += snprintf(line + at, sizeof line - (size_t)at, "gpu: a frame: waits");
    for (i = 0; i < W_KINDS; i++) {
        at += snprintf(line + at, sizeof line - (size_t)at, " %s %.2f ms (%.1f)", names[i],
                       (double)g_st.wait_ns[i] / 1e6 / frames, (double)g_st.waits[i] / frames);
    }
    snprintf(line + at, sizeof line - (size_t)at,
             "; uploads %.2f ms %.0f KB; draws %.0f, passes %.1f (in bands %.1f), submits %.1f, menu %.1f batches %.0f rects, direct %u",
             (double)g_st.upload_ns / 1e6 / frames, (double)g_st.upload_bytes / 1024.0 / frames,
             (double)g_st.draws / frames, (double)g_st.passes / frames, (double)g_st.banded / frames,
             (double)g_st.submits / frames, (double)g_st.menu_batches / frames, (double)g_st.menu_rects / frames,
             (unsigned)g_st.direct);
    xsdk_log_write("%s", line);
    memset(&g_st, 0, sizeof g_st);
}

/* Waits till the GPU is past submit serial s (now if it isn't submitted). */
static void wait_serial(u32 s)
{
    u32 slot;

    if (s == 0) {
        return;
    }
    if (s >= g_serial) {
        /* not submitted: everything queued so far */
        gwait(xsdk_gpu_fence());
        return;
    }
    if (g_serial - s > SUBMITS - 1) {
        return;                         /* long past: the ring moved on (submits wait in turn) */
    }
    slot = s % SUBMITS;
    if (g_fence_serial[slot] == s) {
        gwait(g_fence_of[slot]);
    }
}

static int serial_done(u32 s)
{
    u32 slot;

    if (s == 0) {
        return 1;
    }
    if (s >= g_serial) {
        return 0;
    }
    if (g_serial - s > SUBMITS - 1) {
        return 1;
    }
    slot = s % SUBMITS;
    return g_fence_serial[slot] != s || xsdk_gpu_fence_done(g_fence_of[slot]);
}

static u32 submit(void)
{
    u32 slot = g_serial % SUBMITS, s = g_serial;

    /* the slot's old submit must be finished before it is forgotten */
    if (g_fence_serial[slot] != 0) {
        const int why = g_why;

        g_why = W_RING;
        gwait(g_fence_of[slot]);
        g_why = why;
    }
    g_st.submits++;
    g_fence_of[slot] = xsdk_gpu_fence();
    g_fence_serial[slot] = s;
    g_serial++;
    return s;
}

/* ------------------------------------------------------------------ */
/* Setup                                                               */
/* ------------------------------------------------------------------ */

static int load(XsdkShader *s, const XsdkBuiltShader *b)
{
    NTSTATUS st = xsdk_shader_load(s, b->container, b->container_bytes);

    if (!NT_SUCCESS(st)) {
        xsdk_log_write("eidos360: GPU: a shader did not load: 0x%08X", (unsigned)st);
        return -1;
    }
    return 0;
}

static int g_ready;

static int ready(void)
{
    XsdkSampler s = { .mip_filter = XSDK_FILTER_POINT, .address_u = XSDK_ADDRESS_CLAMP,
                      .address_v = XSDK_ADDRESS_CLAMP, .address_w = XSDK_ADDRESS_CLAMP };
    const XsdkBlend none = { .color_source = XSDK_BLEND_ONE, .color_dest = XSDK_BLEND_ZERO,
                             .color_op = XSDK_BLEND_OP_ADD, .alpha_source = XSDK_BLEND_ONE,
                             .alpha_dest = XSDK_BLEND_ZERO, .alpha_op = XSDK_BLEND_OP_ADD,
                             .write_mask = XSDK_WRITE_ALL };
    XsdkBlend off = none;
    int i;

    if (g_ready) {
        return g_ready > 0 ? 0 : -1;
    }
    g_ready = -1;
    if (!host_xsdk_frame_size(&g_frame_w, &g_frame_h)) {
        return -1;
    }
    /* a wait looks at its fence every 5 us for 2 ms before it sleeps: a
     * 1 ms sleep takes about 2 ms on the console (xsdk docs/HARDWARE.md,
     * "Sleeps, write speeds"), and the frame waits on the GPU a few times */
    xsdk_gpu_set_wait_spin(2000);
    s.mag_filter = s.min_filter = XSDK_FILTER_POINT;
    xsdk_texture_sampler_state(&g_point, &s);
    s.mag_filter = s.min_filter = XSDK_FILTER_LINEAR;
    xsdk_texture_sampler_state(&g_linear, &s);
    for (i = 0; i < 4; i++) {
        xsdk_gpu_blend_state(&g_noblend[i], &none);
    }
    off.write_mask = 0;
    xsdk_gpu_blend_state(&g_nowrite, &off);
    xsdk_gpu_depth_stencil_state(&g_nodepth, &(const XsdkDepthStencil){ .depth_test = false });
    xsdk_gpu_raster_state(&g_noraster, &(const XsdkRaster){ .cull = XSDK_CULL_NONE });
    if (load(&g_copy_vs, &present_vert) || load(&g_copy_ps, &canvas_frag) || load(&g_clear_vs, &clear_vert) ||
        load(&g_clear_ps, &clear_frag)) {
        return -1;
    }
    xsdk_gpu_set_resolve_clears(false, false);
    g_swap.w = g_frame_w;
    g_swap.h = g_frame_h;
    g_swap.sdl_format = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
    g_ready = 1;
    xsdk_log_write("eidos360: the game's GPU drawing runs on the 360's GPU (frame %ux%u)", (unsigned)g_frame_w,
                   (unsigned)g_frame_h);
    return 0;
}

/* ------------------------------------------------------------------ */
/* The device and the window                                           */
/* ------------------------------------------------------------------ */

static int g_device;

u32 w2c_env_SDL_CreateGPUDevice(struct w2c_env *e, u32 formats, u32 debug, u32 name)
{
    (void)e;
    (void)debug;
    (void)name;
    if (!(formats & SDL_GPU_SHADERFORMAT_SPIRV) || ready() != 0) {
        return 0;
    }
    return OBJ(&g_device);
}

void w2c_env_SDL_DestroyGPUDevice(struct w2c_env *e, u32 dev)
{
    (void)e;
    xsdk_gpu_wait(xsdk_gpu_fence(), 1000);
    host_handle_drop(dev);
}

u32 w2c_env_SDL_GetGPUDeviceDriver(struct w2c_env *e, u32 dev)
{
    static u32 at;

    (void)e;
    (void)dev;
    if (at == 0) {
        at = host_malloc(8);
        if (at != 0) {
            memcpy(host_ptr(at, 6), "xenos", 6);
        }
    }
    return at;
}

u32 w2c_env_SDL_GetGPUShaderFormats(struct w2c_env *e, u32 dev)
{
    (void)e;
    (void)dev;
    return SDL_GPU_SHADERFORMAT_SPIRV;
}

u32 w2c_env_SDL_ClaimWindowForGPUDevice(struct w2c_env *e, u32 dev, u32 win)
{
    (void)e; (void)dev; (void)win;
    return 1;
}

void w2c_env_SDL_ReleaseWindowFromGPUDevice(struct w2c_env *e, u32 dev, u32 win)
{
    (void)e; (void)dev; (void)win;
}

u32 w2c_env_SDL_WindowSupportsGPUPresentMode(struct w2c_env *e, u32 dev, u32 win, u32 mode)
{
    (void)e; (void)dev; (void)win;
    return mode == SDL_GPU_PRESENTMODE_VSYNC;
}

u32 w2c_env_SDL_SetGPUSwapchainParameters(struct w2c_env *e, u32 dev, u32 win, u32 comp, u32 mode)
{
    (void)e; (void)dev; (void)win; (void)comp; (void)mode;
    return 1;
}

u32 w2c_env_SDL_SetGPUAllowedFramesInFlight(struct w2c_env *e, u32 dev, u32 n)
{
    (void)e; (void)dev; (void)n;
    return 1;
}

/* the formats below, as targets, samplers or depth */
static int tex_format(u32 f, u32 usage, u32 *xf, u32 *target)
{
    int is_target = (usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) != 0;

    switch (f) {
    case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM:
        *xf = XSDK_FORMAT_R8G8B8A8;
        *target = XSDK_TARGET_8_8_8_8;
        return 1;
    case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM:
        *xf = XSDK_FORMAT_B8G8R8A8;
        *target = XSDK_TARGET_8_8_8_8;
        return 1;
    case SDL_GPU_TEXTUREFORMAT_R8_UNORM:
        /* drawn into: an 8_8_8_8 target, read back as its red */
        *xf = is_target ? XSDK_FORMAT_R8G8B8A8 : XSDK_FORMAT_R8;
        *target = XSDK_TARGET_8_8_8_8;
        return 1;
    case SDL_GPU_TEXTUREFORMAT_R32_FLOAT:
        *xf = XSDK_FORMAT_R32F;
        *target = XSDK_TARGET_32_FLOAT;
        return 1;
    default:
        return 0;
    }
}

u32 w2c_env_SDL_GPUTextureSupportsFormat(struct w2c_env *e, u32 dev, u32 fmt, u32 type, u32 usage)
{
    u32 xf, t;

    (void)e;
    (void)dev;
    if (type != SDL_GPU_TEXTURETYPE_2D) {
        return 0;
    }
    if (usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET) {
        return fmt == SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT;
    }
    return (u32)tex_format(fmt, usage, &xf, &t);
}

u32 w2c_env_SDL_WaitForGPUIdle(struct w2c_env *e, u32 dev)
{
    (void)e;
    (void)dev;
    g_why = W_FENCE;
    gwait(xsdk_gpu_fence());
    g_why = W_OTHER;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Shaders and pipelines                                               */
/* ------------------------------------------------------------------ */

u32 w2c_env_SDL_CreateGPUShader(struct w2c_env *e, u32 dev, u32 info)
{
    u32 n = F32(info, WShaderCI, code_size), code = F32(info, WShaderCI, code);
    u32 stage = F32(info, WShaderCI, stage), fmt = F32(info, WShaderCI, format);
    const unsigned char *bytes = n != 0 ? (const unsigned char *)host_ptr(code, n) : NULL;
    XShader *s;
    int i;

    (void)e;
    (void)dev;
    if (fmt != SDL_GPU_SHADERFORMAT_SPIRV || bytes == NULL) {
        return 0;
    }
    for (i = 0; i < NDEFS; i++) {
        if (k_defs[i].stage == (int)stage && k_defs[i].spirv_n == n && memcmp(k_defs[i].spirv, bytes, n) == 0) {
            break;
        }
    }
    if (i == NDEFS) {
        xsdk_log_write("eidos360: GPU: a %s shader of %u bytes has no 360 version: that part stays on the CPU",
                       stage == SDL_GPU_SHADERSTAGE_VERTEX ? "vertex" : "fragment", (unsigned)n);
        return 0;
    }
    s = (XShader *)calloc(1, sizeof *s);
    if (s == NULL) {
        return 0;
    }
    s->def = &k_defs[i];
    return OBJ(s);
}

static u32 blend_factor(u32 f)
{
    switch (f) {
    case SDL_GPU_BLENDFACTOR_ZERO: return XSDK_BLEND_ZERO;
    case SDL_GPU_BLENDFACTOR_ONE: return XSDK_BLEND_ONE;
    case SDL_GPU_BLENDFACTOR_SRC_COLOR: return XSDK_BLEND_SRC_COLOR;
    case SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR: return XSDK_BLEND_ONE_MINUS_SRC_COLOR;
    case SDL_GPU_BLENDFACTOR_DST_COLOR: return XSDK_BLEND_DST_COLOR;
    case SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR: return XSDK_BLEND_ONE_MINUS_DST_COLOR;
    case SDL_GPU_BLENDFACTOR_SRC_ALPHA: return XSDK_BLEND_SRC_ALPHA;
    case SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA: return XSDK_BLEND_ONE_MINUS_SRC_ALPHA;
    case SDL_GPU_BLENDFACTOR_DST_ALPHA: return XSDK_BLEND_DST_ALPHA;
    case SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA: return XSDK_BLEND_ONE_MINUS_DST_ALPHA;
    case SDL_GPU_BLENDFACTOR_CONSTANT_COLOR: return XSDK_BLEND_CONSTANT_COLOR;
    case SDL_GPU_BLENDFACTOR_ONE_MINUS_CONSTANT_COLOR: return XSDK_BLEND_ONE_MINUS_CONSTANT_COLOR;
    case SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE: return XSDK_BLEND_SRC_ALPHA_SATURATE;
    default: return XSDK_BLEND_ONE;
    }
}

static u32 blend_op(u32 o)
{
    switch (o) {
    case SDL_GPU_BLENDOP_SUBTRACT: return XSDK_BLEND_OP_SUBTRACT;
    case SDL_GPU_BLENDOP_REVERSE_SUBTRACT: return XSDK_BLEND_OP_REVERSE_SUBTRACT;
    case SDL_GPU_BLENDOP_MIN: return XSDK_BLEND_OP_MIN;
    case SDL_GPU_BLENDOP_MAX: return XSDK_BLEND_OP_MAX;
    default: return XSDK_BLEND_OP_ADD;
    }
}

/* SDL's comparisons and stencil operations run in Xenos's order, one up */
static u32 cmp(u32 c) { return c >= 1 && c <= 8 ? c - 1 : XSDK_COMPARE_ALWAYS; }
static u32 sop(u32 o) { return o >= 1 && o <= 8 ? o - 1 : XSDK_STENCIL_KEEP; }

static u32 vertex_format(u32 f)
{
    switch (f) {
    case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT: return XSDK_VERTEX_FLOAT1;
    case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2: return XSDK_VERTEX_FLOAT2;
    case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3: return XSDK_VERTEX_FLOAT3;
    case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4: return XSDK_VERTEX_FLOAT4;
    case SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM: return XSDK_VERTEX_UBYTE4N;
    default: return XSDK_VERTEX_FORMATS;
    }
}

u32 w2c_env_SDL_CreateGPUGraphicsPipeline(struct w2c_env *e, u32 dev, u32 info)
{
    XShader *vs = (XShader *)H(F32(info, WPipelineCI, vertex_shader));
    XShader *fs = (XShader *)H(F32(info, WPipelineCI, fragment_shader));
    const u32 vis = info + (u32)offsetof(WPipelineCI, vertex_input_state);
    const u32 rs = info + (u32)offsetof(WPipelineCI, rasterizer_state);
    const u32 ds = info + (u32)offsetof(WPipelineCI, depth_stencil_state);
    const u32 ti = info + (u32)offsetof(WPipelineCI, target_info);
    u32 nvb = F32(vis, WVertexInputState, num_vertex_buffers);
    u32 nat = F32(vis, WVertexInputState, num_vertex_attributes);
    u32 nct = F32(ti, WTargetInfo, num_color_targets);
    u32 cts = F32(ti, WTargetInfo, color_target_descriptions);
    XPipe *p;
    u32 i;

    (void)e;
    (void)dev;
    if (vs == NULL || fs == NULL || nct > 4) {
        return 0;
    }
    p = (XPipe *)calloc(1, sizeof *p);
    if (p == NULL) {
        return 0;
    }
    p->vdef = vs->def;
    p->fdef = fs->def;
    if (load(&p->vs, p->vdef->built) != 0 || load(&p->ps, p->fdef->built) != 0) {
        free(p);
        return 0;
    }
    if (nvb > 0 && nat > 0) {
        u32 vbd = F32(vis, WVertexInputState, vertex_buffer_descriptions);
        u32 ats = F32(vis, WVertexInputState, vertex_attributes);
        XsdkVertexElement el[8];
        u32 stride[1];
        NTSTATUS st;

        memset(el, 0, sizeof el);
        p->pitch = F32(vbd, SDL_GPUVertexBufferDescription, pitch);
        stride[0] = p->pitch;
        for (i = 0; i < nat && i < 8; i++) {
            u32 a = ats + i * (u32)sizeof(SDL_GPUVertexAttribute);
            u32 loc = F32(a, SDL_GPUVertexAttribute, location);

            el[i].usage = loc < 3 ? p->vdef->usage[loc] : XSDK_USAGE_TEXCOORD;
            el[i].usage_index = loc < 3 ? p->vdef->usage_index[loc] : loc - 2;
            el[i].format = vertex_format(F32(a, SDL_GPUVertexAttribute, format));
            el[i].stream = 0;
            el[i].offset_bytes = F32(a, SDL_GPUVertexAttribute, offset);
        }
        st = xsdk_shader_set_vertex_layout(&p->vs, el, nat < 8 ? nat : 8, stride);
        if (!NT_SUCCESS(st)) {
            xsdk_log_write("eidos360: GPU: the %s vertex layout was refused: 0x%08X", p->vdef->name, (unsigned)st);
            free(p);
            return 0;
        }
        p->has_vb = 1;
    }
    switch (F32(info, WPipelineCI, primitive_type)) {
    case SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP: p->prim = XSDK_PRIMITIVE_TRIANGLE_STRIP; break;
    case SDL_GPU_PRIMITIVETYPE_LINELIST: p->prim = XSDK_PRIMITIVE_LINE_LIST; break;
    case SDL_GPU_PRIMITIVETYPE_LINESTRIP: p->prim = XSDK_PRIMITIVE_LINE_STRIP; break;
    case SDL_GPU_PRIMITIVETYPE_POINTLIST: p->prim = XSDK_PRIMITIVE_POINT_LIST; break;
    default: p->prim = XSDK_PRIMITIVE_TRIANGLE_LIST; break;
    }
    p->ntargets = nct;
    for (i = 0; i < nct; i++) {
        u32 bs = cts + i * (u32)sizeof(SDL_GPUColorTargetDescription) +
                 (u32)offsetof(SDL_GPUColorTargetDescription, blend_state);
        XsdkBlend b;

        memset(&b, 0, sizeof b);
        if (F8(bs, SDL_GPUColorTargetBlendState, enable_blend)) {
            b.color_source = blend_factor(F32(bs, SDL_GPUColorTargetBlendState, src_color_blendfactor));
            b.color_dest = blend_factor(F32(bs, SDL_GPUColorTargetBlendState, dst_color_blendfactor));
            b.color_op = blend_op(F32(bs, SDL_GPUColorTargetBlendState, color_blend_op));
            b.alpha_source = blend_factor(F32(bs, SDL_GPUColorTargetBlendState, src_alpha_blendfactor));
            b.alpha_dest = blend_factor(F32(bs, SDL_GPUColorTargetBlendState, dst_alpha_blendfactor));
            b.alpha_op = blend_op(F32(bs, SDL_GPUColorTargetBlendState, alpha_blend_op));
            if (b.color_source >= XSDK_BLEND_CONSTANT_COLOR && b.color_source <= XSDK_BLEND_ONE_MINUS_CONSTANT_ALPHA) {
                p->uses_constant = 1;
            }
        } else {
            b.color_source = b.alpha_source = XSDK_BLEND_ONE;
            b.color_dest = b.alpha_dest = XSDK_BLEND_ZERO;
            b.color_op = b.alpha_op = XSDK_BLEND_OP_ADD;
        }
        b.write_mask = F8(bs, SDL_GPUColorTargetBlendState, enable_color_write_mask)
                           ? (F8(bs, SDL_GPUColorTargetBlendState, color_write_mask) & 0xFu)
                           : XSDK_WRITE_ALL;
        xsdk_gpu_blend_state(&p->blend[i], &b);
    }
    p->has_ds = F8(ti, WTargetInfo, has_depth_stencil_target) != 0;
    memset(&p->ds, 0, sizeof p->ds);
    if (p->has_ds) {
        u32 fr = ds + (u32)offsetof(SDL_GPUDepthStencilState, front_stencil_state);
        u32 bk = ds + (u32)offsetof(SDL_GPUDepthStencilState, back_stencil_state);

        p->ds.depth_test = F8(ds, SDL_GPUDepthStencilState, enable_depth_test) != 0;
        p->ds.depth_write = F8(ds, SDL_GPUDepthStencilState, enable_depth_write) != 0;
        p->ds.depth_compare = cmp(F32(ds, SDL_GPUDepthStencilState, compare_op));
        p->ds.stencil_test = F8(ds, SDL_GPUDepthStencilState, enable_stencil_test) != 0;
        p->ds.stencil_compare = cmp(F32(fr, SDL_GPUStencilOpState, compare_op));
        p->ds.stencil_fail = sop(F32(fr, SDL_GPUStencilOpState, fail_op));
        p->ds.stencil_depth_fail = sop(F32(fr, SDL_GPUStencilOpState, depth_fail_op));
        p->ds.stencil_pass = sop(F32(fr, SDL_GPUStencilOpState, pass_op));
        p->ds.stencil_read_mask = F8(ds, SDL_GPUDepthStencilState, compare_mask);
        p->ds.stencil_write_mask = F8(ds, SDL_GPUDepthStencilState, write_mask);
        p->ds.two_sided = true;
        p->ds.back.compare = cmp(F32(bk, SDL_GPUStencilOpState, compare_op));
        p->ds.back.fail = sop(F32(bk, SDL_GPUStencilOpState, fail_op));
        p->ds.back.depth_fail = sop(F32(bk, SDL_GPUStencilOpState, depth_fail_op));
        p->ds.back.pass = sop(F32(bk, SDL_GPUStencilOpState, pass_op));
        p->ds.back.read_mask = p->ds.stencil_read_mask;
        p->ds.back.write_mask = p->ds.stencil_write_mask;
    }
    {
        XsdkRaster r;
        u32 cull = F32(rs, SDL_GPURasterizerState, cull_mode);

        memset(&r, 0, sizeof r);
        r.cull = cull == SDL_GPU_CULLMODE_BACK ? XSDK_CULL_BACK
               : cull == SDL_GPU_CULLMODE_FRONT ? XSDK_CULL_FRONT : XSDK_CULL_NONE;
        r.front_clockwise = F32(rs, SDL_GPURasterizerState, front_face) == SDL_GPU_FRONTFACE_CLOCKWISE;
        if (F8(rs, SDL_GPURasterizerState, enable_depth_bias)) {
            r.depth_bias = FF(rs, SDL_GPURasterizerState, depth_bias_constant_factor);
            r.depth_bias_slope = FF(rs, SDL_GPURasterizerState, depth_bias_slope_factor);
        }
        r.fill = F32(rs, SDL_GPURasterizerState, fill_mode) == SDL_GPU_FILLMODE_LINE ? XSDK_FILL_WIREFRAME
                                                                                     : XSDK_FILL_SOLID;
        xsdk_gpu_raster_state(&p->raster, &r);
    }
    p->ok = 1;
    return OBJ(p);
}

/* ------------------------------------------------------------------ */
/* Textures, samplers, buffers                                         */
/* ------------------------------------------------------------------ */

u32 w2c_env_SDL_CreateGPUTexture(struct w2c_env *e, u32 dev, u32 info)
{
    u32 fmt = F32(info, SDL_GPUTextureCreateInfo, format);
    u32 usage = F32(info, SDL_GPUTextureCreateInfo, usage);
    u32 w = F32(info, SDL_GPUTextureCreateInfo, width), h = F32(info, SDL_GPUTextureCreateInfo, height);
    u32 levels = F32(info, SDL_GPUTextureCreateInfo, num_levels);
    XTex *t;
    u32 xf, target;
    int i;

    (void)e;
    (void)dev;
    if (w == 0 || h == 0 || w > 8192 || h > 8192) {
        return 0;
    }
    t = (XTex *)calloc(1, sizeof *t);
    if (t == NULL) {
        return 0;
    }
    t->sdl_format = fmt;
    t->usage = usage;
    t->w = w;
    t->h = h;
    if (usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET) {
        t->depth = 1;                   /* eDRAM's alone: never sampled here */
        return OBJ(t);
    }
    if (!tex_format(fmt, usage, &xf, &target)) {
        SAY_ONCE("eidos360: GPU: texture format %u is not taken", (unsigned)fmt);
        free(t);
        return 0;
    }
    if (levels > 1) {
        SAY_ONCE("eidos360: GPU: a texture asked for %u levels; it gets 1", (unsigned)levels);
    }
    t->target_format = target;
    /* two copies, so an upload never meets a draw still reading (the
     * screens' pictures are targets the CPU also writes) */
    t->ncopies = 2;
    for (i = 0; i < t->ncopies; i++) {
        NTSTATUS st = xsdk_texture_create(&t->copy[i], xf, w, h, 1, true);

        if (!NT_SUCCESS(st)) {
            xsdk_log_write("eidos360: GPU: a %ux%u texture was not made: 0x%08X", (unsigned)w, (unsigned)h,
                           (unsigned)st);
            while (--i >= 0) {
                xsdk_texture_free(&t->copy[i]);
            }
            free(t);
            return 0;
        }
        xsdk_texture_base_at_corner(&t->copy[i]);
        {
            /* cleared: a texture read before anything is drawn or uploaded
             * into it shows nothing rather than old memory */
            volatile uint32_t *px = t->copy[i].texels;
            u32 k;

            for (k = 0; k < t->copy[i].size_bytes / 4u; k++) {
                px[k] = 0;
            }
            xsdk_gpu_invalidate(t->copy[i].address, t->copy[i].size_bytes);
        }
    }
    return OBJ(t);
}

u32 w2c_env_SDL_CreateGPUSampler(struct w2c_env *e, u32 dev, u32 info)
{
    XSampler *s = (XSampler *)calloc(1, sizeof *s);
    XsdkSampler x;
    u32 a[3], i;

    (void)e;
    (void)dev;
    if (s == NULL) {
        return 0;
    }
    a[0] = F32(info, SDL_GPUSamplerCreateInfo, address_mode_u);
    a[1] = F32(info, SDL_GPUSamplerCreateInfo, address_mode_v);
    a[2] = F32(info, SDL_GPUSamplerCreateInfo, address_mode_w);
    for (i = 0; i < 3; i++) {
        a[i] = a[i] == SDL_GPU_SAMPLERADDRESSMODE_REPEAT ? XSDK_ADDRESS_WRAP
             : a[i] == SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT ? XSDK_ADDRESS_MIRROR : XSDK_ADDRESS_CLAMP;
    }
    memset(&x, 0, sizeof x);
    x.mag_filter = F32(info, SDL_GPUSamplerCreateInfo, mag_filter) == SDL_GPU_FILTER_LINEAR ? XSDK_FILTER_LINEAR
                                                                                            : XSDK_FILTER_POINT;
    x.min_filter = F32(info, SDL_GPUSamplerCreateInfo, min_filter) == SDL_GPU_FILTER_LINEAR ? XSDK_FILTER_LINEAR
                                                                                            : XSDK_FILTER_POINT;
    x.mip_filter = XSDK_FILTER_POINT;
    x.address_u = a[0];
    x.address_v = a[1];
    x.address_w = a[2];
    xsdk_texture_sampler_state(&s->state, &x);
    return OBJ(s);
}

u32 w2c_env_SDL_CreateGPUBuffer(struct w2c_env *e, u32 dev, u32 info)
{
    u32 size = F32(info, SDL_GPUBufferCreateInfo, size);
    XBuf *b = (XBuf *)calloc(1, sizeof *b);
    int i;

    (void)e;
    (void)dev;
    if (b == NULL || size == 0) {
        free(b);
        return 0;
    }
    b->size = size;
    b->usage = F32(info, SDL_GPUBufferCreateInfo, usage);
    for (i = 0; i < COPIES; i++) {
        b->mem[i] = xsdk_gpu_alloc((size + 63u) & ~63u);
        if (b->mem[i] == NULL) {
            xsdk_log_write("eidos360: GPU: a buffer of %u bytes was not made", (unsigned)size);
            while (--i >= 0) {
                xsdk_gpu_free(b->mem[i]);
            }
            free(b);
            return 0;
        }
        b->addr[i] = xsdk_gpu_address(b->mem[i]);
    }
    return OBJ(b);
}

u32 w2c_env_SDL_CreateGPUTransferBuffer(struct w2c_env *e, u32 dev, u32 info)
{
    XTb *t = (XTb *)calloc(1, sizeof *t);

    (void)e;
    (void)dev;
    if (t == NULL) {
        return 0;
    }
    t->usage = F32(info, SDL_GPUTransferBufferCreateInfo, usage);
    t->size = F32(info, SDL_GPUTransferBufferCreateInfo, size);
    return OBJ(t);
}

u32 w2c_env_SDL_MapGPUTransferBuffer(struct w2c_env *e, u32 dev, u32 tb, u32 cycle)
{
    XTb *t = (XTb *)H(tb);

    (void)e;
    (void)dev;
    (void)cycle;
    if (t == NULL) {
        return 0;
    }
    if (t->block == 0) {
        t->block = host_malloc(t->size);
        if (t->block == 0) {
            return 0;
        }
    }
    if (t->usage == SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD && t->dl_tex != NULL) {
        /* the download's texels, once the GPU drew them */
        XTex *x = t->dl_tex;
        u32 bpp = x->copy[0].format == XSDK_FORMAT_R8 ? 1u : 4u;
        u32 row = t->dl_row_px * bpp;

        g_why = W_READ;
        wait_serial(t->dl_serial);
        g_why = W_OTHER;
        if (t->dl_x == 0 && t->dl_w == x->w && t->dl_offset + row * t->dl_h <= t->size) {
            xsdk_texture_download_rows(&x->copy[t->dl_copy], 0, t->dl_y, t->dl_h,
                                       host_ptr(t->block + t->dl_offset, row * t->dl_h), row);
        } else {
            SAY_ONCE("eidos360: GPU: a download of part of a row is not done");
        }
        t->dl_tex = NULL;
    }
    return t->block;
}

void w2c_env_SDL_UnmapGPUTransferBuffer(struct w2c_env *e, u32 dev, u32 tb)
{
    (void)e; (void)dev; (void)tb;
    /* (an upload reads the module's block when it is asked for) */
}

void w2c_env_SDL_ReleaseGPUTransferBuffer(struct w2c_env *e, u32 dev, u32 tb)
{
    XTb *t = (XTb *)H(tb);

    (void)e;
    (void)dev;
    if (t != NULL) {
        if (t->block != 0) {
            host_free(t->block);
        }
        free(t);
    }
    host_handle_drop(tb);
}

void w2c_env_SDL_ReleaseGPUTexture(struct w2c_env *e, u32 dev, u32 obj)
{
    XTex *t = (XTex *)H(obj);
    int i;

    (void)e;
    (void)dev;
    if (t != NULL && !t->swap) {
        u32 last = 0;

        for (i = 0; i < t->ncopies; i++) {
            if (t->used[i] > last) {
                last = t->used[i];
            }
        }
        wait_serial(last);
        for (i = 0; i < t->ncopies; i++) {
            xsdk_texture_free(&t->copy[i]);
        }
        if (g_edram.tex == t) {
            g_edram.tex = NULL;
        }
        free(t->shadow);
        free(t);
    }
    host_handle_drop(obj);
}

void w2c_env_SDL_ReleaseGPUShader(struct w2c_env *e, u32 dev, u32 obj)
{
    (void)e;
    (void)dev;
    free(H(obj));
    host_handle_drop(obj);
}

void w2c_env_SDL_ReleaseGPUGraphicsPipeline(struct w2c_env *e, u32 dev, u32 obj)
{
    XPipe *p = (XPipe *)H(obj);

    (void)e;
    (void)dev;
    if (p != NULL) {
        xsdk_gpu_wait(xsdk_gpu_fence(), 1000);
        xsdk_shader_free(&p->vs);
        xsdk_shader_free(&p->ps);
        if (g_p.pipe == p) {
            g_p.pipe = NULL;
        }
        free(p);
    }
    host_handle_drop(obj);
}

void w2c_env_SDL_ReleaseGPUSampler(struct w2c_env *e, u32 dev, u32 obj)
{
    (void)e;
    (void)dev;
    free(H(obj));
    host_handle_drop(obj);
}

void w2c_env_SDL_ReleaseGPUBuffer(struct w2c_env *e, u32 dev, u32 obj)
{
    XBuf *b = (XBuf *)H(obj);
    int i;

    (void)e;
    (void)dev;
    if (b != NULL) {
        u32 last = 0;

        for (i = 0; i < COPIES; i++) {
            if (b->used[i] > last) {
                last = b->used[i];
            }
        }
        wait_serial(last);
        for (i = 0; i < COPIES; i++) {
            xsdk_gpu_free(b->mem[i]);
        }
        free(b);
    }
    host_handle_drop(obj);
}

void w2c_env_SDL_ReleaseGPUFence(struct w2c_env *e, u32 dev, u32 obj)
{
    (void)e;
    (void)dev;
    free(H(obj));
    host_handle_drop(obj);
}

/* ------------------------------------------------------------------ */
/* Command buffers                                                     */
/* ------------------------------------------------------------------ */

static int g_cmd, g_copy_pass;

u32 w2c_env_SDL_AcquireGPUCommandBuffer(struct w2c_env *e, u32 dev)
{
    (void)e;
    (void)dev;
    return OBJ(&g_cmd);
}

u32 w2c_env_SDL_SubmitGPUCommandBuffer(struct w2c_env *e, u32 cmd)
{
    (void)e;
    submit();
    host_handle_drop(cmd);
    return 1;
}

u32 w2c_env_SDL_SubmitGPUCommandBufferAndAcquireFence(struct w2c_env *e, u32 cmd)
{
    XFence *f = (XFence *)calloc(1, sizeof *f);

    (void)e;
    if (f != NULL) {
        f->serial = submit();
    } else {
        submit();
    }
    host_handle_drop(cmd);
    return f != NULL ? OBJ(f) : 0;
}

u32 w2c_env_SDL_CancelGPUCommandBuffer(struct w2c_env *e, u32 cmd)
{
    (void)e;
    /* (what it queued has run or will: as a submit) */
    submit();
    host_handle_drop(cmd);
    return 1;
}

u32 w2c_env_SDL_WaitForGPUFences(struct w2c_env *e, u32 dev, u32 all, u32 fences, u32 n)
{
    u32 i;

    (void)e;
    (void)dev;
    (void)all;
    for (i = 0; i < n; i++) {
        XFence *f = (XFence *)H(host_ld32(fences + 4u * i));

        if (f != NULL) {
            g_why = W_FENCE;
            wait_serial(f->serial);
            g_why = W_OTHER;
        }
    }
    return 1;
}

u32 w2c_env_SDL_WaitAndAcquireGPUSwapchainTexture(struct w2c_env *e, u32 cmd, u32 win, u32 tex, u32 w, u32 h)
{
    (void)e;
    (void)cmd;
    (void)win;
    if (tex != 0) host_st32(tex, OBJ(&g_swap));
    if (w != 0) host_st32(w, g_swap.w);
    if (h != 0) host_st32(h, g_swap.h);
    return 1;
}

u32 w2c_env_SDL_BeginGPUCopyPass(struct w2c_env *e, u32 cmd)
{
    (void)e;
    (void)cmd;
    return OBJ(&g_copy_pass);
}

void w2c_env_SDL_EndGPUCopyPass(struct w2c_env *e, u32 cp)
{
    (void)e;
    host_handle_drop(cp);
}

/* The copy the CPU may write now: the current one if no submitted or queued
 * draw still reads it, else the other (waited for if it is busy too). */
static int writable_copy(u32 *used, int n, int cur)
{
    int i;

    if (serial_done(used[cur]) && used[cur] != g_serial) {
        return cur;
    }
    for (i = 1; i < n; i++) {
        int c = (cur + i) % n;

        if (serial_done(used[c]) && used[c] != g_serial) {
            return c;
        }
    }
    {
        int c = (cur + 1) % n;

        g_why = W_UPLOAD;
        wait_serial(used[c]);
        g_why = W_OTHER;
        return c;
    }
}

void w2c_env_SDL_UploadToGPUTexture(struct w2c_env *e, u32 cp, u32 src, u32 dst, u32 cycle)
{
    XTb *tb = (XTb *)H(F32(src, WTextureTransferInfo, transfer_buffer));
    XTex *t = (XTex *)H(F32(dst, WTextureRegion, texture));
    u32 off = F32(src, WTextureTransferInfo, offset), ppr = F32(src, WTextureTransferInfo, pixels_per_row);
    u32 x = F32(dst, WTextureRegion, x), y = F32(dst, WTextureRegion, y);
    u32 w = F32(dst, WTextureRegion, w), h = F32(dst, WTextureRegion, h);
    u32 bpp, row;
    int c;
    const u8 *from;
    Uint64 t0;

    (void)e;
    (void)cp;
    if (tb == NULL || t == NULL || t->depth || t->swap || tb->block == 0 || F32(dst, WTextureRegion, mip_level) != 0) {
        return;
    }
    bpp = t->copy[0].format == XSDK_FORMAT_R8 ? 1u : 4u;
    if (ppr == 0) {
        ppr = w;
    }
    if (x != 0 || w != t->w || !h || y >= t->h || h > t->h - y || ppr < w ||
        off > tb->size || ppr > (tb->size - off) / h / bpp) {
        SAY_ONCE("eidos360: GPU: an upload of part of a row (%u,%u %ux%u of %ux%u) is not done", (unsigned)x,
                 (unsigned)y, (unsigned)w, (unsigned)h, (unsigned)t->w, (unsigned)t->h);
        return;
    }
    row = ppr * bpp;
    from = (const u8 *)host_ptr(tb->block + off, row * h);
    if (ppr != t->w && t->shadow != NULL) {
        free(t->shadow);
        t->shadow = NULL;
    }
    if (h != t->h && !cycle && ppr == t->w && !(t->usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) &&
        t->ncopies > 1 && !(serial_done(t->used[t->cur]) && t->used[t->cur] != g_serial)) {
        /* Only a busy partial update needs a shadow. Full-frame pictures
         * (including sg_pic_flush's UI canvas) never pay for a second copy.
         * Only the CPU writes these textures, so seed from the current
         * version even when the GPU is sampling it. */
        t0 = SDL_GetTicksNS();
        if (t->shadow == NULL) {
            t->shadow = (u8 *)malloc((size_t)t->h * row);
            if (t->shadow != NULL) {
                xsdk_texture_download_rows(&t->copy[t->cur], 0, 0, t->h, t->shadow, row);
            }
        }
        if (t->shadow != NULL) {
            memcpy(t->shadow + (size_t)y * row, from, (size_t)row * h);
            from = t->shadow;
            y = 0;
            h = t->h;
        }
        g_st.upload_ns += SDL_GetTicksNS() - t0;
    }
    if (h == t->h || cycle) {
        /* the whole texture, or the old texels may go: a copy no draw reads */
        c = writable_copy(t->used, t->ncopies, t->cur);
    } else {
        /* part of the rows: the rest must stay, so the same copy, once free */
        c = t->cur;
        g_why = W_UPLOAD;
        wait_serial(t->used[c]);
        g_why = W_OTHER;
    }
    t0 = SDL_GetTicksNS();
    if (t->shadow != NULL && from != t->shadow) {
        memcpy(t->shadow + (size_t)y * row, from, (size_t)row * h);
    }
    xsdk_texture_upload_rows(&t->copy[c], 0, y, h, from, row);
    g_st.upload_ns += SDL_GetTicksNS() - t0;
    g_st.upload_bytes += (uint64_t)row * h;
    xsdk_gpu_invalidate(t->copy[c].address, t->copy[c].size_bytes);
    t->cur = c;
    if (g_edram.tex == t) {
        g_edram.tex = NULL;
    }
}

void w2c_env_SDL_DownloadFromGPUTexture(struct w2c_env *e, u32 cp, u32 src, u32 dst)
{
    XTex *t = (XTex *)H(F32(src, WTextureRegion, texture));
    XTb *tb = (XTb *)H(F32(dst, WTextureTransferInfo, transfer_buffer));

    (void)e;
    (void)cp;
    if (t == NULL || tb == NULL || t->depth || t->swap) {
        return;
    }
    tb->dl_tex = t;
    tb->dl_copy = t->cur;
    tb->dl_x = F32(src, WTextureRegion, x);
    tb->dl_y = F32(src, WTextureRegion, y);
    tb->dl_w = F32(src, WTextureRegion, w);
    tb->dl_h = F32(src, WTextureRegion, h);
    tb->dl_offset = F32(dst, WTextureTransferInfo, offset);
    tb->dl_row_px = F32(dst, WTextureTransferInfo, pixels_per_row);
    if (tb->dl_row_px == 0) {
        tb->dl_row_px = tb->dl_w;
    }
    tb->dl_serial = g_serial;
    t->used[t->cur] = g_serial;
}

void w2c_env_SDL_UploadToGPUBuffer(struct w2c_env *e, u32 cp, u32 src, u32 dst, u32 cycle)
{
    XTb *tb = (XTb *)H(F32(src, WTransferBufferLocation, transfer_buffer));
    u32 off = F32(src, WTransferBufferLocation, offset);
    XBuf *b = (XBuf *)H(F32(dst, WBufferRegion, buffer));
    u32 doff = F32(dst, WBufferRegion, offset), size = F32(dst, WBufferRegion, size);
    volatile uint32_t *d;
    const u8 *s;
    u32 i;
    int c;

    (void)e;
    (void)cp;
    if (tb == NULL || b == NULL || tb->block == 0 || off + size > tb->size || doff + size > b->size ||
        ((off | doff | size) & 3u) != 0) {
        return;
    }
    if (doff == 0 || cycle) {
        /* from the start (the module refills its buffers whole), or the old
         * bytes may go: a copy no draw reads */
        c = writable_copy(b->used, COPIES, b->cur);
    } else {
        c = b->cur;
        g_why = W_UPLOAD;
        wait_serial(b->used[c]);
        g_why = W_OTHER;
    }
    g_st.upload_bytes += size;
    /* every word into the console's byte order: the vertices are floats and
     * byte quads, the indices 32-bit */
    s = (const u8 *)host_ptr(tb->block + off, size);
    d = b->mem[c] + doff / 4u;
    for (i = 0; i < size / 4u; i++) {
        u32 v;

        memcpy(&v, s + 4u * i, 4);
        d[i] = __builtin_bswap32(v);
    }
    xsdk_gpu_invalidate(b->addr[c] + doff, size);
    b->cur = c;
}

/* ------------------------------------------------------------------ */
/* Render passes                                                       */
/* ------------------------------------------------------------------ */

static void fullscreen_clear(const float c[3][4], float depth, int depth_on, u8 stencil, const int write[3], u32 n)
{
    XsdkBlendState bl[4];
    XsdkDepthStencilState ds;
    float z[4] = { depth, depth, depth, depth };
    u32 i;

    for (i = 0; i < n; i++) {
        bl[i] = write[i] ? g_noblend[i] : g_nowrite;
    }
    if (depth_on) {
        XsdkDepthStencil d = { .depth_test = true, .depth_write = true, .depth_compare = XSDK_COMPARE_ALWAYS,
                               .stencil_test = true, .stencil_compare = XSDK_COMPARE_ALWAYS,
                               .stencil_fail = XSDK_STENCIL_REPLACE, .stencil_depth_fail = XSDK_STENCIL_REPLACE,
                               .stencil_pass = XSDK_STENCIL_REPLACE, .stencil_reference = stencil,
                               .stencil_read_mask = 0xFF, .stencil_write_mask = 0xFF };

        xsdk_gpu_depth_stencil_state(&ds, &d);
    } else {
        ds = g_nodepth;
    }
    xsdk_gpu_set_shaders(&g_clear_vs, &g_clear_ps);
    xsdk_built_shader_set_literals(&clear_vert);
    xsdk_built_shader_set_literals(&clear_frag);
    xsdk_gpu_set_vertex_constants(CLEAR_VERT_PUSH, z, CLEAR_VERT_PUSH_REGISTERS);
    xsdk_gpu_set_vertex_constants(CLEAR_VERT_VERTEX_BASE_0_0, (const float[4]){ 0, 0, 0, 0 }, 1);
    xsdk_gpu_set_pixel_constants(CLEAR_FRAG_PUSH, &c[0][0], CLEAR_FRAG_PUSH_REGISTERS);
    xsdk_gpu_set_blends(bl, n);
    xsdk_gpu_set_depth_stencil(&ds);
    xsdk_gpu_set_raster(&g_noraster);
    xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_LIST, 3);
    g_p.shaders_set = 0;
}

/* src's rectangle (u0, v0, u1, v1) over the target's rectangle (pixels), point or linear */
static void copy_quad(const XsdkTexture *src, const XsdkSamplerState *smp, const float uv[4], float x0, float y0,
                      float x1, float y1, u32 tw, u32 th)
{
    float rect[4], sizes[4] = { 0 };

    rect[0] = 2.f * x0 / (float)tw - 1.f;
    rect[1] = 1.f - 2.f * y1 / (float)th;
    rect[2] = 2.f * x1 / (float)tw - 1.f;
    rect[3] = 1.f - 2.f * y0 / (float)th;
    (void)sizes;
    xsdk_gpu_set_shaders(&g_copy_vs, &g_copy_ps);
    xsdk_built_shader_set_literals(&present_vert);
    xsdk_built_shader_set_literals(&canvas_frag);
    xsdk_gpu_set_vertex_constants(PRESENT_VERT_PUSH, rect, PRESENT_VERT_PUSH_REGISTERS);
    xsdk_gpu_set_vertex_constants(PRESENT_VERT_VERTEX_BASE_0_0, (const float[4]){ 0, 0, 0, 0 }, 1);
    xsdk_gpu_set_blend(&g_noblend[0]);
    xsdk_gpu_set_depth_stencil(&g_nodepth);
    xsdk_gpu_set_raster(&g_noraster);
    if (uv[0] != 0.f || uv[1] != 0.f || uv[2] != 1.f || uv[3] != 1.f) {
        /* the port's present.vert maps the corners to 0..1: a part of
         * the source is drawn as the whole scaled and shifted, scissored */
        float sx = uv[2] - uv[0], sy = uv[3] - uv[1];
        float W = (x1 - x0) / sx, Hh = (y1 - y0) / sy;
        float ax = x0 - uv[0] * W, ay = y0 - uv[1] * Hh;

        rect[0] = 2.f * ax / (float)tw - 1.f;
        rect[1] = 1.f - 2.f * (ay + Hh) / (float)th;
        rect[2] = 2.f * (ax + W) / (float)tw - 1.f;
        rect[3] = 1.f - 2.f * ay / (float)th;
        xsdk_gpu_set_vertex_constants(PRESENT_VERT_PUSH, rect, PRESENT_VERT_PUSH_REGISTERS);
        xsdk_gpu_set_scissor((u32)x0, (u32)y0, (u32)(x1 - x0), (u32)(y1 - y0));
    }
    xsdk_gpu_set_texture(CANVAS_FRAG_SAMPLER_0_0, src, smp);
    xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_STRIP, 4);
    xsdk_gpu_set_scissor(0, 0, tw, th);
    g_p.shaders_set = 0;
}

static const float k_whole[4] = { 0.f, 0.f, 1.f, 1.f };

/* A pass past eDRAM's tiles (the 3D at 1024x768 is 3 targets and depth):
 * its draws are recorded once and run a band of rows at a time, each band
 * resolved into its rows of the textures (xsdk_gpu_begin_tiles).  The
 * resolves clear each band for the next, to the pass's clear colours and
 * depth, so only passes that clear or don't care are taken. */
enum { TILE_DWORDS = 512u * 1024u };
static XsdkCommandBuffer g_tcb[2];
static u32 g_tcb_used[2];
static int g_tcb_next;

static u32 begin_tiled(u32 targets, u32 n, const XsdkColorTarget *ct, int has_depth, float cdepth, u8 cstencil)
{
    XsdkTiling t;
    XsdkCommandBuffer *cb;
    NTSTATUS st;
    u32 i;

    for (i = 0; i < n; i++) {
        if (F32(targets + i * (u32)sizeof(WColorTargetInfo), WColorTargetInfo, load_op) == SDL_GPU_LOADOP_LOAD) {
            SAY_ONCE("eidos360: GPU: a %ux%u pass past eDRAM that loads its targets is not drawn",
                     (unsigned)g_p.w, (unsigned)g_p.h);
            return OBJ(&g_p);
        }
    }
    memset(&t, 0, sizeof t);
    t.width = g_p.w;
    t.height = g_p.h;
    t.samples = 1;
    for (i = 0; i < n; i++) {
        t.targets[i].format = ct[i].format;
    }
    t.count = n;
    t.depth = has_depth;
    if (xsdk_gpu_tiling_bands(&t) == 0) {
        SAY_ONCE("eidos360: GPU: a %ux%u pass of %u targets can't be drawn in bands", (unsigned)g_p.w,
                 (unsigned)g_p.h, (unsigned)n);
        return OBJ(&g_p);
    }
    cb = &g_tcb[g_tcb_next];
    if (cb->dwords == NULL) {
        st = xsdk_gpu_command_buffer_create(cb, TILE_DWORDS);
        if (!NT_SUCCESS(st)) {
            SAY_ONCE("eidos360: GPU: no memory to record a pass in bands: 0x%08X", (unsigned)st);
            return OBJ(&g_p);
        }
    }
    g_why = W_RING;
    wait_serial(g_tcb_used[g_tcb_next]);
    g_why = W_OTHER;
    g_st.banded++;
    g_tcb_used[g_tcb_next] = g_serial;
    g_tcb_next ^= 1;
    xsdk_gpu_set_depth_clear(cdepth, cstencil);
    st = xsdk_gpu_begin_tiles(&t, cb);
    if (!NT_SUCCESS(st)) {
        SAY_ONCE("eidos360: GPU: xsdk_gpu_begin_tiles failed: 0x%08X", (unsigned)st);
        return OBJ(&g_p);
    }
    set_viewport(0.f, 0.f, (float)g_p.w, (float)g_p.h, 0.f, 1.f);
    xsdk_gpu_set_scissor(0, 0, g_p.w, g_p.h);
    {
        static int said;

        if (!said) {
            said = 1;
            xsdk_log_write("eidos360: GPU: a %ux%u pass of %u targets is drawn in %u bands", (unsigned)g_p.w,
                           (unsigned)g_p.h, (unsigned)n, (unsigned)xsdk_gpu_tiling_bands(&t));
        }
    }
    g_edram.tex = NULL;
    g_p.tiled = 1;
    g_p.ok = 1;
    return OBJ(&g_p);
}

u32 w2c_env_SDL_BeginGPURenderPass(struct w2c_env *e, u32 cmd, u32 targets, u32 n, u32 depth)
{
    XsdkColorTarget ct[4];
    float clear[3][4];
    int write[3] = { 0, 0, 0 }, any_clear = 0, depth_clear = 0;
    u32 tile = 0, i, w = 0, h = 0, depth_tile;
    float cdepth = 1.f;
    u8 cstencil = 0;

    (void)e;
    g_st.passes++;
    g_p.shaders_set = 0;
    (void)cmd;
    memset(&g_p, 0, offsetof(__typeof__(g_p), blendc));
    memset(clear, 0, sizeof clear);
    g_p.on = 1;
    if (n > 3) {
        SAY_ONCE("eidos360: GPU: a pass of %u targets is not drawn", (unsigned)n);
        return OBJ(&g_p);
    }
    g_p.n = n;
    for (i = 0; i < n; i++) {
        u32 a = targets + i * (u32)sizeof(WColorTargetInfo);
        XTex *t = (XTex *)H(F32(a, WColorTargetInfo, texture));

        if (t == NULL || t->depth) {
            return OBJ(&g_p);
        }
        if (i == 0) {
            w = t->w;
            h = t->h;
        }
        g_p.ct[i] = t;
        g_p.store[i] = F32(a, WColorTargetInfo, store_op) == SDL_GPU_STOREOP_STORE;
        ct[i].format = t->swap ? XSDK_TARGET_8_8_8_8 : t->target_format;
        ct[i].tile = tile;
        tile += xsdk_gpu_color_target_tiles(w, h, ct[i].format);
        if (F32(a, WColorTargetInfo, load_op) == SDL_GPU_LOADOP_CLEAR) {
            clear[i][0] = FF(a + (u32)offsetof(WColorTargetInfo, clear_color), SDL_FColor, r);
            clear[i][1] = FF(a + (u32)offsetof(WColorTargetInfo, clear_color), SDL_FColor, g);
            clear[i][2] = FF(a + (u32)offsetof(WColorTargetInfo, clear_color), SDL_FColor, b);
            clear[i][3] = FF(a + (u32)offsetof(WColorTargetInfo, clear_color), SDL_FColor, a);
            write[i] = 1;
            any_clear = 1;
        }
    }
    if (depth != 0) {
        XTex *d = (XTex *)H(F32(depth, WDepthStencilTargetInfo, texture));

        g_p.ds = d;
        if (n == 0 && d != NULL) {
            w = d->w;
            h = d->h;
        }
        if (F32(depth, WDepthStencilTargetInfo, load_op) == SDL_GPU_LOADOP_CLEAR ||
            F32(depth, WDepthStencilTargetInfo, stencil_load_op) == SDL_GPU_LOADOP_CLEAR) {
            depth_clear = 1;
            cdepth = FF(depth, WDepthStencilTargetInfo, clear_depth);
            cstencil = F8(depth, WDepthStencilTargetInfo, clear_stencil);
        }
    }
    if (n == 0 || w == 0 || h == 0) {
        return OBJ(&g_p);
    }
    depth_tile = tile;
    if (g_p.ct[0]->swap) {
        SAY_ONCE("eidos360: GPU: a pass into the swapchain is not drawn");
        return OBJ(&g_p);
    }
    g_p.w = w;
    g_p.h = h;
    memcpy(g_p.clear, clear, sizeof clear);
    if (tile + xsdk_gpu_target_tiles(w, h) > XSDK_EDRAM_TILES) {
        return begin_tiled(targets, n, ct, depth != 0, cdepth, cstencil);
    }
    xsdk_gpu_set_targets(w, h, ct, n, depth_tile);
    set_viewport(0.f, 0.f, (float)w, (float)h, 0.f, 1.f);
    xsdk_gpu_set_scissor(0, 0, w, h);
    /* a load: what the texture holds, drawn back unless eDRAM still has it */
    for (i = 0; i < n; i++) {
        u32 a = targets + i * (u32)sizeof(WColorTargetInfo);

        if (F32(a, WColorTargetInfo, load_op) != SDL_GPU_LOADOP_LOAD) {
            continue;
        }
        if (i == 0 && g_edram.tex == g_p.ct[0] && g_edram.copy == g_p.ct[0]->cur && g_edram.w == w &&
            g_edram.h == h) {
            continue;
        }
        if (i == 0) {
            copy_quad(&g_p.ct[0]->copy[g_p.ct[0]->cur], &g_point, k_whole, 0.f, 0.f, (float)w, (float)h, w, h);
            g_p.ct[0]->used[g_p.ct[0]->cur] = g_serial;
        } else {
            SAY_ONCE("eidos360: GPU: a load of target %u is not drawn back", (unsigned)i);
        }
    }
    if (any_clear || depth_clear) {
        fullscreen_clear((const float(*)[4])clear, cdepth, depth_clear && depth != 0, cstencil, write, n);
    }
    g_edram.tex = NULL;
    g_p.ok = 1;
    return OBJ(&g_p);
}

void w2c_env_SDL_EndGPURenderPass(struct w2c_env *e, u32 pass)
{
    static const float zero[4] = { 0.f, 0.f, 0.f, 0.f };
    u32 i;

    (void)e;
    if (g_p.ok && g_p.tiled) {
        XsdkTileResolve r[4];
        u32 k = 0;
        NTSTATUS st;

        memset(r, 0, sizeof r);
        for (i = 0; i < g_p.n; i++) {
            XTex *t = g_p.ct[i];

            if (g_p.store[i] && t != NULL) {
                r[k].target = i;
                r[k].texture = &t->copy[t->cur];
                memcpy(r[k].clear_rgba, g_p.clear[i], sizeof r[k].clear_rgba);
                t->used[t->cur] = g_serial;
                k++;
            }
        }
        st = xsdk_gpu_end_tiles(r, k);
        if (!NT_SUCCESS(st)) {
            SAY_ONCE("eidos360: GPU: a pass in bands was not drawn (0x%08X): too many draws to record?",
                     (unsigned)st);
        }
        g_p.on = g_p.ok = g_p.tiled = 0;
        host_handle_drop(pass);
        return;
    }
    if (g_p.ok) {
        for (i = 0; i < g_p.n; i++) {
            XTex *t = g_p.ct[i];

            if (g_p.store[i] && t != NULL) {
                xsdk_gpu_resolve_target(i, &t->copy[t->cur], zero);
                t->used[t->cur] = g_serial;
            }
        }
        if (g_p.n == 1 && g_p.ct[0] != NULL) {
            g_edram.tex = g_p.ct[0];
            g_edram.copy = g_p.ct[0]->cur;
            g_edram.w = g_p.w;
            g_edram.h = g_p.h;
        }
    }
    g_p.on = g_p.ok = 0;
    host_handle_drop(pass);
}

void w2c_env_SDL_BindGPUGraphicsPipeline(struct w2c_env *e, u32 pass, u32 p)
{
    (void)e;
    (void)pass;
    if ((XPipe *)H(p) != g_p.pipe) {
        g_p.pipe = (XPipe *)H(p);
        g_p.shaders_set = 0;
    }
}

void w2c_env_SDL_BindGPUFragmentSamplers(struct w2c_env *e, u32 pass, u32 first, u32 b, u32 n)
{
    u32 i;

    (void)e;
    (void)pass;
    for (i = 0; i < n && first + i < 8; i++) {
        g_p.tex[first + i] = (XTex *)H(host_ld32(b + 8u * i));
        g_p.smp[first + i] = (XSampler *)H(host_ld32(b + 8u * i + 4u));
    }
}

void w2c_env_SDL_BindGPUVertexBuffers(struct w2c_env *e, u32 pass, u32 first, u32 b, u32 n)
{
    (void)e;
    (void)pass;
    if (first == 0 && n > 0) {
        g_p.vb = (XBuf *)H(host_ld32(b));
        g_p.vb_offset = host_ld32(b + 4u);
    }
}

void w2c_env_SDL_BindGPUIndexBuffer(struct w2c_env *e, u32 pass, u32 b, u32 size)
{
    (void)e;
    (void)pass;
    g_p.ib = (XBuf *)H(host_ld32(b));
    g_p.ib_offset = host_ld32(b + 4u);
    g_p.ib32 = size == SDL_GPU_INDEXELEMENTSIZE_32BIT;
    if (!g_p.ib32) {
        SAY_ONCE("eidos360: GPU: 16-bit indices are not taken");
    }
}

void w2c_env_SDL_PushGPUVertexUniformData(struct w2c_env *e, u32 cmd, u32 slot, u32 data, u32 len)
{
    (void)e;
    (void)cmd;
    if (slot == 0 && len <= sizeof g_vu) {
        memcpy(g_vu, host_ptr(data, len), len);
        g_vu_n = len;
    }
}

void w2c_env_SDL_PushGPUFragmentUniformData(struct w2c_env *e, u32 cmd, u32 slot, u32 data, u32 len)
{
    (void)e;
    (void)cmd;
    if (slot == 0 && len <= sizeof g_fu) {
        memcpy(g_fu, host_ptr(data, len), len);
        g_fu_n = len;
    }
}

/* word i of a module cbuffer: a float, or an int read as its value */
static float uf(const u8 *u, u32 n, u32 i)
{
    union { u32 u; float f; } c;

    if (4u * i + 4u > n) {
        return 0.f;
    }
    memcpy(&c.u, u + 4u * i, 4);
    c.u = host_le32(c.u);
    return c.f;
}

static float ui(const u8 *u, u32 n, u32 i)
{
    u32 v;

    if (4u * i + 4u > n) {
        return 0.f;
    }
    memcpy(&v, u + 4u * i, 4);
    return (float)(int32_t)host_le32(v);
}

/* The module's cbuffer as the port's push block, into out (regs * 4 floats). */
static void pack_uniforms(const ShaderDef *d, const u8 *u, u32 n, float *out, XTex *const *slots)
{
    const XTex *slot0 = slots != NULL ? slots[0] : NULL;
    u32 i, regs = (u32)d->push_regs;

    memset(out, 0, regs * 16u);
    switch (d->pack) {
    case PK_ROW1_INT:
        for (i = 0; i < regs * 4u; i++) {
            out[i] = i / 4u == 1u ? ui(u, n, i) : uf(u, n, i);
        }
        break;
    case PK_G3D:
        /* module rows: a, b, wrap, c, d (ints), e, toon[32], sfog, cap, capmap;
         * the port's: a, b, wrap, c, d, e, sfog, cap, capmap, tsz, toon[32] */
        for (i = 0; i < 20u; i++) {
            out[i] = ui(u, n, i);
        }
        for (i = 20u; i < 24u; i++) {
            out[i] = uf(u, n, i);
        }
        for (i = 0; i < 12u; i++) {
            out[24u + i] = uf(u, n, 38u * 4u + i);
        }
        out[36] = slot0 != NULL ? (float)slot0->w : 1.f;
        out[37] = slot0 != NULL ? (float)slot0->h : 1.f;
        for (i = 0; i < 128u; i++) {
            out[40u + i] = uf(u, n, 24u + i);
        }
        break;
    case PK_WORLD:
        /* dsr, sz2, m (ints), m2 (ints), bd, sent; then the sizes of
         * behind (slot 1) and side (slot 5), which the HLSL asked of them */
        for (i = 0; i < 24u; i++) {
            out[i] = (i / 4u == 2u || i / 4u == 3u) ? ui(u, n, i) : uf(u, n, i);
        }
        out[24] = slots[1] != NULL ? (float)slots[1]->w : 256.f;
        out[25] = slots[1] != NULL ? (float)slots[1]->h : 192.f;
        out[26] = slots[5] != NULL ? (float)slots[5]->w : 256.f;
        out[27] = slots[5] != NULL ? (float)slots[5]->h : 192.f;
        break;
    case PK_EDGE:
    case PK_FOG:
        /* edge: p0 (ints), p1, edge[8]; fog: fogc, p0, clearc, table[32]
         * (floats); then the frame's size, which the HLSL asked of slot 0 */
        for (i = 0; i < (regs - 1u) * 4u; i++) {
            out[i] = d->pack == PK_EDGE && i < 4u ? ui(u, n, i) : uf(u, n, i);
        }
        out[(regs - 1u) * 4u] = slot0 != NULL ? (float)slot0->w : 256.f;
        out[(regs - 1u) * 4u + 1u] = slot0 != NULL ? (float)slot0->h : 192.f;
        break;
    default:
        for (i = 0; i < regs * 4u; i++) {
            out[i] = uf(u, n, i);
        }
        break;
    }
}

/* What the last draw set, so a draw sends the GPU only what changed: constants written between two draws make the
 * second wait for the first (xsdk docs/HARDWARE.md, "Constants between draws"), and a part of a draw costs the CPU
 * 25 to 50 ns a word.  It holds while the shaders stay set: a pipeline change, a pass's start, a clear, a copy or
 * a resolve (g_p.shaders_set = 0) sends everything again. */
static struct {
    float vc[256 * 4], fc[256 * 4], blendc[4], base;
    u32 vn, fn;             /* floats held in vc and fc */
    int has_base, has_blendc, has_ds;
    u32 stencil_ref;
    const void *tex[8], *smp[8];
} g_set;

static int prepare(u32 first_vertex)
{
    XPipe *p = g_p.pipe;
    float c[256 * 4];
    XsdkDepthStencilState ds;
    int all = 0;
    u32 i;

    if (!g_p.ok || p == NULL || !p->ok) {
        return -1;
    }
    if (!g_p.shaders_set) {
        /* (again after a pipeline change, a pass's start or a resolve) */
        xsdk_gpu_set_shaders(&p->vs, &p->ps);
        xsdk_built_shader_set_literals(p->vdef->built);
        xsdk_built_shader_set_literals(p->fdef->built);
        g_p.shaders_set = 1;
        all = 1;
        memset(&g_set, 0, sizeof g_set);
    }
    if (p->vdef->push_regs > 0) {
        const u32 n = (u32)p->vdef->push_regs * 4u;

        pack_uniforms(p->vdef, g_vu, g_vu_n, c, NULL);
        if (g_set.vn != n || memcmp(g_set.vc, c, n * sizeof(float)) != 0) {
            xsdk_gpu_set_vertex_constants((u32)p->vdef->push, c, (u32)p->vdef->push_regs);
            memcpy(g_set.vc, c, n * sizeof(float));
            g_set.vn = n;
        }
    }
    if (p->vdef->vertex_base >= 0) {
        float b = (float)first_vertex;
        const float base[4] = { b, b, b, b };

        if (!g_set.has_base || g_set.base != b) {
            xsdk_gpu_set_vertex_constants((u32)p->vdef->vertex_base, base, 1);
            g_set.has_base = 1;
            g_set.base = b;
        }
    }
    if (p->fdef->push_regs > 0) {
        const u32 n = (u32)p->fdef->push_regs * 4u;

        pack_uniforms(p->fdef, g_fu, g_fu_n, c, g_p.tex);
        if (p->fdef->built == &present_frag) {
            /* a screen picture's size and the size it is shown at: a picture
             * shown smaller than it is drawn loses rows (logged at a change) */
            static float last[4];
            static int said;

            if (said < 12 && memcmp(last, c, sizeof last) != 0) {
                memcpy(last, c, sizeof last);
                said++;
                xsdk_log_write("eidos360: GPU: a %.0fx%.0f picture shown at %.0fx%.0f", c[0], c[1], c[2], c[3]);
            }
        }
        if (g_set.fn != n || memcmp(g_set.fc, c, n * sizeof(float)) != 0) {
            xsdk_gpu_set_pixel_constants((u32)p->fdef->push, c, (u32)p->fdef->push_regs);
            memcpy(g_set.fc, c, n * sizeof(float));
            g_set.fn = n;
        }
    }
    if (all) {
        /* (the pipeline's own, and the pass's count of targets) */
        xsdk_gpu_set_blends(p->blend, p->ntargets < g_p.n ? p->ntargets : g_p.n);
        xsdk_gpu_set_raster(&p->raster);
    }
    if (p->uses_constant && (!g_set.has_blendc || memcmp(g_set.blendc, g_p.blendc, sizeof g_set.blendc) != 0)) {
        xsdk_gpu_set_blend_constants(g_p.blendc);
        memcpy(g_set.blendc, g_p.blendc, sizeof g_set.blendc);
        g_set.has_blendc = 1;
    }
    if (p->has_ds && g_p.ds != NULL) {
        if (g_set.has_ds != 1 || g_set.stencil_ref != g_p.stencil_ref) {
            XsdkDepthStencil d = p->ds;

            d.stencil_reference = (u8)g_p.stencil_ref;
            d.back.reference = (u8)g_p.stencil_ref;
            xsdk_gpu_depth_stencil_state(&ds, &d);
            xsdk_gpu_set_depth_stencil(&ds);
            g_set.has_ds = 1;
            g_set.stencil_ref = g_p.stencil_ref;
        }
    } else if (g_set.has_ds != 2) {
        xsdk_gpu_set_depth_stencil(&g_nodepth);
        g_set.has_ds = 2;
    }
    for (i = 0; i < 8; i++) {
        XTex *t = g_p.tex[i];
        const XsdkSamplerState *smp;

        if (t == NULL || t->depth || t->swap) {
            continue;
        }
        smp = g_p.smp[i] != NULL ? &g_p.smp[i]->state : &g_point;
        if (g_set.tex[i] != (const void *)&t->copy[t->cur] || g_set.smp[i] != (const void *)smp) {
            xsdk_gpu_set_texture(i, &t->copy[t->cur], smp);
            g_set.tex[i] = &t->copy[t->cur];
            g_set.smp[i] = smp;
        }
        t->used[t->cur] = g_serial;
    }
    return 0;
}

/* The canvas pass already holds the scene in eDRAM. One indexed draw adds
 * all clipped rectangles in painter's order, with no intermediate resolve. */
enum { MENU_BLOCKS = 3, MENU_BYTES = MENU_CAPACITY * 4 * 8 };
static struct {
    XsdkShader vs, ps;
    XsdkBlendState blend;
    volatile void *memory;
    u32 address, used[MENU_BLOCKS];
    int ready, current;
} menu;

u32 w2c_env_EidosMenuReady(struct w2c_env *e)
{
    static const XsdkVertexElement layout[] = {
        { .usage = XSDK_USAGE_POSITION, .format = XSDK_VERTEX_USHORT2 },
        { .usage = XSDK_USAGE_COLOR, .format = XSDK_VERTEX_UBYTE4N, .offset_bytes = 4 },
    };
    const XsdkBlend blend = {
        .color_source = XSDK_BLEND_SRC_ALPHA, .color_dest = XSDK_BLEND_ONE_MINUS_SRC_ALPHA,
        .color_op = XSDK_BLEND_OP_ADD, .alpha_source = XSDK_BLEND_ONE,
        .alpha_dest = XSDK_BLEND_ONE_MINUS_SRC_ALPHA, .alpha_op = XSDK_BLEND_OP_ADD,
        .write_mask = XSDK_WRITE_ALL
    };
    const u32 index_bytes = MENU_CHUNK * 6 * sizeof(uint16_t);
    volatile uint16_t *indices;
    (void)e;
    if (g_ready <= 0) return 0;
    if (menu.ready) return menu.ready > 0;
    menu.ready = -1;
    if (load(&menu.vs, &menu_vert)) return 0;
    if (load(&menu.ps, &menu_frag)) {
        xsdk_shader_free(&menu.vs);
        return 0;
    }
    if (NT_SUCCESS(xsdk_shader_set_vertex_layout(&menu.vs, layout, 2, (const u32[]){8})))
        menu.memory = xsdk_gpu_alloc(MENU_BLOCKS * MENU_BYTES + index_bytes);
    if (!menu.memory) {
        xsdk_shader_free(&menu.vs);
        xsdk_shader_free(&menu.ps);
        xsdk_log_write("eidos360: GPU menu unavailable, using CPU canvas");
        return 0;
    }
    menu.address = xsdk_gpu_address(menu.memory);
    indices = (volatile uint16_t *)((volatile u8 *)menu.memory + MENU_BLOCKS * MENU_BYTES);
    for (u32 i = 0; i < MENU_CHUNK; ++i) {
        const u32 v = i * 4;
        *indices++ = v; *indices++ = v + 1; *indices++ = v + 2;
        *indices++ = v + 2; *indices++ = v + 1; *indices++ = v + 3;
    }
    xsdk_gpu_invalidate(menu.address + MENU_BLOCKS * MENU_BYTES, index_bytes);
    xsdk_gpu_blend_state(&menu.blend, &blend);
    menu.ready = 1;
    xsdk_log_write("eidos360: GPU menu batch ready");
    return 1;
}

void w2c_env_EidosMenuDraw(struct w2c_env *e, u32 ptr, u32 count, u32 rect, u32 w, u32 h)
{
    (void)e;
    if (!g_p.ok || menu.ready != 1 || count == 0 || count > MENU_CAPACITY || !w || !h) return;
    const float transform[4] = {
        2.f * (int32_t)host_ld32(rect + 8) / ((float)g_p.w * w),
        -2.f * (int32_t)host_ld32(rect + 12) / ((float)g_p.h * h),
        2.f * (int32_t)host_ld32(rect) / g_p.w - 1.f,
        1.f - 2.f * (int32_t)host_ld32(rect + 4) / g_p.h
    };
    const u8 *in = host_ptr(ptr, count * 12);
    int block = writable_copy(menu.used, MENU_BLOCKS, menu.current);
    u32 address = menu.address + block * MENU_BYTES;
    volatile u32 *out = (volatile u32 *)((volatile u8 *)menu.memory + block * MENU_BYTES);
    for (u32 i = 0; i < count; ++i, in += 12) {
        u32 a, b, color;
        memcpy(&a, in, 4);
        memcpy(&b, in + 4, 4);
        memcpy(&color, in + 8, 4);
        a = host_le32(a);
        b = host_le32(b);
        /* RGBA in a little-endian word is already ABGR on PowerPC,
         * which is exactly the word Xenos fetches as UBYTE4N. */
        *out++ = a; *out++ = color;
        *out++ = (b & 65535u) | (a & 0xffff0000u); *out++ = color;
        *out++ = (a & 65535u) | (b & 0xffff0000u); *out++ = color;
        *out++ = b; *out++ = color;
    }
    xsdk_gpu_invalidate(address, count * 32);
    xsdk_gpu_set_shaders(&menu.vs, &menu.ps);
    xsdk_built_shader_set_literals(&menu_vert);
    xsdk_built_shader_set_literals(&menu_frag);
    xsdk_gpu_set_vertex_constants(MENU_VERT_PUSH, transform, MENU_VERT_PUSH_REGISTERS);
    xsdk_gpu_set_blend(&menu.blend);
    xsdk_gpu_set_depth_stencil(&g_nodepth);
    xsdk_gpu_set_raster(&g_noraster);
    /* The packet holds at most 65535 indices. Reuse the same index block. */
    for (u32 first = 0; first < count; first += MENU_CHUNK) {
        u32 n = count - first > MENU_CHUNK ? MENU_CHUNK : count - first;
        xsdk_gpu_set_vertices(0, address + first * 32, n * 32);
        xsdk_gpu_draw_indexed(XSDK_PRIMITIVE_TRIANGLE_LIST, menu.address + MENU_BLOCKS * MENU_BYTES, n * 6, false);
        g_st.draws++;
    }
    menu.used[block] = g_serial;
    menu.current = block;
    g_p.shaders_set = 0;
    g_st.menu_batches++;
    g_st.menu_rects += count;
}

void w2c_env_SDL_DrawGPUPrimitives(struct w2c_env *e, u32 pass, u32 nv, u32 ni, u32 fv, u32 fi)
{
    XPipe *p = g_p.pipe;

    (void)e;
    (void)pass;
    (void)ni;
    (void)fi;
    if (nv == 0 || prepare(p != NULL && !p->has_vb ? fv : 0) != 0) {
        return;
    }
    if (p->has_vb) {
        XBuf *b = g_p.vb;
        u32 at = g_p.vb_offset + fv * p->pitch;

        if (b == NULL || at >= b->size) {
            return;
        }
        xsdk_gpu_set_vertices(0, b->addr[b->cur] + at, b->size - at);
        b->used[b->cur] = g_serial;
    }
    xsdk_gpu_draw(p->prim, nv);
    g_st.draws++;
}

void w2c_env_SDL_DrawGPUIndexedPrimitives(struct w2c_env *e, u32 pass, u32 n, u32 ni, u32 fi, u32 vo, u32 finst)
{
    XPipe *p = g_p.pipe;
    XBuf *b = g_p.vb, *ib = g_p.ib;
    u32 at;

    (void)e;
    (void)pass;
    (void)ni;
    (void)finst;
    if (n == 0 || !g_p.ib32 || ib == NULL || b == NULL || prepare(0) != 0 || !p->has_vb) {
        return;
    }
    at = g_p.vb_offset + vo * p->pitch;
    if (at >= b->size || g_p.ib_offset + (fi + n) * 4u > ib->size) {
        return;
    }
    xsdk_gpu_set_vertices(0, b->addr[b->cur] + at, b->size - at);
    b->used[b->cur] = g_serial;
    ib->used[ib->cur] = g_serial;
    xsdk_gpu_draw_indexed(p->prim, ib->addr[ib->cur] + g_p.ib_offset + fi * 4u, n, true);
    g_st.draws++;
}

void w2c_env_SDL_SetGPUStencilReference(struct w2c_env *e, u32 pass, u32 ref)
{
    (void)e;
    (void)pass;
    g_p.stencil_ref = ref & 0xFFu;
}

void w2c_env_SDL_SetGPUViewport(struct w2c_env *e, u32 pass, u32 v)
{
    (void)e;
    (void)pass;
    if (g_p.ok) {
        set_viewport(FF(v, SDL_GPUViewport, x), FF(v, SDL_GPUViewport, y), FF(v, SDL_GPUViewport, w),
                              FF(v, SDL_GPUViewport, h), FF(v, SDL_GPUViewport, min_depth),
                              FF(v, SDL_GPUViewport, max_depth));
    }
}

void w2c_env_SDL_SetGPUBlendConstants(struct w2c_env *e, u32 pass, u32 color)
{
    (void)e;
    (void)pass;
    g_p.blendc[0] = FF(color, SDL_FColor, r);
    g_p.blendc[1] = FF(color, SDL_FColor, g);
    g_p.blendc[2] = FF(color, SDL_FColor, b);
    g_p.blendc[3] = FF(color, SDL_FColor, a);
}

/* ------------------------------------------------------------------ */
/* Blits, and the TV's frame                                           */
/* ------------------------------------------------------------------ */

void w2c_env_SDL_BlitGPUTexture(struct w2c_env *e, u32 cmd, u32 info)
{
    const u32 sa = info + (u32)offsetof(WBlitInfo, source), da = info + (u32)offsetof(WBlitInfo, destination);
    XTex *s = (XTex *)H(F32(sa, WBlitRegion, texture)), *d = (XTex *)H(F32(da, WBlitRegion, texture));
    float uv[4], dx0, dy0, dx1, dy1;
    const XsdkSamplerState *smp;

    (void)e;
    (void)cmd;
    if (s == NULL || d == NULL || s->depth || d->depth || s->swap) {
        return;
    }
    uv[0] = (float)F32(sa, WBlitRegion, x) / (float)s->w;
    uv[1] = (float)F32(sa, WBlitRegion, y) / (float)s->h;
    uv[2] = (float)(F32(sa, WBlitRegion, x) + F32(sa, WBlitRegion, w)) / (float)s->w;
    uv[3] = (float)(F32(sa, WBlitRegion, y) + F32(sa, WBlitRegion, h)) / (float)s->h;
    dx0 = (float)F32(da, WBlitRegion, x);
    dy0 = (float)F32(da, WBlitRegion, y);
    dx1 = dx0 + (float)F32(da, WBlitRegion, w);
    dy1 = dy0 + (float)F32(da, WBlitRegion, h);
    smp = F32(info, WBlitInfo, filter) == SDL_GPU_FILTER_LINEAR ? &g_linear : &g_point;
    s->used[s->cur] = g_serial;
    if (d->swap) {
        /* the frame: into eDRAM, then into the next front buffer */
        uint32_t address;
        const uint64_t begin = SDL_GetPerformanceCounter();
        NTSTATUS st = xsdk_present_begin(&address, 5000);
        const uint64_t acquired = SDL_GetPerformanceCounter();

        if (!NT_SUCCESS(st)) {
            SAY_ONCE("eidos360: xsdk_present_begin failed: 0x%08X", (unsigned)st);
            return;
        }
        xsdk_gpu_set_target(g_frame_w, g_frame_h);
        set_viewport(0.f, 0.f, (float)g_frame_w, (float)g_frame_h, 0.f, 1.f);
        if (dx0 > 0.f || dy0 > 0.f || dx1 < (float)g_frame_w || dy1 < (float)g_frame_h) {
            /* eDRAM holds the last pass's pixels (no resolve clears): black where the picture is not */
            static const float black[3][4] = { { 0.f, 0.f, 0.f, 1.f } };
            static const int write[3] = { 1, 0, 0 };

            fullscreen_clear(black, 0.f, 0, 0, write, 1);
        }
        /* Resolves preserve tile zero (set_resolve_clears(false, false)).
         * For a full-size scene already there, present those pixels directly.
         * Scaled, cropped, tiled or previously replaced images need the blit. */
        if (g_edram.tex == s && g_edram.copy == s->cur && s->target_format == XSDK_TARGET_8_8_8_8 &&
            g_edram.w == g_frame_w && g_edram.h == g_frame_h && s->w == g_frame_w && s->h == g_frame_h &&
            dx0 == 0 && dy0 == 0 && dx1 == g_frame_w && dy1 == g_frame_h &&
            uv[0] == 0 && uv[1] == 0 && uv[2] == 1 && uv[3] == 1) {
            g_st.direct++;
        } else {
            copy_quad(&s->copy[s->cur], smp, uv, dx0, dy0, dx1, dy1, g_frame_w, g_frame_h);
        }
        xsdk_gpu_resolve(address, g_frame_w, g_frame_h, 0xFF000000u);
        const uint64_t resolved = SDL_GetPerformanceCounter();
        xsdk_present_end();
        host_xsdk_frame_presented(begin, acquired, resolved);
        g_edram.tex = NULL;
        return;
    }
    {
        static const float zero[4] = { 0.f, 0.f, 0.f, 0.f };
        XsdkColorTarget ct = { d->target_format, 0 };

        if (xsdk_gpu_color_target_tiles(d->w, d->h, ct.format) + xsdk_gpu_target_tiles(d->w, d->h) >
            XSDK_EDRAM_TILES) {
            SAY_ONCE("eidos360: GPU: a %ux%u blit is past eDRAM", (unsigned)d->w, (unsigned)d->h);
            return;
        }
        xsdk_gpu_set_targets(d->w, d->h, &ct, 1, xsdk_gpu_color_target_tiles(d->w, d->h, ct.format));
        set_viewport(0.f, 0.f, (float)d->w, (float)d->h, 0.f, 1.f);
        xsdk_gpu_set_scissor(0, 0, d->w, d->h);
        if (F32(info, WBlitInfo, load_op) == SDL_GPU_LOADOP_LOAD &&
            (dx0 > 0.f || dy0 > 0.f || dx1 < (float)d->w || dy1 < (float)d->h)) {
            copy_quad(&d->copy[d->cur], &g_point, k_whole, 0.f, 0.f, (float)d->w, (float)d->h, d->w, d->h);
        }
        copy_quad(&s->copy[s->cur], smp, uv, dx0, dy0, dx1, dy1, d->w, d->h);
        xsdk_gpu_resolve_target(0, &d->copy[d->cur], zero);
        d->used[d->cur] = g_serial;
        g_edram.tex = d;
        g_edram.copy = d->cur;
        g_edram.w = d->w;
        g_edram.h = d->h;
    }
}
