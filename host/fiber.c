/*
 * host/fiber.c -- the module's threads as fibers of this program's one
 * thread (sdk/wasm_host.h, sdk/plat_thread.c's wasm32 part).
 *
 * A fiber has its own native stack, which the translated code runs on, and
 * the module stack pointer it had when it was left: __stack_pointer is a
 * global of the module, one for all its threads, so a switch puts the next
 * fiber's value in place.  The module decides who runs; this only switches.
 * A fiber that is over is freed once another one runs (a fiber cannot free
 * the stack it runs on).
 *
 * Windows has fibers of its own; elsewhere ucontext does the same, except
 * on Android (bionic has no makecontext or swapcontext) and iOS (where they
 * are unavailable), where a few lines of arm64 assembly switch the stacks.
 */

/* Before every header: on macOS, ucontext_t holds the saved registers only
 * when _XOPEN_SOURCE is defined where its type is first seen (stdlib.h
 * already brings it in).  Without them the context is 64 bytes, and
 * getcontext and swapcontext write the registers past its end, over the
 * fiber table.  _DARWIN_C_SOURCE and _DEFAULT_SOURCE keep the rest of the
 * system's names (macOS, glibc). */
#if !defined(_WIN32)
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE 1
#define _DEFAULT_SOURCE 1
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include "host.h"

#if defined(__aarch64__) && (defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE) \
                             || defined(__SWITCH__))
#define HOST_FIBER_ASM 1
#endif
/* 32-bit PowerPC: the Xbox 360 (xsdk, whose C library has no ucontext, and
 * whose GCC names the CPU __PPC__ only) and the big-endian check under
 * QEMU. */
#if (defined(__powerpc__) || defined(__PPC__)) && !defined(__powerpc64__)
#define HOST_PPC32 1
#define HOST_FIBER_ASM 1
#endif

#define FIBERS_MAX   64
#if defined(__SWITCH__) || defined(__XSDK__)
/* Horizon's heap is committed when allocated (no pages made on first
 * touch), so each fiber's stack costs its whole size at once.  The Xbox
 * 360 takes the Switch's size too (its 512 MiB is shared by everything;
 * whether its heap commits on touch is not measured). */
#define NATIVE_STACK (4u * 1024u * 1024u)
#else
#define NATIVE_STACK (16u * 1024u * 1024u)   /* reserved; committed as used */
#endif

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef void *NativeFiber;
#elif defined(HOST_FIBER_ASM)
#include <time.h>
typedef struct { void *sp; void *stack; } *NativeFiber;
#else
#include <time.h>
#include <ucontext.h>
typedef struct { ucontext_t uc; void *stack; } *NativeFiber;
#if defined(__APPLE__)
/* the registers' room is in the context (see the top of this file) */
_Static_assert(sizeof(((ucontext_t *)0)->__mcontext_data) > 0,
               "ucontext_t has no room for the registers");
#endif
#endif

typedef struct {
    NativeFiber fiber;
    uint32_t sp;                /* its __stack_pointer while it is left    */
    int dead;
} HostFiber;

static HostFiber g_fib[FIBERS_MAX];
static int g_cur;

#if (defined(__APPLE__) && defined(__aarch64__)) || defined(HOST_FIBER_ASM)
/* Referenced by the assembly entry below. */
__attribute__((used, noinline))
#endif
static void fiber_run(int id)
{
    w2c_game_bw_fiber_main(&g_game, (u32)id);
    fprintf(stderr, "eidos_host: fiber %d returned\n", id);   /* never */
    abort();
}

#if defined(_WIN32)

static VOID CALLBACK fiber_proc(LPVOID p)
{
    fiber_run((int)(intptr_t)p);
}

void host_fibers_init(void)
{
    g_fib[0].fiber = ConvertThreadToFiber(NULL);
    if (g_fib[0].fiber == NULL) {
        fprintf(stderr, "eidos_host: no fibers (%lu)\n", (unsigned long)GetLastError());
        exit(1);
    }
}

static NativeFiber native_create(int id)
{
    return CreateFiberEx(64u * 1024u, NATIVE_STACK, 0, fiber_proc, (LPVOID)(intptr_t)id);
}

