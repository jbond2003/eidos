/*
 * host/sdl.c -- the module's SDL3 imports (host/), answered with this
 * program's SDL3.
 *
 * The module calls SDL as it does on every other build (engine/platform/);
 * what it gets here is the same call, with three translations:
 *
 *   addresses   a pointer the module passes is an offset into its memory
 *               (host_ptr); a string or an array SDL hands back is copied
 *               into a block of module memory the module's own malloc made
 *   handles     SDL's objects (a window, a texture, a gamepad, a surface,
 *               the audio stream, the GL context) are this program's
 *               pointers, which do not fit the module's 32 bits: the module
 *               holds a small number for each (handle_of / handle_ptr)
 *   events      SDL_Event is the same bytes on both sides except where an
 *               event carries a string (text input, a dropped file): that
 *               string is copied into module memory and the pointer, which
 *               sits at a different offset with 4-byte pointers, written
 *               where the module's SDL_Event has it
 *
 * The module's SDL structs are laid out as wasm32 lays them out
 * (engine/platform/ keeps the natural layout, sdk/wasm_layout.h): every one
 * used here is plain numbers but SDL_Event's string members.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#define SDL_MAIN_HANDLED   /* main() is host/main.c's */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "host.h"

/* ------------------------------------------------------------------ */
/* Handles                                                             */
/* ------------------------------------------------------------------ */

#define HANDLES_MAX 4096

static void *g_handle[HANDLES_MAX];

static u32 handle_of(void *p)
{
    u32 i, free_at = 0;

    if (p == NULL) {
        return 0;
    }
    for (i = 1; i < HANDLES_MAX; i++) {
        if (g_handle[i] == p) {
            return i;
        }
        if (g_handle[i] == NULL && free_at == 0) {
            free_at = i;
        }
    }
    if (free_at == 0) {
        fprintf(stderr, "eidos: out of SDL handles\n");
        abort();
    }
    g_handle[free_at] = p;
    return free_at;
}

static void *handle_ptr(u32 h)
{
    return h > 0 && h < HANDLES_MAX ? g_handle[h] : NULL;
}

static void handle_drop(u32 h)
{
    if (h > 0 && h < HANDLES_MAX) {
        g_handle[h] = NULL;
    }
}

/* The same table for the GPU imports (host/sdl_gpu.c): one handle space,
 * so a window made here is the window SDL's GPU claims there. */
u32 host_handle_of(void *p) { return handle_of(p); }
void *host_handle_ptr(u32 h) { return handle_ptr(h); }
void host_handle_drop(u32 h) { handle_drop(h); }

/* ------------------------------------------------------------------ */
/* Module memory                                                       */
/* ------------------------------------------------------------------ */

static void *M(u32 addr) { return addr == 0 ? NULL : host_ptr(addr, 0); }

/* A string for the module: copied into a block of its memory kept for
 * `slot` (one per kind of answer, so an answer stays valid until the same
 * kind is asked again, as SDL's own do). */
#define SLOTS 32
static u32 g_slot_addr[SLOTS];
static u32 g_slot_size[SLOTS];

static u32 to_module(int slot, const void *data, size_t n)
{
    if (data == NULL) {
        return 0;
    }
    if (g_slot_size[slot] < n) {
        if (g_slot_addr[slot] != 0) {
            host_free(g_slot_addr[slot]);
        }
        g_slot_size[slot] = (u32)(n < 256 ? 256 : n);
        g_slot_addr[slot] = host_malloc(g_slot_size[slot]);
        if (g_slot_addr[slot] == 0) {
            g_slot_size[slot] = 0;
            return 0;
        }
    }
    memcpy(host_ptr(g_slot_addr[slot], (u32)n), data, n);
    return g_slot_addr[slot];
}

static u32 str_to_module(int slot, const char *s)
{
    return s == NULL ? 0 : to_module(slot, s, strlen(s) + 1);
}

/* Interned strings that SDL keeps for good (a key's name, a pad button's
 * name): copied once each, so any number of them stay valid together. */
static u32 str_interned(const char *s)
{
    static const char *key[512];
    static u32 val[512];
    int i;

    if (s == NULL) {
        return 0;
    }
    for (i = 0; i < 512 && key[i] != NULL; i++) {
        if (key[i] == s) {
            return val[i];
        }
    }
    if (i == 512) {
        return str_to_module(31, s);
    }
    val[i] = host_malloc((u32)strlen(s) + 1);
    if (val[i] != 0) {
        memcpy(host_ptr(val[i], 0), s, strlen(s) + 1);
        key[i] = s;
    }
    return val[i];
}

enum { S_ERROR, S_DRIVER, S_RENDERER, S_KEYS, S_TEXT, S_DROP, S_DROP2, S_MODE };

/* Numbers and small structs in module memory: little-endian there on every
 * host (host.h), so each goes through a copy in the host's own order. */
static void out_int(u32 addr, int v)
{
    if (addr != 0) {
        host_st32(addr, (u32)v);
    }
}

static void out_float(u32 addr, float v)
{
    if (addr != 0) {
        host_stf(addr, v);
    }
}

static const SDL_Rect *in_rect(u32 addr, SDL_Rect *r)
{
    if (addr == 0) {
        return NULL;
    }
    r->x = (int)host_ld32(addr);
    r->y = (int)host_ld32(addr + 4);
    r->w = (int)host_ld32(addr + 8);
    r->h = (int)host_ld32(addr + 12);
    return r;
}

static void out_rect(u32 addr, const SDL_Rect *r)
{
    if (addr != 0) {
        host_st32(addr, (u32)r->x);
        host_st32(addr + 4, (u32)r->y);
        host_st32(addr + 8, (u32)r->w);
        host_st32(addr + 12, (u32)r->h);
    }
}

static const SDL_FRect *in_frect(u32 addr, SDL_FRect *r)
{
    if (addr == 0) {
        return NULL;
    }
    r->x = host_ldf(addr);
    r->y = host_ldf(addr + 4);
    r->w = host_ldf(addr + 8);
    r->h = host_ldf(addr + 12);
    return r;
}

/* A packed pixel format names its channels by bit position in a number, so
 * module pixels (little-endian numbers) are the byte-swapped format on a
 * big-endian host.  Byte-order formats (RGB24) are the same on both. */
