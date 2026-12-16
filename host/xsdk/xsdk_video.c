/*
 * host/xsdk/xsdk_video.c -- the picture on the Xbox 360 (xsdk).
 *
 * SDL's console port (SDL-xenon) has no video driver of the console's own,
 * so the game draws with SDL's software renderer into an offscreen window
 * the size of the TV's frame (1280x720), and each SDL_RenderPresent hands
 * that window's pixels to the console here: they are copied straight into
 * the next front buffer xsdk shows at vblank, with no GPU draw.  A front
 * buffer is a tiled texture whose texels are bytes B, G, R, A (xsdk
 * samples/hello), so the pixels are converted to SDL's BGRX8888 first,
 * which on a big-endian CPU is that byte order.
 *
 * The first picture's route; the GPU scaling of the DS screens comes later.
 *
 * Every 120 frames the log gets one "frame:" line of averages in ms: the
 * whole frame (present to present), the game's part (from the last present's
 * end to this one's start: the module's code and SDL's software drawing of
 * the frame), SDL_RenderPresent, the conversion, the wait for a free front
 * buffer and the upload into it.
 */

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "xsdk/gpu.h"
#include "xsdk/log.h"
#include "xsdk/present.h"
#include "xsdk/texture.h"

#include "xsdk_host.h"

enum { BUFFERS = 3, SWAP_INTERVAL = 1, BEGIN_TIMEOUT_MS = 5000, MAX_W = 1280, MAX_H = 720 };

static int g_open;
static uint32_t g_w, g_h;
static uint32_t g_rows[MAX_W * MAX_H];   /* the converted frame: 3.5 MiB */

enum { STAT_FRAMES = 120 };
static struct {
    uint64_t last_end, last_start;          /* the previous present's end and start */
    uint64_t frame, game, sdl, convert, wait, upload;
    unsigned n, reported;
} g_st;

static double ms(uint64_t ticks, unsigned n)
{
    return n != 0 ? (double)ticks * 1000.0 / (double)SDL_GetPerformanceFrequency() / (double)n : 0.0;
}

static void stats(uint64_t start, uint64_t sdl, uint64_t conv, uint64_t wait, uint64_t up, uint64_t end)
{
    if (g_st.last_end != 0) {
        g_st.frame += start - g_st.last_start;
        g_st.game += (start - sdl) - g_st.last_end;
        g_st.sdl += sdl;
        g_st.convert += conv;
        g_st.wait += wait;
        g_st.upload += up;
        if (++g_st.n == STAT_FRAMES) {
            xsdk_log_write("frame: %u frames: %.1f ms a frame (%.1f fps): game %.1f, SDL present %.1f, "
                           "convert %.1f, wait for buffer %.1f, upload %.1f",
                           g_st.n, ms(g_st.frame, g_st.n),
                           g_st.frame != 0 ? (double)SDL_GetPerformanceFrequency() * g_st.n / (double)g_st.frame : 0.0,
                           ms(g_st.game, g_st.n), ms(g_st.sdl, g_st.n), ms(g_st.convert, g_st.n),
                           ms(g_st.wait, g_st.n), ms(g_st.upload, g_st.n));
            memset(&g_st.frame, 0, sizeof g_st - offsetof(__typeof__(g_st), frame));
        }
    }
    g_st.last_start = start;
    g_st.last_end = end;
}

int host_xsdk_video_open(uint32_t *w, uint32_t *h)
{
    NTSTATUS st = xsdk_gpu_open();

    if (!NT_SUCCESS(st)) {
        xsdk_log_write("eidos360: xsdk_gpu_open failed: 0x%08X", (unsigned)st);
        return -1;
    }
    st = xsdk_present_open(XSDK_DISPLAY_720P, BUFFERS, SWAP_INTERVAL, &g_w, &g_h);
    if (!NT_SUCCESS(st)) {
        xsdk_log_write("eidos360: xsdk_present_open failed: 0x%08X", (unsigned)st);
        return -1;
    }
    if (g_w > MAX_W || g_h > MAX_H) {
        xsdk_log_write("eidos360: a %ux%u frame is larger than %ux%u", (unsigned)g_w, (unsigned)g_h, MAX_W, MAX_H);
        return -1;
    }
    xsdk_log_write("eidos360: the frame is %ux%u", (unsigned)g_w, (unsigned)g_h);
    g_open = 1;
    if (w != NULL) {
        *w = g_w;
    }
    if (h != NULL) {
        *h = g_h;
    }
    return 0;
}

void host_xsdk_video_close(void)
{
    if (g_open) {
        xsdk_present_close();
        xsdk_gpu_close();
        g_open = 0;
    }
}

/* The window's pixels to the TV: the window's top left at the frame's,
 * black past its edges. */
void host_xsdk_present_window(SDL_Window *window, uint64_t sdl_ticks)
{
    uint64_t start = SDL_GetPerformanceCounter(), t1, t2, t3;
    SDL_Surface *s;
    uint32_t address;
    XsdkTexture frame;
    NTSTATUS st;
    int w, h;

    if (!g_open || window == NULL || (s = SDL_GetWindowSurface(window)) == NULL) {
        return;
    }
    w = s->w < (int)g_w ? s->w : (int)g_w;
    h = s->h < (int)g_h ? s->h : (int)g_h;
    memset(g_rows, 0, (size_t)g_w * g_h * 4u);
    if (w > 0 && h > 0
        && !SDL_ConvertPixels(w, h, s->format, s->pixels, s->pitch, SDL_PIXELFORMAT_BGRX8888, g_rows,
                              (int)g_w * 4)) {
        static int said;

        if (!said) {
            said = 1;
            xsdk_log_write("eidos360: SDL_ConvertPixels failed: %s", SDL_GetError());
        }
    }
    t1 = SDL_GetPerformanceCounter();
    st = xsdk_present_begin(&address, BEGIN_TIMEOUT_MS);
    t2 = SDL_GetPerformanceCounter();
    if (!NT_SUCCESS(st)) {
        static int said;

        if (!said) {
            said = 1;
            xsdk_log_write("eidos360: xsdk_present_begin failed: 0x%08X", (unsigned)st);
        }
        return;
    }
    if (NT_SUCCESS(xsdk_texture_init(&frame, XSDK_FORMAT_A8R8G8B8, g_w, g_h, 1, true))) {
        xsdk_texture_attach(&frame, xsdk_present_pixels(address));
        xsdk_texture_upload(&frame, 0, g_rows, g_w * 4u);
    }
    xsdk_present_end();
    t3 = SDL_GetPerformanceCounter();
    stats(start, sdl_ticks, t1 - start, t2 - t1, t3 - t2, t3);
}