static void native_switch(NativeFiber to) { SwitchToFiber(to); }
static void native_free(NativeFiber f) { DeleteFiber(f); }

#elif defined(HOST_FIBER_ASM)

#if defined(__APPLE__)
#define ASM_NAME(n) "_" #n
#else
#define ASM_NAME(n) #n
#endif

#if defined(HOST_PPC32)

/* host_ctx_swap(&from->sp, to->sp) on 32-bit PowerPC.  A frame of
 * PPC_FRAME bytes is pushed on the stack being left (above r1: the Xbox
 * 360 writes below r1 on an interrupt) and holds what a call must keep:
 *
 *   16   v14..v31   18 x 16   (the 360's convention keeps v14-v31; SysV
 *                              keeps v20-v31: saving all of them is safe)
 *   304  r14..r31   18 x 8    (whole 64-bit registers under xsdk's
 *                              -mcall-xsdk; the low word elsewhere)
 *   448  f14..f31   18 x 8
 *   592  LR, 600 CR
 *
 * r1 is stored through r3 and the other stack's r1 taken from r4; its
 * frame is popped the same way, and blr goes to its saved LR.  A new
 * fiber's frame (native_create) has host_ctx_entry as LR and its id in
 * r14. */
#define PPC_FRAME     608
#define PPC_OFF_GPR   304
#define PPC_OFF_LR    592
#if defined(_CALL_XSDK)
#define PPC_ST "std"
#define PPC_LD "ld"
#else
#define PPC_ST "stw"
#define PPC_LD "lwz"
#endif
#define PPC_STR_(x) #x
#define PPC_STR(x) PPC_STR_(x)
#define PPC_VEC(op, n, off) "    li 11," #off "\n    " op " " #n ",1,11\n"
#define PPC_GPR(op, n, off) "    " op " " #n "," #off "(1)\n"
#define PPC_FPR(op, n, off) "    " op " " #n "," #off "(1)\n"
#define PPC_ALL(VEC, GPR, FPR, vop, gop, fop) \
    VEC(vop, 14, 16) VEC(vop, 15, 32) VEC(vop, 16, 48) VEC(vop, 17, 64) \
    VEC(vop, 18, 80) VEC(vop, 19, 96) VEC(vop, 20, 112) VEC(vop, 21, 128) \
    VEC(vop, 22, 144) VEC(vop, 23, 160) VEC(vop, 24, 176) VEC(vop, 25, 192) \
    VEC(vop, 26, 208) VEC(vop, 27, 224) VEC(vop, 28, 240) VEC(vop, 29, 256) \
    VEC(vop, 30, 272) VEC(vop, 31, 288) \
    GPR(gop, 14, 304) GPR(gop, 15, 312) GPR(gop, 16, 320) GPR(gop, 17, 328) \
    GPR(gop, 18, 336) GPR(gop, 19, 344) GPR(gop, 20, 352) GPR(gop, 21, 360) \
    GPR(gop, 22, 368) GPR(gop, 23, 376) GPR(gop, 24, 384) GPR(gop, 25, 392) \
    GPR(gop, 26, 400) GPR(gop, 27, 408) GPR(gop, 28, 416) GPR(gop, 29, 424) \
    GPR(gop, 30, 432) GPR(gop, 31, 440) \
    FPR(fop, 14, 448) FPR(fop, 15, 456) FPR(fop, 16, 464) FPR(fop, 17, 472) \
    FPR(fop, 18, 480) FPR(fop, 19, 488) FPR(fop, 20, 496) FPR(fop, 21, 504) \
    FPR(fop, 22, 512) FPR(fop, 23, 520) FPR(fop, 24, 528) FPR(fop, 25, 536) \
    FPR(fop, 26, 544) FPR(fop, 27, 552) FPR(fop, 28, 560) FPR(fop, 29, 568) \
    FPR(fop, 30, 576) FPR(fop, 31, 584)

void host_ctx_swap(void **save, void *load);
void host_ctx_entry(void);