static SDL_PixelFormat host_pixfmt(u32 fmt)
{
#if HOST_BIG_ENDIAN
    switch ((SDL_PixelFormat)fmt) {
    case SDL_PIXELFORMAT_ABGR8888: return SDL_PIXELFORMAT_RGBA8888;
    case SDL_PIXELFORMAT_ARGB8888: return SDL_PIXELFORMAT_BGRA8888;
    case SDL_PIXELFORMAT_XBGR8888: return SDL_PIXELFORMAT_RGBX8888;
    case SDL_PIXELFORMAT_XRGB8888: return SDL_PIXELFORMAT_BGRX8888;
    case SDL_PIXELFORMAT_RGBA8888: return SDL_PIXELFORMAT_ABGR8888;
    case SDL_PIXELFORMAT_BGRA8888: return SDL_PIXELFORMAT_ARGB8888;
    default: break;
    }
#endif
    return (SDL_PixelFormat)fmt;
}

/* ------------------------------------------------------------------ */
/* Init, hints, time                                                   */
/* ------------------------------------------------------------------ */

u32 w2c_env_SDL_Init(struct w2c_env *e, u32 flags) { (void)e; return SDL_Init(flags); }
u32 w2c_env_SDL_InitSubSystem(struct w2c_env *e, u32 flags) { (void)e; return SDL_InitSubSystem(flags); }
void w2c_env_SDL_QuitSubSystem(struct w2c_env *e, u32 flags) { (void)e; SDL_QuitSubSystem(flags); }
u32 w2c_env_SDL_WasInit(struct w2c_env *e, u32 flags) { (void)e; return SDL_WasInit(flags); }
void w2c_env_SDL_Quit(struct w2c_env *e) { (void)e; SDL_Quit(); }
void w2c_env_SDL_SetMainReady(struct w2c_env *e) { (void)e; SDL_SetMainReady(); }

u32 w2c_env_SDL_SetHint(struct w2c_env *e, u32 name, u32 value)
{
    (void)e;
    return SDL_SetHint((const char *)M(name), (const char *)M(value));
}

u32 w2c_env_SDL_GetError(struct w2c_env *e)
{
    (void)e;
    return str_to_module(S_ERROR, SDL_GetError());
}

u64 w2c_env_SDL_GetTicks(struct w2c_env *e) { (void)e; return SDL_GetTicks(); }
u64 w2c_env_SDL_GetPerformanceCounter(struct w2c_env *e) { (void)e; return SDL_GetPerformanceCounter(); }
u64 w2c_env_SDL_GetPerformanceFrequency(struct w2c_env *e) { (void)e; return SDL_GetPerformanceFrequency(); }
void w2c_env_SDL_Delay(struct w2c_env *e, u32 ms) { (void)e; SDL_Delay(ms); }
u64 w2c_env_SDL_GetCurrentThreadID(struct w2c_env *e) { (void)e; return 1; }   /* one thread */

u32 w2c_env_SDL_SetAtomicInt(struct w2c_env *e, u32 a, u32 v)
{
    u32 old;

    (void)e;
    old = host_ld32(a);
    host_st32(a, v);                    /* the fibers take turns: no race */
    return old;
}

u32 w2c_env_SDL_GetAtomicInt(struct w2c_env *e, u32 a)
{
    u32 v;

    (void)e;
    v = host_ld32(a);
    return v;
}

u32 w2c_env_SDL_SetClipboardText(struct w2c_env *e, u32 text)
{
    (void)e;
    return SDL_SetClipboardText((const char *)M(text));
}

/* sdk/wasm_host.h's clipboard_get. */
u32 w2c_eidos_clipboard_get(struct w2c_eidos *e, u32 out, u32 n)
{
    char *text = SDL_GetClipboardText();
    size_t len;

    (void)e;
    if (text == NULL || n == 0) {
        SDL_free(text);
        return (u32)-1;
    }
    len = strlen(text);
    if (len == 0) {
        SDL_free(text);
        return (u32)-1;
    }
    if (len > n - 1) {
        len = n - 1;
    }
    memcpy(host_ptr(out, n), text, len);
    ((char *)host_ptr(out, n))[len] = '\0';
    SDL_free(text);
    return 0;
}

u32 w2c_env_SDL_GetCurrentVideoDriver(struct w2c_env *e)
{
    (void)e;
    return str_to_module(S_DRIVER, SDL_GetCurrentVideoDriver());
}

/* The benchmark's notes (engine/frame/prof.h): the system and its cores. */
u32 w2c_env_SDL_GetPlatform(struct w2c_env *e)
{
    (void)e;
    return str_interned(SDL_GetPlatform());
}

u32 w2c_env_SDL_GetNumLogicalCPUCores(struct w2c_env *e)
{
    (void)e;
    return (u32)SDL_GetNumLogicalCPUCores();
}

/* ------------------------------------------------------------------ */
/* Displays and windows                                                */
/* ------------------------------------------------------------------ */

u32 w2c_env_SDL_GetPrimaryDisplay(struct w2c_env *e) { (void)e; return SDL_GetPrimaryDisplay(); }

u32 w2c_env_SDL_GetDisplayUsableBounds(struct w2c_env *e, u32 id, u32 rect)
{
    SDL_Rect r = { 0, 0, 0, 0 };
    bool ok;

    (void)e;
    ok = SDL_GetDisplayUsableBounds(id, &r);
    out_rect(rect, &r);
    return ok;
}

u32 w2c_env_SDL_GetDisplayForWindow(struct w2c_env *e, u32 w)
{
    (void)e;
    return SDL_GetDisplayForWindow((SDL_Window *)handle_ptr(w));
}

/* SDL_DisplayMode as the wasm32 module lays it out: eight 4-byte fields
 * and the internal pointer, 4 bytes there. */
typedef struct {
    u32 displayID, format;
    int32_t w, h;
    float pixel_density, refresh_rate;
    int32_t refresh_rate_numerator, refresh_rate_denominator;
    u32 internal;
} WDisplayMode;
_Static_assert(sizeof(WDisplayMode) == 36, "wasm32 SDL_DisplayMode");

u32 w2c_env_SDL_GetCurrentDisplayMode(struct w2c_env *e, u32 id)
{
    const SDL_DisplayMode *m = SDL_GetCurrentDisplayMode(id);
    WDisplayMode w;

    (void)e;
    if (m == NULL) {
        return 0;
    }
    w.displayID = m->displayID;
    w.format = (u32)m->format;
    w.w = m->w;
    w.h = m->h;
    w.pixel_density = m->pixel_density;
    w.refresh_rate = m->refresh_rate;
    w.refresh_rate_numerator = m->refresh_rate_numerator;
    w.refresh_rate_denominator = m->refresh_rate_denominator;
    w.internal = 0;
    return to_module(S_MODE, &w, sizeof w);
}

