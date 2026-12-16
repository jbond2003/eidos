/* host/xsdk/: the Xbox 360 (xsdk) pieces of the host. */
#ifndef EIDOS_XSDK_HOST_H
#define EIDOS_XSDK_HOST_H
#include <stdint.h>
#include <SDL3/SDL.h>

/* xsdk_video.c: the TV's frame, opened once at start */
int host_xsdk_video_open(uint32_t *w, uint32_t *h);
void host_xsdk_video_close(void);
/* the TV frame's size, 0 when the video isn't open; a frame xsdk_sdlgpu.c presented */
int host_xsdk_frame_size(uint32_t *w, uint32_t *h);
void host_xsdk_frame_presented(uint64_t begin, uint64_t acquired, uint64_t resolved);
/* xsdk_sdlgpu.c: its waits and work over the last `frames` frames, logged, then counted afresh */
void host_xsdk_gpu_report(unsigned frames);
/* A CPU fault writes its report to the log and ends the title (xsdk_fault.c). */
void host_xsdk_fault_install(void);

/* The game's renderer calls, drawn by the GPU (host/sdl.c hands them over).
 * A texture in a format the GPU path doesn't take gets NULL, and stays
 * SDL's alone. */
typedef struct HostXsdkTexture HostXsdkTexture;
HostXsdkTexture *host_xsdk_texture_create(uint32_t module_format, int w, int h);
void host_xsdk_texture_destroy(HostXsdkTexture *t);
void host_xsdk_texture_scale(HostXsdkTexture *t, int mode);
void host_xsdk_texture_update(HostXsdkTexture *t, const SDL_Rect *rect, const void *pixels, int pitch);
void host_xsdk_clear(uint8_t r, uint8_t g, uint8_t b, uint8_t a);
void host_xsdk_draw(HostXsdkTexture *t, const SDL_FRect *src, const SDL_FRect *dst, int out_w, int out_h);
void host_xsdk_present(void);

#endif