__asm__(".text\n"
        ".p2align 2\n"
        ".globl host_ctx_swap\n"
        "host_ctx_swap:\n"
        "    stwu 1,-" PPC_STR(PPC_FRAME) "(1)\n"
        PPC_ALL(PPC_VEC, PPC_GPR, PPC_FPR, "stvx", PPC_ST, "stfd")
        "    mflr 0\n"
        "    " PPC_ST " 0,592(1)\n"
        "    mfcr 0\n"
        "    stw 0,600(1)\n"
        "    stw 1,0(3)\n"
        "    mr 1,4\n"
        PPC_ALL(PPC_VEC, PPC_GPR, PPC_FPR, "lvx", PPC_LD, "lfd")
        "    " PPC_LD " 0,592(1)\n"
        "    mtlr 0\n"
        "    lwz 0,600(1)\n"
        "    mtcrf 0xff,0\n"
        "    addi 1,1," PPC_STR(PPC_FRAME) "\n"
        "    blr\n"
        ".globl host_ctx_entry\n"
        "host_ctx_entry:\n"
        "    li 0,0\n"
        "    stwu 0,-80(1)\n"         /* a frame whose back chain is 0, with */
        "    stw 0,0(1)\n"            /* 64 bytes past its 8 for fiber_run to */
                                     /* spill r3-r10 into under -mcall-xsdk */
        "    mr 3,14\n"
        "    bl fiber_run\n"
        "    trap\n");

#else

/* host_ctx_swap(&from->sp, to->sp): the registers a call must keep (x19 to
 * x30, d8 to d15) go on the stack being left, whose pointer is stored; the
 * other stack's are loaded the same way, and its x30 is where it returns.
 * A new fiber's first frame returns into host_ctx_entry with its id in x19,
 * and a zero frame pointer ends its frame chain (a backtrace stops there). */
void host_ctx_swap(void **save, void *load);
void host_ctx_entry(void);

__asm__(".text\n"
        ".p2align 2\n"
        ".globl " ASM_NAME(host_ctx_swap) "\n"
        ASM_NAME(host_ctx_swap) ":\n"
        "    sub sp, sp, #160\n"
        "    stp x19, x20, [sp, #0]\n"
        "    stp x21, x22, [sp, #16]\n"
        "    stp x23, x24, [sp, #32]\n"
        "    stp x25, x26, [sp, #48]\n"
        "    stp x27, x28, [sp, #64]\n"
        "    stp x29, x30, [sp, #80]\n"
        "    stp d8, d9, [sp, #96]\n"
        "    stp d10, d11, [sp, #112]\n"
        "    stp d12, d13, [sp, #128]\n"
        "    stp d14, d15, [sp, #144]\n"
        "    mov x9, sp\n"
        "    str x9, [x0]\n"
        "    mov sp, x1\n"
        "    ldp x19, x20, [sp, #0]\n"
        "    ldp x21, x22, [sp, #16]\n"
        "    ldp x23, x24, [sp, #32]\n"
        "    ldp x25, x26, [sp, #48]\n"
        "    ldp x27, x28, [sp, #64]\n"
        "    ldp x29, x30, [sp, #80]\n"
        "    ldp d8, d9, [sp, #96]\n"
        "    ldp d10, d11, [sp, #112]\n"
        "    ldp d12, d13, [sp, #128]\n"
        "    ldp d14, d15, [sp, #144]\n"
        "    add sp, sp, #160\n"
        "    ret\n"
        ".globl " ASM_NAME(host_ctx_entry) "\n"
        ASM_NAME(host_ctx_entry) ":\n"
        "    mov x29, xzr\n"
        "    mov x30, xzr\n"
        "    mov x0, x19\n"
        "    bl " ASM_NAME(fiber_run) "\n"
        "    brk #0\n");

#endif /* HOST_PPC32 */

static struct { void *sp; void *stack; } g_main_fiber;

#if defined(__ANDROID__)
/* Android: Java code a fiber calls through JNI (SDL's, for one) runs on
 * that fiber's stack, and ART takes a JNI reference outside the thread's
 * own stack for a bad one and aborts.  So the stacks are slots of the
 * game thread's stack (host/main.c): slot 0 is left to ART's guard pages,
 * fiber N has slot N, and the thread itself runs in the last one. */
static char *g_region;

size_t host_fiber_region_size(void)
{
    return (size_t)(FIBERS_MAX + 1) * NATIVE_STACK;
}