u32 w2c_env_SDL_CreateWindow(struct w2c_env *e, u32 title, u32 w, u32 h, u64 flags)
{
    (void)e;
#if defined(__XSDK__)
    /* no OpenGL on the console: the module's OpenGL imports would stop the
     * game, so its OpenGL window is refused and it takes another path */
    if (flags & SDL_WINDOW_OPENGL) {
        return 0;
    }
#endif
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
    /* A phone has one screen-sized window (the setup window's too), with
     * the system's bars hidden rather than drawn over it. */
    flags |= SDL_WINDOW_FULLSCREEN;
#endif
#if defined(SDL_PLATFORM_ANDROID)
    /* The window's own framebuffer has no depth or stencil: the 3D draws
     * into targets of its own, and the window only gets flat quads with the
     * depth test off.  SDL's default 16-bit depth buffer was never cleared,
     * so a tiled GPU may load and store it at the screen's size. */
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
#endif
    return handle_of(SDL_CreateWindow((const char *)M(title), (int)w, (int)h, (SDL_WindowFlags)flags));
}

void w2c_env_SDL_DestroyWindow(struct w2c_env *e, u32 w)
{
    (void)e;
    SDL_DestroyWindow((SDL_Window *)handle_ptr(w));
    handle_drop(w);
}

u64 w2c_env_SDL_GetWindowFlags(struct w2c_env *e, u32 w)
{
    (void)e;
    return SDL_GetWindowFlags((SDL_Window *)handle_ptr(w));
}

u32 w2c_env_SDL_GetWindowSize(struct w2c_env *e, u32 w, u32 pw, u32 ph)
{
    int a = 0, b = 0;
    bool ok;

    (void)e;
    ok = SDL_GetWindowSize((SDL_Window *)handle_ptr(w), &a, &b);
    out_int(pw, a);
    out_int(ph, b);
    return ok;
}

u32 w2c_env_SDL_GetWindowSizeInPixels(struct w2c_env *e, u32 w, u32 pw, u32 ph)
{
    int a = 0, b = 0;
    bool ok;

    (void)e;
    ok = SDL_GetWindowSizeInPixels((SDL_Window *)handle_ptr(w), &a, &b);
    out_int(pw, a);
    out_int(ph, b);
    return ok;
}

u32 w2c_env_SDL_GetWindowSafeArea(struct w2c_env *e, u32 w, u32 rect)
{
    static SDL_Rect last;
    SDL_Rect area = { 0, 0, 0, 0 }, *r = &area;
    u32 rc;

    (void)e;
    rc = SDL_GetWindowSafeArea((SDL_Window *)handle_ptr(w), r);     /* four ints */
    out_rect(rect, r);
    if (rc && (r->x != last.x || r->y != last.y || r->w != last.w || r->h != last.h)) {
        last = *r;
        fprintf(stderr, "eidos: safe area now %d,%d %dx%d\n", r->x, r->y, r->w, r->h);
    }
    return rc;
}

u32 w2c_env_SDL_SetWindowSize(struct w2c_env *e, u32 w, u32 x, u32 y)
{
    (void)e;
    return SDL_SetWindowSize((SDL_Window *)handle_ptr(w), (int)x, (int)y);
}

u32 w2c_env_SDL_GetWindowPosition(struct w2c_env *e, u32 w, u32 px, u32 py)
{
    int a = 0, b = 0;
    bool ok;

    (void)e;
    ok = SDL_GetWindowPosition((SDL_Window *)handle_ptr(w), &a, &b);
    out_int(px, a);
    out_int(py, b);
    return ok;
}

u32 w2c_env_SDL_SetWindowPosition(struct w2c_env *e, u32 w, u32 x, u32 y)
{
    (void)e;
    return SDL_SetWindowPosition((SDL_Window *)handle_ptr(w), (int)x, (int)y);
}

u32 w2c_env_SDL_SetWindowFullscreen(struct w2c_env *e, u32 w, u32 on)
{
    (void)e;
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
    /* a phone's window stays fullscreen whatever the game's window mode
     * setting (a desktop's) asks: windowed, Android shows its status and
     * navigation bars over the game */
    on = 1;
#endif
    return SDL_SetWindowFullscreen((SDL_Window *)handle_ptr(w), on != 0);
}

u32 w2c_env_SDL_SetWindowFullscreenMode(struct w2c_env *e, u32 w, u32 mode)
{
    (void)e;
    /* only ever NULL (desktop fullscreen, engine/platform/platform.c) */
    (void)mode;
    return SDL_SetWindowFullscreenMode((SDL_Window *)handle_ptr(w), NULL);
}

u32 w2c_env_SDL_SetWindowBordered(struct w2c_env *e, u32 w, u32 on)
{
    (void)e;
    return SDL_SetWindowBordered((SDL_Window *)handle_ptr(w), on != 0);
}

u32 w2c_env_SDL_SetWindowIcon(struct w2c_env *e, u32 w, u32 surf)
{
    (void)e;
    return SDL_SetWindowIcon((SDL_Window *)handle_ptr(w), (SDL_Surface *)handle_ptr(surf));
}

u32 w2c_env_SDL_HideWindow(struct w2c_env *e, u32 w)
{
    (void)e;
    return SDL_HideWindow((SDL_Window *)handle_ptr(w));
}

u32 w2c_env_SDL_GetWindowProperties(struct w2c_env *e, u32 w)
{
    (void)e;
    return SDL_GetWindowProperties((SDL_Window *)handle_ptr(w));
}

u32 w2c_env_SDL_GetPointerProperty(struct w2c_env *e, u32 props, u32 name, u32 dflt)
{
    (void)e;
    (void)props;
    (void)name;
    return dflt;        /* a native window handle means nothing to the module */
}

u32 w2c_env_SDL_StartTextInput(struct w2c_env *e, u32 w)
{
    (void)e;
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
    /* The name entry's keyboard is the game's own, played by touch.  Text
     * input on a phone raises the system's keyboard over it (iOS for any
     * text input, whatever SDL's hints say), so it is only started with a
     * hardware keyboard to type on. */
    if (!SDL_HasKeyboard()) {
        return 1;
    }
#endif
    return SDL_StartTextInput((SDL_Window *)handle_ptr(w));
}

