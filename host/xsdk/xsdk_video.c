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
 */

#include <stdint.h>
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
void host_xsdk_present_window(SDL_Window *window)
{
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
    st = xsdk_present_begin(&address, BEGIN_TIMEOUT_MS);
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
}