void host_fiber_region(void *base)
{
    g_region = (char *)base;
}
#endif

void host_fibers_init(void)
{
    g_fib[0].fiber = (NativeFiber)&g_main_fiber;
}

static void *stack_alloc(int id)
{
#if defined(__ANDROID__)
    if (g_region != NULL) {
        return g_region + (size_t)id * NATIVE_STACK;
    }
#endif
    (void)id;
    return malloc(NATIVE_STACK);
}

static NativeFiber native_create(int id)
{
    NativeFiber f = (NativeFiber)calloc(1, sizeof(*f));
    void **frame;

    if (f == NULL || (f->stack = stack_alloc(id)) == NULL) {
        return NULL;
    }
#if defined(HOST_PPC32)
    {
        /* 32 bytes of zeros above the frame: host_ctx_entry's r1 points
         * there and it pushes an 80-byte frame below, whose back chain 0
         * ends the frame chain. */
        unsigned char *fr = (unsigned char *)((((uintptr_t)f->stack + NATIVE_STACK)
                                               & ~(uintptr_t)15) - 32u - PPC_FRAME);

        memset(fr, 0, PPC_FRAME + 32u);
#if defined(_CALL_XSDK)
        {
            uint64_t id64 = (uint64_t)(uint32_t)id;
            uint64_t lr64 = (uint64_t)(uintptr_t)host_ctx_entry;

            memcpy(fr + PPC_OFF_GPR, &id64, 8);         /* r14 */
            memcpy(fr + PPC_OFF_LR, &lr64, 8);          /* LR */
        }
#else
        {
            uint32_t id32 = (uint32_t)id;
            uint32_t lr32 = (uint32_t)(uintptr_t)host_ctx_entry;

            memcpy(fr + PPC_OFF_GPR, &id32, 4);         /* r14 */
            memcpy(fr + PPC_OFF_LR, &lr32, 4);          /* LR */
        }
#endif
        frame = (void **)fr;
    }
#else
    frame = (void **)((((uintptr_t)f->stack + NATIVE_STACK) & ~(uintptr_t)15) - 160u);
    memset(frame, 0, 160);
    frame[0] = (void *)(intptr_t)id;            /* x19 */
    frame[11] = (void *)host_ctx_entry;         /* x30 */
#endif
    f->sp = frame;
    return f;
}

static void native_free(NativeFiber f)
{
#if defined(__ANDROID__)
    if (g_region != NULL) {
        free(f);
        return;
    }
#endif
    free(f->stack);
    free(f);
}

#else

#if defined(__APPLE__) && defined(__aarch64__)
/* Darwin's makecontext leaves a frame chain into _ctx_start above the
 * fiber stack. Metal takes a backtrace during context creation, and its
 * walker follows that chain outside the allocation. Give this independent
 * stack a terminating frame pointer before entering any compiled C code.
 * Tail-branch so the C prologue saves the zero frame pointer. */
__attribute__((naked)) static void fiber_proc(int id)
{
    __asm__("mov x29, xzr\n"
            "b _fiber_run");
}
#else
static void fiber_proc(int id)
{
    fiber_run(id);
}
#endif

static struct { ucontext_t uc; void *stack; } g_main_fiber;

void host_fibers_init(void)
{
    g_fib[0].fiber = (NativeFiber)&g_main_fiber;
}

static NativeFiber native_create(int id)
{
    NativeFiber f = (NativeFiber)calloc(1, sizeof(*f));

    if (f == NULL || (f->stack = malloc(NATIVE_STACK)) == NULL) {
        return NULL;
    }
    getcontext(&f->uc);
    f->uc.uc_stack.ss_sp = f->stack;
    f->uc.uc_stack.ss_size = NATIVE_STACK;
    f->uc.uc_link = NULL;
    makecontext(&f->uc, (void (*)(void))fiber_proc, 1, id);
    return f;
}

static void native_free(NativeFiber f)
{
    free(f->stack);
    free(f);
}

#endif