u32 w2c_env_SDL_StopTextInput(struct w2c_env *e, u32 w)
{
    (void)e;
    return SDL_StopTextInput((SDL_Window *)handle_ptr(w));
}

/* ------------------------------------------------------------------ */
/* Surfaces, the renderer, textures                                    */
/* ------------------------------------------------------------------ */

u32 w2c_env_SDL_CreateSurfaceFrom(struct w2c_env *e, u32 w, u32 h, u32 fmt, u32 pixels, u32 pitch)
{
    (void)e;
    /* the pixels stay in module memory, which never moves (host/CMakeLists.txt) */
    return handle_of(SDL_CreateSurfaceFrom((int)w, (int)h, host_pixfmt(fmt), M(pixels), (int)pitch));
}

void w2c_env_SDL_DestroySurface(struct w2c_env *e, u32 s)
{
    (void)e;
    SDL_DestroySurface((SDL_Surface *)handle_ptr(s));
    handle_drop(s);
}

u32 w2c_env_SDL_SaveBMP(struct w2c_env *e, u32 s, u32 path)
{
    (void)e;
    return SDL_SaveBMP((SDL_Surface *)handle_ptr(s), (const char *)M(path));
}

u32 w2c_env_SDL_CreateRenderer(struct w2c_env *e, u32 w, u32 name)
{
    (void)e;
    return handle_of(SDL_CreateRenderer((SDL_Window *)handle_ptr(w), (const char *)M(name)));
}

void w2c_env_SDL_DestroyRenderer(struct w2c_env *e, u32 r)
{
    (void)e;
    SDL_DestroyRenderer((SDL_Renderer *)handle_ptr(r));
    handle_drop(r);
}

u32 w2c_env_SDL_GetRendererName(struct w2c_env *e, u32 r)
{
    (void)e;
    return str_to_module(S_RENDERER, SDL_GetRendererName((SDL_Renderer *)handle_ptr(r)));
}

u32 w2c_env_SDL_GetCurrentRenderOutputSize(struct w2c_env *e, u32 r, u32 pw, u32 ph)
{
    int a = 0, b = 0;
    bool ok;

    (void)e;
    ok = SDL_GetCurrentRenderOutputSize((SDL_Renderer *)handle_ptr(r), &a, &b);
    out_int(pw, a);
    out_int(ph, b);
    return ok;
}

u32 w2c_env_SDL_SetRenderDrawColor(struct w2c_env *e, u32 r, u32 cr, u32 cg, u32 cb, u32 ca)
{
    (void)e;
    return SDL_SetRenderDrawColor((SDL_Renderer *)handle_ptr(r), (Uint8)cr, (Uint8)cg, (Uint8)cb, (Uint8)ca);
}

#if defined(__XSDK__)
#include "xsdk/xsdk_host.h"
/*
 * The Xbox 360 has no window on a screen, and SDL's software renderer is
 * too slow to stretch the screens there: the GPU draws the game's pictures
 * (host/xsdk/xsdk_video.c).  A texture the GPU path took has its GPU twin
 * here, by handle; clears, draws to the window and presents go to the GPU,
 * and SDL's own texture is never filled.  While a texture is the render
 * target, SDL draws as before (the game's prescale pass, which it skips on
 * a software renderer).
 */
static HostXsdkTexture *g_xtex[HANDLES_MAX];
static SDL_Renderer *g_xtarget_ren;

static HostXsdkTexture *xtex(u32 t)
{
    return t > 0 && t < HANDLES_MAX ? g_xtex[t] : NULL;
}

u32 w2c_env_SDL_RenderClear(struct w2c_env *e, u32 r)
{
    SDL_Renderer *ren = (SDL_Renderer *)handle_ptr(r);
    Uint8 cr = 0, cg = 0, cb = 0, ca = 255;

    (void)e;
    if (ren != NULL && ren == g_xtarget_ren) {
        return SDL_RenderClear(ren);
    }
    SDL_GetRenderDrawColor(ren, &cr, &cg, &cb, &ca);
    host_xsdk_clear(cr, cg, cb, ca);
    return 1;
}

u32 w2c_env_SDL_RenderPresent(struct w2c_env *e, u32 r)
{
    (void)e;
    (void)r;
    host_xsdk_present();
    return 1;
}

u32 w2c_env_SDL_SetRenderTarget(struct w2c_env *e, u32 r, u32 t)
{
    SDL_Renderer *ren = (SDL_Renderer *)handle_ptr(r);

    (void)e;
    g_xtarget_ren = t != 0 ? ren : NULL;
    return SDL_SetRenderTarget(ren, (SDL_Texture *)handle_ptr(t));
}

u32 w2c_env_SDL_RenderTexture(struct w2c_env *e, u32 r, u32 t, u32 src, u32 dst)
{
    SDL_Renderer *ren = (SDL_Renderer *)handle_ptr(r);
    HostXsdkTexture *x = xtex(t);
    SDL_FRect a, b;

    (void)e;
    if (x != NULL && ren != g_xtarget_ren) {
        int ow = 0, oh = 0;

        SDL_GetCurrentRenderOutputSize(ren, &ow, &oh);
        host_xsdk_draw(x, in_frect(src, &a), in_frect(dst, &b), ow, oh);
        return 1;
    }
    return SDL_RenderTexture(ren, (SDL_Texture *)handle_ptr(t), in_frect(src, &a), in_frect(dst, &b));
}

u32 w2c_env_SDL_CreateTexture(struct w2c_env *e, u32 r, u32 fmt, u32 access, u32 w, u32 h)
{
    u32 t;

    (void)e;
    t = handle_of(SDL_CreateTexture((SDL_Renderer *)handle_ptr(r), host_pixfmt(fmt),
                                    (SDL_TextureAccess)access, (int)w, (int)h));
    if (t != 0 && t < HANDLES_MAX && access != SDL_TEXTUREACCESS_TARGET) {
        host_xsdk_texture_destroy(g_xtex[t]);
        g_xtex[t] = host_xsdk_texture_create(fmt, (int)w, (int)h);
    }
    return t;
}

