# The Xbox 360 (xsdk)

Status (2026-12-16): the whole program builds into a `.xex` (`host/xsdk/`);
it has not run on a console yet.

## The route

The consoles' route (docs/consoles.md) on a big-endian 32-bit PowerPC: the
game compiled to wasm32, translated to C by wasm2c, linked with the host.

- **Toolchain:** [xsdk](https://github.com/xenosworks/xsdk) (MIT; GCC 15,
  `powerpc-xsdk-elf`, `-mcall-xsdk`), whose `elf2xex.py` packs the program
  into a `.xex` the console's own loader runs, so Aurora starts it.
- **wasm2c:** WABT main at or after 58ddc9c (2026-10-20). Earlier releases,
  1.0.37 (the pin) and 1.0.42 among them, keep a big-endian host's module
  memory in reverse; from 58ddc9c it stays little-endian, as the game's
  bytes are, and each load and store swaps.
- **Host byte order:** every number the host reads or writes in module
  memory goes through `host_le*` / `host_ld*` / `host_st*` (host/host.h);
  SDL events, rectangles and pixel formats are converted in host/sdl.c.
- **Fibers:** host/fiber.c's 32-bit PowerPC stack switch, with the whole
  64-bit registers r14-r31 under `-mcall-xsdk`, and an 80-byte first frame
  (a callee spills r3-r10 into 64 bytes above its caller's r1 + 8).
- **SDL:** [SDL-xenon](https://github.com/xenosworks/SDL-xenon) (SDL 3.4.10):
  controllers, audio, threads and timers. It has no video driver, so the
  game draws with SDL's software renderer into a 1280x720 offscreen window,
  and each present copies that window into xsdk's next front buffer
  (host/xsdk/xsdk_video.c). The GPU path comes later.
- **Files:** the folder default.xex was started from (`game:/`) holds the
  ROM (`host/xsdk/pick_xsdk.c`: the first `.nds` there), `extract/`,
  `profiles/`, `args.txt` and `env.txt`. stderr is xsdk's log beside the
  `.xex`.
- **Layout:** the one-screen 16:9 layout (`--layout one`), its world 3D at
  960x540 (`EIDOS_3D_ROWS`) with no double-size anti-aliasing target
  (`EIDOS_GL_ES`), the 2D composed at 1x (`--resolution 1`).
- **Memory:** the module's 256 MiB, never grown: the game's code keeps the
  memory's address in each function and checks no access one by one
  (`HOST_FIXED_MEMORY`, `HOST_FIXED_MEMORY_UNCHECKED`, tools/wasm2c_patch.py),
  so it must never move, and wasm2c's runtime without mmap grows by realloc.
  Fibers and compositor workers get 4 MiB native stacks.
- **Hardware threads:** the game on 0; SDL's sound thread and the job thread
  on 1 (the other half of the game's core); four drawing helpers on 2 to 5.

## Building

    # stage one (eidos's wasm32 build) as on the desktop, with
    # -DEIDOS_TLS=OFF -DEIDOS_ONLINE=OFF (no online play on the 360: Mbed TLS,
    # the Wi-Fi Connection screens and their overlays are left out, sdk/online.c),
    # then wasm-opt and
    # wasm2c (WABT main) into <w2c dir>, as host/CMakeLists.txt does
    cmake -S host/xsdk -B build-360 -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE=<xsdk>/cmake/xsdk.cmake \
        -DEIDOS_W2C_DIR=<w2c dir> -DGL_NAMES=<w2c dir>/gl_names.txt \
        -DWABT_ROOT=<wabt> -DSDL3_XENON=<SDL-xenon, built in build-xsdk/>
    cmake --build build-360
