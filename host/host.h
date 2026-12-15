/*
 * host/host.h -- the native program that runs eidos's wasm32 build.
 *
 * The game, the port and the engine are one WebAssembly module (the wasm32
 * configuration, docs/lp64.md), translated to C by wasm2c under the module
 * name "game" (game.h, generated in the build tree).  This program is the
 * 64-bit side: it instantiates the module, and answers its imports:
 *
 *   wasi_snapshot_preview1   files, the clock, the environment, the
 *                            arguments (host/wasi.c)
 *   eidos                    fibers, sleeping (host/fiber.c) and the rest of
 *                            sdk/wasm_host.h
 *   env                      SDL3 and OpenGL (host/sdl.c, gl_imports.c)
 *
 * The module's memory is its own 32-bit address space; an address the
 * module hands over is an offset into it (host_ptr).
 */

#ifndef EIDOS_HOST_H
#define EIDOS_HOST_H

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "wasm-rt.h"

/* The import modules' instances: wasm2c passes them to every import. */
struct w2c_wasi__snapshot__preview1 {
    int argc;
    char **argv;
    jmp_buf exit_to;            /* proc_exit lands here                 */
    int exit_code;
};

struct w2c_eidos {
    int unused;
};

/* "env": what the module's own code calls by name and nobody in it defines:
 * SDL3 (host/sdl.c), OpenGL (gl_imports.c, tools/wasm_gl_imports.py) and a
 * few C library calls WASI does not cover (host/main.c). */
struct w2c_env {
    int unused;
};

#include "game.h"

extern w2c_game g_game;
extern struct w2c_wasi__snapshot__preview1 g_wasi;
extern struct w2c_eidos g_eidos;
extern struct w2c_env g_env;

/* A module address as a host pointer; NULL when [addr, addr+len) is not
 * inside the module's memory. */
static inline void *host_ptr(uint32_t addr, uint32_t len)
{
    wasm_rt_memory_t *m = w2c_game_memory(&g_game);

    if ((uint64_t)addr + len > m->size) {
        return NULL;
    }
    return m->data + addr;
}

/* host/par.c: the instance the calling thread runs (a worker's copy, or
 * g_game on the module's own thread). */
w2c_game *host_instance(void);

/* host/sdl.c: the OpenGL context is OpenGL ES (Android, iOS), which the
 * OpenGL imports translate for (tools/wasm_gl_imports.py). */
extern int host_gl_es;
/* its version as major * 10 + minor (30 for OpenGL ES 3.0) */
extern int host_gl_es_version;
/* The framebuffer that is the window's: 0, except on iOS, where SDL's view
 * has one of its own (host/sdl.c). */
extern unsigned host_gl_window_fbo;

/* The ROM dialog on phones (host/pick_mobile.c), as install/picker.h's
 * bw_pick_rom. */
int host_pick_rom(const char *title, char *out, size_t n);
/* The SAVES window's dialogs on phones and the Switch (host/pick_mobile.c,
 * host/pick_switch.c), as install/picker.h's bw_pick_save. */
int host_pick_save(int what, const char *title, const char *src, const char *name, char *out, size_t n);

#if defined(__APPLE__)
/* host/ios_view.m: the home indicator hidden, its swipe deferred (iOS). */
void host_ios_view_setup(void);
/* host/ios_view.m: whether the device is an iPad (1) or not (0). */
int host_ios_is_pad(void);
#endif

/* host/fiber.c, host/wasi.c */
void host_fibers_init(void);
#if defined(__ANDROID__)
size_t host_fiber_region_size(void);
void host_fiber_region(void *base);
#endif
void host_wasi_init(void);

/* host/main.c: the module's malloc and free under the heap's lock
 * (sdk/wasm_heap.c), for the host's own allocations in module memory. */
uint32_t host_malloc(uint32_t n);
void host_free(uint32_t addr);

/* The module's memory holds its values in WebAssembly's byte order,
 * little-endian, on every host: wasm2c (WABT after 58ddc9c, 2026-10-20) swaps
 * the module's own loads and stores on a big-endian host such as the Xbox
 * 360.  A number the host reads from or writes into module memory goes
 * through these; a byte array (a string, file data, pixels in a byte-order
 * format) needs nothing.  On a little-endian host they are plain copies. */
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define HOST_BIG_ENDIAN 1
static inline uint16_t host_le16(uint16_t v) { return __builtin_bswap16(v); }
static inline uint32_t host_le32(uint32_t v) { return __builtin_bswap32(v); }
static inline uint64_t host_le64(uint64_t v) { return __builtin_bswap64(v); }
#else
#define HOST_BIG_ENDIAN 0
static inline uint16_t host_le16(uint16_t v) { return v; }
static inline uint32_t host_le32(uint32_t v) { return v; }
static inline uint64_t host_le64(uint64_t v) { return v; }
#endif

static inline uint32_t host_ld32(uint32_t addr)
{
    uint32_t v;

    memcpy(&v, host_ptr(addr, 4), 4);
    return host_le32(v);
}

static inline void host_st32(uint32_t addr, uint32_t v)
{
    v = host_le32(v);
    memcpy(host_ptr(addr, 4), &v, 4);
}

static inline uint64_t host_ld64(uint32_t addr)
{
    uint64_t v;

    memcpy(&v, host_ptr(addr, 8), 8);
    return host_le64(v);
}

static inline void host_st64(uint32_t addr, uint64_t v)
{
    v = host_le64(v);
    memcpy(host_ptr(addr, 8), &v, 8);
}

static inline float host_ldf(uint32_t addr)
{
    uint32_t u = host_ld32(addr);
    float f;

    memcpy(&f, &u, 4);
    return f;
}

static inline void host_stf(uint32_t addr, float f)
{
    uint32_t u;

    memcpy(&u, &f, 4);
    host_st32(addr, u);
}

/* host/sdl.c: SDL's objects as the small numbers the module holds (one
 * table for SDL and its GPU, host/sdl_gpu.c). */
uint32_t host_handle_of(void *p);
void *host_handle_ptr(uint32_t h);
void host_handle_drop(uint32_t h);

#endif /* EIDOS_HOST_H */