/* Free the fibers that are over, but never the one running. */
static void reap(void)
{
    int i;

    for (i = 1; i < FIBERS_MAX; i++) {
        if (g_fib[i].dead && i != g_cur && g_fib[i].fiber != NULL) {
            native_free(g_fib[i].fiber);
            g_fib[i].fiber = NULL;
            g_fib[i].dead = 0;
        }
    }
}

static void switch_to(int id)
{
    u32 *sp = w2c_game_0x5F_stack_pointer(&g_game);
    int from = g_cur;

    if (id < 0 || id >= FIBERS_MAX || g_fib[id].fiber == NULL) {
        fprintf(stderr, "eidos_host: switch to fiber %d that does not exist\n", id);
        abort();
    }
    g_fib[from].sp = *sp;
    *sp = g_fib[id].sp;
    g_cur = id;
#if defined(_WIN32)
    native_switch(g_fib[id].fiber);
#elif defined(HOST_FIBER_ASM)
    host_ctx_swap(&g_fib[from].fiber->sp, g_fib[id].fiber->sp);
#else
    swapcontext(&g_fib[from].fiber->uc, &g_fib[id].fiber->uc);
#endif
    /* this fiber runs again */
    reap();
}

void w2c_eidos_fiber_create(struct w2c_eidos *e, u32 id, u32 stack_top)
{
    (void)e;
    if (id == 0 || id >= FIBERS_MAX) {
        fprintf(stderr, "eidos_host: bad fiber id %u\n", (unsigned)id);
        abort();
    }
    reap();
    g_fib[id].fiber = native_create((int)id);
    g_fib[id].sp = stack_top;
    g_fib[id].dead = 0;
    if (g_fib[id].fiber == NULL) {
        fprintf(stderr, "eidos_host: no fiber for thread %u\n", (unsigned)id);
        abort();
    }
}

void w2c_eidos_fiber_switch(struct w2c_eidos *e, u32 id)
{
    (void)e;
    switch_to((int)id);
}

void w2c_eidos_fiber_exit(struct w2c_eidos *e, u32 id)
{
    (void)e;
    g_fib[g_cur].dead = 1;
    switch_to((int)id);
    fprintf(stderr, "eidos_host: a finished fiber ran again\n");
    abort();
}

#if defined(_WIN32)
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#if defined(_MSC_VER)
#define FIBER_TLS __declspec(thread)
#else
#define FIBER_TLS __thread
#endif
#endif

/*
 * The program's waits (the frame pacer's between frames, a game thread's).
 * On Windows, Sleep() ends on the system timer's tick, 15.6 ms unless some
 * program asks for a finer one: a 2 ms wait took 15.6 or 31 ms, so frames
 * came late in bursts (#71).  A high resolution waitable timer (Windows 10
 * 1803 on) ends on time; a system that has none waits with Sleep() on a 1 ms tick (finer_tick).  One
 * timer per host thread (the job thread waits too).
 */
#if defined(_WIN32)
static void sleep_win(u64 ns);

/* EIDOS_SLEEP_LOG=1 (a test's): every wait that ended more than 2 ms late, and each 2000 waits a count by the
 * length asked for.  EIDOS_SLEEP_PLAIN=1: the waits through Sleep() again, to compare. */
