"""Exercise the Xbox upload implementation with two memory-backed textures.
Run with Python 3 and a C compiler (CC defaults to cc). No ROM required.
"""
import os
from pathlib import Path
import subprocess
import tempfile

source = Path(__file__).resolve().parents[1] / "host/xsdk/xsdk_sdlgpu.c"
code = source.read_text(encoding="utf-8")
start = code.index("static int writable_copy(")
end = code.index("void w2c_env_SDL_DownloadFromGPUTexture", start)

fixtures = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned u32;
typedef unsigned char u8;
typedef uint64_t Uint64;
struct w2c_env {
    int x;
};
typedef struct {
    int format, address, size_bytes;
    u8 data[64];
} Tex;
typedef struct {
    int depth, swap, ncopies, cur;
    u32 w, h, usage, used[2];
    Tex copy[2];
    u8 *shadow;
} XTex;
typedef struct {
    u32 block, size;
} XTb;
static XTb tb0 = {1, 64};
static XTex t0;
static struct {
    u32 texture, transfer_buffer, offset, pixels_per_row, x, y, w, h, mip_level;
} req;
static struct {
    XTex *tex;
} g_edram;
static struct {
    Uint64 upload_ns, upload_bytes;
} g_st;
static u32 g_serial = 4;
static int g_why, waits, fail, reads;
static u8 data[64];
enum { W_UPLOAD, W_OTHER, XSDK_FORMAT_R8 = 3, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET = 4 };
#define F32(a, b, c) req.c
#define H(a) ((a) == 1 ? (void *)&tb0 : (void *)&t0)
#define SAY_ONCE(...)
#define SDL_GetTicksNS() 0
#define host_ptr(a, b) (data + (a) - 1)
#define xsdk_gpu_invalidate(a, b) ((void)0)
#define malloc(a) (fail ? NULL : malloc(a))
int serial_done(u32 n) { return !n; }
void wait_serial(u32 n)
{
    if (n)
        waits++;
}
void xsdk_texture_download_rows(Tex *t, int l, int y, int h, u8 *d, int row)
{
    reads++;
    memcpy(d, t->data + y * row, h * row);
}
void xsdk_texture_upload_rows(Tex *t, int l, int y, int h, const u8 *d, int row)
{
    int pitch = t0.w * (t->format == XSDK_FORMAT_R8 ? 1 : 4);
    for (int i = 0; i < h; i++)
        memcpy(t->data + (y + i) * pitch, d + i * row, pitch);
}
"""
checks = r"""
void sendrow(u32 y, u32 h, int value)
{
    req.y = y;
    req.h = h;
    memset(data, value, sizeof data);
    w2c_env_SDL_UploadToGPUTexture(NULL, 0, 0, 0, 0);
}
int main(void)
{
    for (int b = 1; b <= 4; b += 3) {
        memset(&t0, 0, sizeof t0);
        req.transfer_buffer = 1;
        t0.w = req.w = 4;
        t0.h = 4;
        t0.ncopies = 2;
        if (b == 1)
            t0.copy[0].format = t0.copy[1].format = XSDK_FORMAT_R8;
        reads = waits = 0;
        sendrow(0, 4, 1);
        t0.used[0] = 2;
        sendrow(0, 4, 2);
        assert(!t0.shadow && !reads && t0.cur == 1);
        t0.used[0] = 0;
        t0.used[1] = 3;
        sendrow(1, 1, 3);
        assert(t0.shadow && reads == 1 && t0.cur == 0 && !waits);
        for (int i = 0; i < 16 * b; i++)
            assert(t0.copy[0].data[i] == (i / (4 * b) == 1 ? 3 : 2));
        sendrow(2, 1, 4);
        t0.used[0] = 2;
        t0.used[1] = 0;
        sendrow(3, 1, 5);
        for (int i = 0; i < 16 * b; i++)
            assert(t0.copy[1].data[i] == 2 + i / (4 * b));
        assert(reads == 1);
        sendrow(UINT32_MAX, 2, 8);
        assert(t0.copy[1].data[0] == 2);
        free(t0.shadow);
        t0.shadow = NULL;
        t0.used[1] = 3;
        fail = 1;
        sendrow(0, 1, 6);
        assert(waits == 1 && t0.copy[1].data[0] == 6);
        fail = 0;
        t0.usage = 4;
        sendrow(0, 1, 7);
        assert(waits == 2 && !t0.shadow);
    }
    puts("R8 and RGBA full, partial, rotation, overflow, allocation failure and target tests passed");
}
"""

with tempfile.TemporaryDirectory() as tmp:
    test = Path(tmp) / "upload.c"
    exe = Path(tmp) / "upload.exe"
    test.write_text(fixtures + code[start:end] + checks, encoding="utf-8")
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-O2", "-Wall",
                    str(test), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