void w2c_env_SDL_DestroyTexture(struct w2c_env *e, u32 t)
{
    (void)e;
    if (xtex(t) != NULL) {
        host_xsdk_texture_destroy(g_xtex[t]);
        g_xtex[t] = NULL;
    }
    SDL_DestroyTexture((SDL_Texture *)handle_ptr(t));
    handle_drop(t);
}

u32 w2c_env_SDL_UpdateTexture(struct w2c_env *e, u32 t, u32 rect, u32 pixels, u32 pitch)
{
    HostXsdkTexture *x = xtex(t);
    SDL_Rect r;

    (void)e;
    if (x != NULL) {
        host_xsdk_texture_update(x, in_rect(rect, &r), M(pixels), (int)pitch);
        return 1;
    }
    return SDL_UpdateTexture((SDL_Texture *)handle_ptr(t), in_rect(rect, &r), M(pixels), (int)pitch);
}

u32 w2c_env_SDL_SetTextureScaleMode(struct w2c_env *e, u32 t, u32 mode)
{
    (void)e;
    host_xsdk_texture_scale(xtex(t), (int)mode);
    return SDL_SetTextureScaleMode((SDL_Texture *)handle_ptr(t), (SDL_ScaleMode)mode);
}
#else
u32 w2c_env_SDL_RenderClear(struct w2c_env *e, u32 r) { (void)e; return SDL_RenderClear((SDL_Renderer *)handle_ptr(r)); }
u32 w2c_env_SDL_RenderPresent(struct w2c_env *e, u32 r) { (void)e; return SDL_RenderPresent((SDL_Renderer *)handle_ptr(r)); }

u32 w2c_env_SDL_SetRenderTarget(struct w2c_env *e, u32 r, u32 t)
{
    (void)e;
    return SDL_SetRenderTarget((SDL_Renderer *)handle_ptr(r), (SDL_Texture *)handle_ptr(t));
}

u32 w2c_env_SDL_RenderTexture(struct w2c_env *e, u32 r, u32 t, u32 src, u32 dst)
{
    SDL_FRect a, b;

    (void)e;
    return SDL_RenderTexture((SDL_Renderer *)handle_ptr(r), (SDL_Texture *)handle_ptr(t),
                             in_frect(src, &a), in_frect(dst, &b));
}

u32 w2c_env_SDL_CreateTexture(struct w2c_env *e, u32 r, u32 fmt, u32 access, u32 w, u32 h)
{
    (void)e;
    if (getenv("EIDOS_HOST_TEXLOG") != NULL) {
        fprintf(stderr, "host: texture %ux%u format 0x%08X access %u\n", (unsigned)w, (unsigned)h,
                (unsigned)fmt, (unsigned)access);
    }
    return handle_of(SDL_CreateTexture((SDL_Renderer *)handle_ptr(r), host_pixfmt(fmt),
                                       (SDL_TextureAccess)access, (int)w, (int)h));
}

void w2c_env_SDL_DestroyTexture(struct w2c_env *e, u32 t)
{
    (void)e;
    SDL_DestroyTexture((SDL_Texture *)handle_ptr(t));
    handle_drop(t);
}

u32 w2c_env_SDL_UpdateTexture(struct w2c_env *e, u32 t, u32 rect, u32 pixels, u32 pitch)
{
    SDL_Rect r;

    (void)e;
    return SDL_UpdateTexture((SDL_Texture *)handle_ptr(t), in_rect(rect, &r), M(pixels), (int)pitch);
}

u32 w2c_env_SDL_SetTextureScaleMode(struct w2c_env *e, u32 t, u32 mode)
{
    (void)e;
    return SDL_SetTextureScaleMode((SDL_Texture *)handle_ptr(t), (SDL_ScaleMode)mode);
}
#endif

/* ------------------------------------------------------------------ */
/* OpenGL context                                                      */
/* ------------------------------------------------------------------ */

int host_gl_es;
int host_gl_es_version;
unsigned host_gl_window_fbo;

/* The module asks for OpenGL 3.3 core.  Android and iOS have OpenGL ES 3.0
 * instead, whose shading language and calls the OpenGL imports translate
 * to (tools/wasm_gl_imports.py). */
u32 w2c_env_SDL_GL_SetAttribute(struct w2c_env *e, u32 attr, u32 v)
{
    (void)e;
#if defined(HOST_GLES)
    switch ((SDL_GLAttr)attr) {
    case SDL_GL_CONTEXT_PROFILE_MASK: v = SDL_GL_CONTEXT_PROFILE_ES; break;
    case SDL_GL_CONTEXT_MAJOR_VERSION: v = 3; break;
    case SDL_GL_CONTEXT_MINOR_VERSION: v = 0; break;
    case SDL_GL_CONTEXT_FLAGS: v = 0; break;
    default: break;
    }
#endif
    return SDL_GL_SetAttribute((SDL_GLAttr)attr, (int)v);
}

/* The OpenGL driver on stderr, for reports of a slow game: Mesa's llvmpipe
 * and softpipe draw on the CPU. */
static void report_gl(void)
{
    typedef const unsigned char *(SDLCALL *GetString)(unsigned name);
    GetString get = (GetString)SDL_GL_GetProcAddress("glGetString");
    const char *r = get != NULL ? (const char *)get(0x1F01u) : NULL;   /* GL_RENDERER */
    const char *v = get != NULL ? (const char *)get(0x1F02u) : NULL;   /* GL_VERSION */

    fprintf(stderr, "eidos: OpenGL %s (%s)\n", r != NULL ? r : "?", v != NULL ? v : "?");
    host_gl_es = v != NULL && strncmp(v, "OpenGL ES", 9) == 0;
    if (host_gl_es) {
        int major = 0, minor = 0;

        /* "OpenGL ES 3.0 <vendor's own>" */
        if (sscanf(v + 9, " %d.%d", &major, &minor) == 2) {
            host_gl_es_version = major * 10 + minor;
        }
    }
    if (r != NULL && (strstr(r, "llvmpipe") != NULL || strstr(r, "softpipe") != NULL ||
                      strstr(r, "Software") != NULL)) {
        fprintf(stderr, "eidos: this OpenGL draws on the CPU, so the game runs slowly; "
                "install the graphics card's driver\n");
    }
}

