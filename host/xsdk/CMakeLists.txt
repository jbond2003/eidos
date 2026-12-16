# host/xsdk/CMakeLists.txt -- eidos on the Xbox 360, built with xsdk
# (docs/xbox360.md).  Stage two of the wasm32 build, as host/CMakeLists.txt,
# for a big-endian 32-bit PowerPC: the module's C (game.h, game_*.c from a
# wasm2c of WABT main at or after 58ddc9c, which keeps the module's memory
# little-endian), wasm2c's runtime with explicit bounds checks, host/, and
# SDL-xenon (SDL 3 for xsdk), packed into default.xex.
#
#   cmake -S host/xsdk -B build-360 -G Ninja
#         -DCMAKE_TOOLCHAIN_FILE=<xsdk>/cmake/xsdk.cmake
#         -DEIDOS_W2C_DIR=<dir with game.h, game_*.c, game_w*.c>
#         -DGL_NAMES=<the module's gl_names.txt>
#         -DWABT_ROOT=<wabt source tree> -DSDL3_XENON=<SDL-xenon source, built in build-xsdk/>

cmake_minimum_required(VERSION 3.25)
project(eidos360 C)

set(EIDOS_W2C_DIR "" CACHE PATH "wasm2c's output for the module: game.h, game_*.c")
set(GL_NAMES "" CACHE FILEPATH "the module's OpenGL import names (gl_names.txt)")
set(WABT_ROOT "" CACHE PATH "wabt's source tree (its wasm2c/ runtime)")
set(SDL3_XENON "" CACHE PATH "SDL-xenon's source tree, built in its build-xsdk/")

set(_root ${CMAKE_CURRENT_SOURCE_DIR}/../..)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
file(GLOB _parts ${EIDOS_W2C_DIR}/game_*.c)

# The OpenGL imports: never called here (no OpenGL), but the module names them.
add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/gl_imports.c
    COMMAND ${Python3_EXECUTABLE} ${_root}/tools/wasm_gl_imports.py
            --sdl-include ${SDL3_XENON}/include --names ${GL_NAMES}
            -o ${CMAKE_BINARY_DIR}/gl_imports.c
    DEPENDS ${GL_NAMES} ${_root}/tools/wasm_gl_imports.py)

add_executable(eidos360
    ${_parts}
    ${CMAKE_BINARY_DIR}/gl_imports.c
    ${WABT_ROOT}/wasm2c/wasm-rt-impl.c
    ${WABT_ROOT}/wasm2c/wasm-rt-mem-impl.c
    ${WABT_ROOT}/wasm2c/wasm-rt-exceptions-impl.c
    ${_root}/host/main.c
    ${_root}/host/fiber.c
    ${_root}/host/par.c
    ${_root}/host/net.c
    ${_root}/host/wasi.c
    ${_root}/host/sdl.c
    ${_root}/host/xsdk/xsdk_sdlgpu.c
    ${_root}/host/xsdk/pick_xsdk.c
    ${_root}/host/xsdk/xsdk_video.c
    ${_root}/host/xsdk/xsdk_fault.c
    ${_root}/install/location.c
    ${_root}/sdk/plat_save.c
    ${_root}/sdk/plat_dir.c)
set_target_properties(eidos360 PROPERTIES C_STANDARD 11 C_EXTENSIONS ON OUTPUT_NAME default)
target_include_directories(eidos360 PRIVATE
    ${EIDOS_W2C_DIR} ${CMAKE_BINARY_DIR} ${_root}/host ${_root}/install ${_root}/sdk
    ${WABT_ROOT}/wasm2c ${SDL3_XENON}/include)
# what newlib lacks (sigsetjmp, lstat, MSG_NOSIGNAL)
target_compile_options(eidos360 PRIVATE -O2 -pipe -fsigned-char
    "SHELL:-include ${_root}/host/xsdk/include/xsdk_compat.h")
target_compile_definitions(eidos360 PRIVATE
    WABT_BIG_ENDIAN=1
    WASM_RT_USE_MMAP=0
    WASM_RT_MEMCHECK_BOUNDS_CHECK=1
    HOST_FIXED_MEMORY=1
    HOST_FIXED_MEMORY_UNCHECKED=1
    WASM_RT_NONCONFORMING_UNCHECKED_STACK_EXHAUSTION=1
    WASM_RT_SKIP_SIGNAL_RECOVERY=1
    WASM_RT_TRAP_HANDLER=host_trap)
target_link_libraries(eidos360 PRIVATE ${SDL3_XENON}/build-xsdk/libSDL3.a)
# The GPU's picture of the game's screens (xsdk_video.c) and the GLSL ports of eidos's SDL3 GPU shaders
# (xsdk_sdlgpu.c): writes eidos360_shaders.h.
xsdk_add_shaders(eidos360 screen.vert screen.frag
    shaders/menu.vert shaders/menu.frag
    shaders/present.vert shaders/present.frag shaders/blur.frag shaders/canvas.frag shaders/capture.frag
    shaders/comp3d.frag shaders/world.frag shaders/g3d.vert shaders/g3d.frag shaders/clear.vert shaders/clear.frag
    shaders/edge.vert shaders/edge.frag shaders/fog.frag shaders/depthclear.frag)
xsdk_add_xex(eidos360 TITLE_ID 0x45443630 NAME "eidos360" VERSION 0.0.1.0)