void w2c_eidos_sleep_ns(struct w2c_eidos *e, u64 ns)
{
    static int log = -1;
    static unsigned n, late, by[4], late_by[4];
    LARGE_INTEGER f, a, b;
    double asked = (double)ns / 1e6, took;
    unsigned k;

    (void)e;
    if (log < 0) {
        log = getenv("EIDOS_SLEEP_LOG") != NULL;
    }
    if (!log) {
        sleep_win(ns);
        return;
    }
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    sleep_win(ns);
    QueryPerformanceCounter(&b);
    took = (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart;
    k = asked < 1.0 ? 0u : asked < 3.0 ? 1u : asked < 8.0 ? 2u : 3u;
    by[k]++;
    n++;
    if (took > asked + 2.0) {
        late++;
        late_by[k]++;
        fprintf(stderr, "eidos: wait asked %.2f ms took %.2f ms\n", asked, took);
    }
    if (n % 2000u == 0u) {
        fprintf(stderr, "eidos: waits %u, late %u; asked under 1 ms %u (late %u), 1 to 3 ms %u (%u), 3 to 8 ms %u (%u), "
                "longer %u (%u)\n", n, late, by[0], late_by[0], by[1], late_by[1], by[2], late_by[2], by[3], late_by[3]);
    }
}

/* A system with no high resolution waitable timer (Windows before 10 1803): the system timer's tick made 1 ms for
 * the program's run (winmm timeBeginPeriod, looked up so the program needs no import library), so Sleep() ends within
 * about a millisecond and not on the 15.6 ms tick.  Once for the process. */
static void finer_tick(void)
{
    static volatile LONG done;
    typedef UINT(WINAPI * TimeBeginPeriodFn)(UINT);
    HMODULE winmm;
    TimeBeginPeriodFn begin;

    if (InterlockedExchange(&done, 1) != 0) {
        return;
    }
    winmm = LoadLibraryA("winmm.dll");
    begin = winmm != NULL ? (TimeBeginPeriodFn)(void (*)(void))GetProcAddress(winmm, "timeBeginPeriod") : NULL;
    if (begin != NULL && begin(1) == 0) {
        fprintf(stderr, "eidos: no high resolution timer: the system timer's tick set to 1 ms\n");
    }
    {
        /* Windows 11 keeps the coarse tick for a process whose window is hidden, minimized or covered unless the
         * process says otherwise (ProcessPowerThrottling, PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4,
         * controlled and off).  Older systems have no such setting and refuse it. */
        typedef BOOL(WINAPI * SetInfoFn)(HANDLE, int, LPVOID, DWORD);
        struct { ULONG version, control, state; } pt = { 1u, 0x4u, 0u };
        HMODULE k32 = GetModuleHandleA("kernel32.dll");
        SetInfoFn set = k32 != NULL ? (SetInfoFn)(void (*)(void))GetProcAddress(k32, "SetProcessInformation") : NULL;

        if (set != NULL && set(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &pt, (DWORD)sizeof pt)) {
            fprintf(stderr, "eidos: the 1 ms tick kept while the window is hidden\n");
        }
    }
}

static void sleep_win(u64 ns)
{
    static FIBER_TLS HANDLE timer;
    static FIBER_TLS int tried;

    if (!tried) {
        tried = 1;
        /* (EIDOS_SLEEP_NO_HIRES=1, a test's: as a system with no high resolution timer) */
        timer = getenv("EIDOS_SLEEP_PLAIN") != NULL || getenv("EIDOS_SLEEP_NO_HIRES") != NULL ? NULL
              : CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (timer == NULL && getenv("EIDOS_SLEEP_PLAIN") == NULL) {
            finer_tick();
        }
    }
    if (timer != NULL && ns > 0u) {
        LARGE_INTEGER due;

        due.QuadPart = -(LONGLONG)((ns + 99u) / 100u);      /* relative, in 100 ns steps */
        if (SetWaitableTimerEx(timer, &due, 0, NULL, NULL, NULL, 0)
            && WaitForSingleObject(timer, INFINITE) == WAIT_OBJECT_0) {
            return;
        }
    }
    Sleep((DWORD)((ns + 999999u) / 1000000u));
}
#else
void w2c_eidos_sleep_ns(struct w2c_eidos *e, u64 ns)
{
    struct timespec ts;

    (void)e;
#if defined(__XSDK__)
    /* The console's shortest sleep takes 1 to 2 ms (xsdk docs/PITFALLS.md, "Sleeps"): the pacer's last stretch, which
     * asks for 0.1 ms at a time, ran past the frame's time.  The game has hardware thread 0 to itself, so a short wait
     * returns at once and the pacer looks at the clock again. */
    if (ns < 1000000u) {
        return;
    }
#endif
    ts.tv_sec = (time_t)(ns / 1000000000u);
    ts.tv_nsec = (long)(ns % 1000000000u);
    nanosleep(&ts, NULL);
}
#endif

u32 w2c_eidos_cpu_count(struct w2c_eidos *e)
{
    (void)e;
#if defined(_WIN32)
    {
        SYSTEM_INFO si;

        GetSystemInfo(&si);
        return si.dwNumberOfProcessors > 0 ? si.dwNumberOfProcessors : 1u;
    }
#else
    return 1u;
#endif
}