u32 w2c_env_SDL_GL_CreateContext(struct w2c_env *e, u32 w)
{
    SDL_GLContext c;

    (void)e;
    c = SDL_GL_CreateContext((SDL_Window *)handle_ptr(w));
#if defined(HOST_GL_ES_FALLBACK)
    /* The Switch: Mesa's desktop OpenGL first (the shaders as they are, the
     * GPU 3D with its anti-aliasing), OpenGL ES 3.0 when that fails. */
    if (c == NULL) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
        c = SDL_GL_CreateContext((SDL_Window *)handle_ptr(w));
    }
#endif
    if (c != NULL) {
        SDL_Rect safe;
        int ww = 0, wh = 0;

        report_gl();
        if (SDL_GetWindowSafeArea((SDL_Window *)handle_ptr(w), &safe)
            && SDL_GetWindowSize((SDL_Window *)handle_ptr(w), &ww, &wh)
            && (safe.x != 0 || safe.y != 0 || safe.w != ww || safe.h != wh)) {
            fprintf(stderr, "eidos: window %dx%d, safe area %d,%d %dx%d\n",
                    ww, wh, safe.x, safe.y, safe.w, safe.h);
        }
#if defined(SDL_PLATFORM_IOS)
        host_gl_window_fbo = (unsigned)SDL_GetNumberProperty(
            SDL_GetWindowProperties((SDL_Window *)handle_ptr(w)),
            SDL_PROP_WINDOW_UIKIT_OPENGL_FRAMEBUFFER_NUMBER, 0);
#endif
    }
    return handle_of(c);
}

u32 w2c_env_SDL_GL_DestroyContext(struct w2c_env *e, u32 c)
{
    u32 rc;

    (void)e;
    rc = SDL_GL_DestroyContext((SDL_GLContext)handle_ptr(c));
    handle_drop(c);
    return rc;
}

u32 w2c_env_SDL_GL_MakeCurrent(struct w2c_env *e, u32 w, u32 c)
{
    (void)e;
    return SDL_GL_MakeCurrent((SDL_Window *)handle_ptr(w), (SDL_GLContext)handle_ptr(c));
}

u32 w2c_env_SDL_GL_SetSwapInterval(struct w2c_env *e, u32 n) { (void)e; return SDL_GL_SetSwapInterval((int)n); }
u32 w2c_env_SDL_GL_GetSwapInterval(struct w2c_env *e, u32 out)
{
    int n = 0;
    bool ok = SDL_GL_GetSwapInterval(&n);

    (void)e;
    out_int(out, n);
    return ok;
}
/* EIDOS_FPS: every 120 frames, the frames per second and how much of a
 * frame went to the game and its drawing calls (between swaps) and to the
 * swap itself (waiting for the GPU and the display). */
