/* host/xsdk/: the Xbox 360 (xsdk) pieces of the host. */
#ifndef EIDOS_XSDK_HOST_H
#define EIDOS_XSDK_HOST_H
#include <stdint.h>
#include <SDL3/SDL.h>

/* xsdk_video.c: the TV's frame, opened once at start */
int host_xsdk_video_open(uint32_t *w, uint32_t *h);
void host_xsdk_video_close(void);
/* after each SDL_RenderPresent of the game's window (host/sdl.c), with
 * the performance-counter ticks SDL_RenderPresent itself took */
void host_xsdk_present_window(SDL_Window *window, uint64_t sdl_present_ticks);

#endif