u32 w2c_env_SDL_GL_SwapWindow(struct w2c_env *e, u32 w)
{
    static int on = -1;
    static Uint64 last, work, swap, start;
    static int n;
    Uint64 t0, t1;
    u32 rc;

    (void)e;
    if (on < 0) {
        on = getenv("EIDOS_FPS") != NULL;
    }
    if (!on) {
        return SDL_GL_SwapWindow((SDL_Window *)handle_ptr(w));
    }
    t0 = SDL_GetTicksNS();
    if (last != 0) {
        work += t0 - last;
    } else {
        start = t0;
    }
    rc = SDL_GL_SwapWindow((SDL_Window *)handle_ptr(w));
    t1 = SDL_GetTicksNS();
    swap += t1 - t0;
    last = t1;
    if (++n == 120) {
        fprintf(stderr, "eidos: fps %.1f, per frame %.2f ms between swaps, %.2f ms in the swap\n",
                120.0 * 1e9 / (double)(t1 - start), (double)work / 120e6, (double)swap / 120e6);
        n = 0;
        work = swap = 0;
        start = t1;
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* Keyboard, mouse, gamepads                                           */
/* ------------------------------------------------------------------ */

u32 w2c_env_SDL_GetKeyboardState(struct w2c_env *e, u32 numkeys)
{
    int n = 0;
    const bool *k = SDL_GetKeyboardState(&n);

    (void)e;
    out_int(numkeys, n);
    return to_module(S_KEYS, k, (size_t)n * sizeof(bool));
}

u32 w2c_env_SDL_GetMouseState(struct w2c_env *e, u32 px, u32 py)
{
    float x = 0, y = 0;
    SDL_MouseButtonFlags b;

    (void)e;
    b = SDL_GetMouseState(&x, &y);
    out_float(px, x);
    out_float(py, y);
    return b;
}

u32 w2c_env_SDL_GetMouseFocus(struct w2c_env *e)
{
    (void)e;
    return handle_of(SDL_GetMouseFocus());
}

u32 w2c_env_SDL_GetScancodeName(struct w2c_env *e, u32 sc)
{
    (void)e;
    return str_interned(SDL_GetScancodeName((SDL_Scancode)sc));
}

u32 w2c_env_SDL_GetScancodeFromName(struct w2c_env *e, u32 name)
{
    (void)e;
    return SDL_GetScancodeFromName((const char *)M(name));
}

u32 w2c_env_SDL_IsGamepad(struct w2c_env *e, u32 id) { (void)e; return SDL_IsGamepad(id); }

u32 w2c_env_SDL_OpenGamepad(struct w2c_env *e, u32 id)
{
    (void)e;
    return handle_of(SDL_OpenGamepad(id));
}

void w2c_env_SDL_CloseGamepad(struct w2c_env *e, u32 g)
{
    (void)e;
    SDL_CloseGamepad((SDL_Gamepad *)handle_ptr(g));
    handle_drop(g);
}

u32 w2c_env_SDL_GetGamepadID(struct w2c_env *e, u32 g) { (void)e; return SDL_GetGamepadID((SDL_Gamepad *)handle_ptr(g)); }
u32 w2c_env_SDL_GetGamepadTypeForID(struct w2c_env *e, u32 id) { (void)e; return (u32)SDL_GetGamepadTypeForID(id); }

u32 w2c_env_SDL_GetGamepadButton(struct w2c_env *e, u32 g, u32 b)
{
    (void)e;
    return SDL_GetGamepadButton((SDL_Gamepad *)handle_ptr(g), (SDL_GamepadButton)b);
}

u32 w2c_env_SDL_GetGamepadAxis(struct w2c_env *e, u32 g, u32 a)
{
    (void)e;
    return (u32)(s32)SDL_GetGamepadAxis((SDL_Gamepad *)handle_ptr(g), (SDL_GamepadAxis)a);
}

u32 w2c_env_SDL_GetGamepadStringForButton(struct w2c_env *e, u32 b)
{
    (void)e;
    return str_interned(SDL_GetGamepadStringForButton((SDL_GamepadButton)b));
}

u32 w2c_env_SDL_GetGamepadStringForAxis(struct w2c_env *e, u32 a)
{
    (void)e;
    return str_interned(SDL_GetGamepadStringForAxis((SDL_GamepadAxis)a));
}

u32 w2c_env_SDL_GetGamepadButtonFromString(struct w2c_env *e, u32 s)
{
    (void)e;
    return (u32)SDL_GetGamepadButtonFromString((const char *)M(s));
}

u32 w2c_env_SDL_GetGamepadAxisFromString(struct w2c_env *e, u32 s)
{
    (void)e;
    return (u32)SDL_GetGamepadAxisFromString((const char *)M(s));
}

/* ------------------------------------------------------------------ */
/* Events                                                              */
/* ------------------------------------------------------------------ */

/* The module's SDL_Event: the same bytes, but a string member sits where
 * a 4-byte pointer puts it (SDL_TextInputEvent: windowID at 16, text at
 * 20; SDL_DropEvent: windowID 16, x 20, y 24, source 28, data 32). */
#if HOST_BIG_ENDIAN
/* A big-endian host's SDL_Event, made little-endian in place, field by
 * field: the members are where the 32-bit layout puts them on both sides
 * (offsetof), each swapped by its size.  The event kinds are the ones the
 * port reads (engine/platform, sdk); any other keeps its header only. */
static void swap_at(u8 *m, size_t off, size_t n)
{
    size_t i;

    for (i = 0; i < n / 2; i++) {
        u8 t = m[off + i];

        m[off + i] = m[off + n - 1 - i];
        m[off + n - 1 - i] = t;
    }
}

#define EV_SW(m, member) swap_at((m), offsetof(SDL_Event, member), sizeof(((SDL_Event *)0)->member))

static void event_le(u8 *m, Uint32 type)
{
    EV_SW(m, common.type);
    EV_SW(m, common.reserved);
    EV_SW(m, common.timestamp);
    if (type >= SDL_EVENT_DISPLAY_FIRST && type <= SDL_EVENT_DISPLAY_LAST) {
        EV_SW(m, display.displayID);
        EV_SW(m, display.data1);
        EV_SW(m, display.data2);
    } else if (type >= SDL_EVENT_WINDOW_FIRST && type <= SDL_EVENT_WINDOW_LAST) {
        EV_SW(m, window.windowID);
        EV_SW(m, window.data1);
        EV_SW(m, window.data2);
    } else if (type == SDL_EVENT_KEY_DOWN || type == SDL_EVENT_KEY_UP) {
        EV_SW(m, key.windowID);
        EV_SW(m, key.which);
        EV_SW(m, key.scancode);
        EV_SW(m, key.key);
        EV_SW(m, key.mod);
        EV_SW(m, key.raw);
    } else if (type == SDL_EVENT_KEYBOARD_ADDED || type == SDL_EVENT_KEYBOARD_REMOVED) {
        EV_SW(m, kdevice.which);
    } else if (type == SDL_EVENT_MOUSE_MOTION) {
        EV_SW(m, motion.windowID);
        EV_SW(m, motion.which);
        EV_SW(m, motion.state);
        EV_SW(m, motion.x);
        EV_SW(m, motion.y);
        EV_SW(m, motion.xrel);
        EV_SW(m, motion.yrel);
    } else if (type == SDL_EVENT_MOUSE_BUTTON_DOWN || type == SDL_EVENT_MOUSE_BUTTON_UP) {
        EV_SW(m, button.windowID);
        EV_SW(m, button.which);
        EV_SW(m, button.x);
        EV_SW(m, button.y);
    } else if (type == SDL_EVENT_MOUSE_WHEEL) {
        EV_SW(m, wheel.windowID);
        EV_SW(m, wheel.which);
        EV_SW(m, wheel.x);
        EV_SW(m, wheel.y);
        EV_SW(m, wheel.direction);
        EV_SW(m, wheel.mouse_x);
        EV_SW(m, wheel.mouse_y);
        EV_SW(m, wheel.integer_x);
        EV_SW(m, wheel.integer_y);
    } else if (type == SDL_EVENT_MOUSE_ADDED || type == SDL_EVENT_MOUSE_REMOVED) {
        EV_SW(m, mdevice.which);
    } else if (type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
        EV_SW(m, gaxis.which);
        EV_SW(m, gaxis.value);
    } else if (type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
        EV_SW(m, gbutton.which);
    } else if (type == SDL_EVENT_GAMEPAD_ADDED || type == SDL_EVENT_GAMEPAD_REMOVED
               || type == SDL_EVENT_GAMEPAD_REMAPPED) {
        EV_SW(m, gdevice.which);
    } else if (type == SDL_EVENT_FINGER_DOWN || type == SDL_EVENT_FINGER_UP
               || type == SDL_EVENT_FINGER_MOTION || type == SDL_EVENT_FINGER_CANCELED) {
        EV_SW(m, tfinger.touchID);
        EV_SW(m, tfinger.fingerID);
        EV_SW(m, tfinger.x);
        EV_SW(m, tfinger.y);
        EV_SW(m, tfinger.dx);
        EV_SW(m, tfinger.dy);
        EV_SW(m, tfinger.pressure);
        EV_SW(m, tfinger.windowID);
    }
}
#endif

static void st32_at(u8 *m, u32 v)
{
    v = host_le32(v);
    memcpy(m, &v, 4);
}

static void stf_at(u8 *m, float f)
{
    u32 v;

    memcpy(&v, &f, 4);
    st32_at(m, v);
}

static void event_to_module(const SDL_Event *ev, u32 out)
{
    u8 *m = (u8 *)host_ptr(out, sizeof(SDL_Event));

    memcpy(m, ev, sizeof(SDL_Event));
#if HOST_BIG_ENDIAN
    if (ev->type != SDL_EVENT_TEXT_INPUT && !(ev->type >= SDL_EVENT_DROP_FILE
                                              && ev->type <= SDL_EVENT_DROP_POSITION)) {
        event_le(m, ev->type);
    } else {
        EV_SW(m, common.type);
        EV_SW(m, common.reserved);
        EV_SW(m, common.timestamp);
    }
#endif
    switch (ev->type) {
    case SDL_EVENT_TEXT_INPUT: {
        u32 t = str_to_module(S_TEXT, ev->text.text);

        st32_at(m + 16, ev->text.windowID);
        st32_at(m + 20, t);
        break;
    }
    case SDL_EVENT_DROP_FILE:
    case SDL_EVENT_DROP_TEXT:
    case SDL_EVENT_DROP_BEGIN:
    case SDL_EVENT_DROP_COMPLETE:
    case SDL_EVENT_DROP_POSITION: {
        u32 src = str_to_module(S_DROP2, ev->drop.source);
        u32 data = str_to_module(S_DROP, ev->drop.data);

        st32_at(m + 16, ev->drop.windowID);
        stf_at(m + 20, ev->drop.x);
        stf_at(m + 24, ev->drop.y);
        st32_at(m + 28, src);
        st32_at(m + 32, data);
        break;
    }
    default:
        break;
    }
}

/* The game's audio stream (push mode: one at a time).  A phone stops the
 * sound device when the app goes to the background and does not start it
 * again on the way back; the game's sound driver keeps time by what the
 * device plays, so a stopped device stops the game (the title froze after
 * Press Start, waiting on its sound).  The host starts it again. */
static SDL_AudioStream *g_audio;

static void app_event(const SDL_Event *ev)
{
    switch (ev->type) {
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
        fprintf(stderr, "eidos: app to the background\n");
        break;
    case SDL_EVENT_DID_ENTER_FOREGROUND:
        fprintf(stderr, "eidos: app back in front; audio queued %d\n",
                g_audio != NULL ? SDL_GetAudioStreamQueued(g_audio) : -1);
        if (g_audio != NULL && !SDL_ResumeAudioStreamDevice(g_audio)) {
            fprintf(stderr, "eidos: audio resume failed: %s\n", SDL_GetError());
        }
        break;
    default:
        break;
    }
}

u32 w2c_env_SDL_PollEvent(struct w2c_env *e, u32 out)
{
    SDL_Event ev;

    (void)e;
    if (!SDL_PollEvent(&ev)) {
        return 0;
    }
    app_event(&ev);
    if (out != 0) {
        event_to_module(&ev, out);
    }
    return 1;
}

u32 w2c_env_SDL_WaitEventTimeout(struct w2c_env *e, u32 out, u32 ms)
{
    SDL_Event ev;

    (void)e;
    if (!SDL_WaitEventTimeout(&ev, (Sint32)ms)) {
        return 0;
    }
    app_event(&ev);
    if (out != 0) {
        event_to_module(&ev, out);
    }
    return 1;
}

u32 w2c_env_SDL_PushEvent(struct w2c_env *e, u32 in)
{
    SDL_Event ev;

    (void)e;
    memcpy(&ev, host_ptr(in, sizeof(SDL_Event)), sizeof(SDL_Event));
#if HOST_BIG_ENDIAN
    {
        Uint32 type = host_le32(ev.type);

        event_le((u8 *)&ev, type);   /* the same swaps turn it back */
    }
#endif
    return SDL_PushEvent(&ev);      /* the port pushes no string events */
}

void w2c_env_SDL_SetEventEnabled(struct w2c_env *e, u32 type, u32 on)
{
    (void)e;
    SDL_SetEventEnabled(type, on != 0);
}

/* ------------------------------------------------------------------ */
/* Audio (push mode only: no callback runs on SDL's thread)            */
/* ------------------------------------------------------------------ */

u32 w2c_env_SDL_GetAudioDeviceFormat(struct w2c_env *e, u32 dev, u32 spec, u32 frames)
{
    SDL_AudioSpec as = { 0, 0, 0 };
    int n = 0;
    bool ok;

    (void)e;
    ok = SDL_GetAudioDeviceFormat(dev, &as, &n);
    if (spec != 0) {
        host_st32(spec, (u32)as.format);
        host_st32(spec + 4, (u32)as.channels);
        host_st32(spec + 8, (u32)as.freq);
    }
    out_int(frames, n);
    return ok;
}

u32 w2c_env_SDL_OpenAudioDeviceStream(struct w2c_env *e, u32 dev, u32 spec, u32 cb, u32 user)
{
    (void)e;
    (void)user;
    if (cb != 0) {
        fprintf(stderr, "eidos: an audio callback cannot run in this build (push mode only)\n");
        return 0;
    }
    {
        /* The module's spec, three ints.  Its format is a constant of the
         * module's own byte order (SDL_AUDIO_S16 is S16LE there), so its
         * samples are read right on any host. */
        SDL_AudioSpec as;

        as.format = (SDL_AudioFormat)host_ld32(spec);
        as.channels = (int)host_ld32(spec + 4);
        as.freq = (int)host_ld32(spec + 8);
        g_audio = SDL_OpenAudioDeviceStream(dev, spec != 0 ? &as : NULL, NULL, NULL);
    }
    return handle_of(g_audio);
}

void w2c_env_SDL_DestroyAudioStream(struct w2c_env *e, u32 s)
{
    (void)e;
    if ((SDL_AudioStream *)handle_ptr(s) == g_audio) {
        g_audio = NULL;
    }
    SDL_DestroyAudioStream((SDL_AudioStream *)handle_ptr(s));
    handle_drop(s);
}

u32 w2c_env_SDL_ResumeAudioStreamDevice(struct w2c_env *e, u32 s)
{
    (void)e;
    return SDL_ResumeAudioStreamDevice((SDL_AudioStream *)handle_ptr(s));
}

u32 w2c_env_SDL_PutAudioStreamData(struct w2c_env *e, u32 s, u32 buf, u32 len)
{
    (void)e;
    return SDL_PutAudioStreamData((SDL_AudioStream *)handle_ptr(s), M(buf), (int)len);
}

u32 w2c_env_SDL_GetAudioStreamQueued(struct w2c_env *e, u32 s)
{
    (void)e;
    return (u32)SDL_GetAudioStreamQueued((SDL_AudioStream *)handle_ptr(s));
}

u32 w2c_env_SDL_LockAudioStream(struct w2c_env *e, u32 s)
{
    (void)e;
    return SDL_LockAudioStream((SDL_AudioStream *)handle_ptr(s));
}

u32 w2c_env_SDL_UnlockAudioStream(struct w2c_env *e, u32 s)
{
    (void)e;
    return SDL_UnlockAudioStream((SDL_AudioStream *)handle_ptr(s));
}
