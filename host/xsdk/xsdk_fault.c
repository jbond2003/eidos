/*
 * A CPU fault's report in the log, then the title ends.
 *
 * xsdk at the pinned commit has no fault handler: after a bad pointer the log
 * just stops and the console goes back to the dashboard a second or two later.
 * The kernel's hook and the layouts below are what xsdk's probe found on a
 * console (xsdk docs/HARDWARE.md, "How the kernel hands a title its faults,
 * milestone 40's probe"; tests/probe_fault.c): RtlSetVectoredExceptionHandler
 * is xboxkrnl's ordinal 0x36D, taken as (handler, handler); the handler gets a
 * pointer to two words, the exception record and the register context, and
 * XamLoaderTerminateTitle from the handler ends the title.  A stack overflow
 * never reaches a handler (the console hangs).
 *
 * The addresses are named on the PC: powerpc-xsdk-elf-addr2line -f -e default.
 */
#include <stdbool.h>
#include <stdint.h>

#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/thread.h"

#include "xsdk_host.h"

enum {
    ORDINAL_SET_HANDLER = 0x36D,
    /* the context (the probe's table) */
    CTX_IAR = 0x008,
    CTX_LR = 0x00C,
    CTX_CTR = 0x010,
    CTX_GPR = 0x018,            /* r0 to r31, 64 bits each */
    PCR_STACK_BASE = 0x70,      /* the thread's stack: its high end, then its low (r13 is the PCR) */
    PCR_STACK_END = 0x74,
    WALK_FRAMES = 24
};

typedef uint32_t (*SetHandler)(uint32_t first, uint32_t handler);

static uint32_t g_in;

static uint32_t word(uint32_t address)
{
    return *(const volatile uint32_t *)(uintptr_t)address;
}

static uint32_t gpr(uint32_t context, unsigned r)
{
    return word(context + CTX_GPR + r * 8u + 4u);      /* (the low word) */
}

static int32_t handler(uint32_t pointers, uint32_t second, uint32_t third, uint32_t fourth)
{
    uint32_t record, context, code, params, r1, high, low, i;
    uint32_t pcr;

    (void)second;
    (void)third;
    (void)fourth;
    if (__atomic_exchange_n(&g_in, 1u, __ATOMIC_ACQ_REL) != 0u) {
        XamLoaderTerminateTitle();      /* a fault in the report, or on a second thread */
        return 0;
    }
    record = word(pointers);
    context = word(pointers + 4u);
    code = word(record);
    params = word(record + 0x10u);
    xsdk_log_write("eidos360: FAULT 0x%08X at 0x%08X on hardware thread %u; LR 0x%08X CTR 0x%08X", (unsigned)code,
                   (unsigned)word(record + 0x0Cu), (unsigned)xsdk_thread_hardware_thread(),
                   (unsigned)word(context + CTX_LR), (unsigned)word(context + CTX_CTR + 4u));
    if (code == 0xC0000005u && params >= 2u) {
        xsdk_log_write("eidos360: FAULT a %s of address 0x%08X", word(record + 0x14u) != 0u ? "write" : "read",
                       (unsigned)word(record + 0x18u));
    } else if (params >= 1u) {
        xsdk_log_write("eidos360: FAULT parameter 0x%08X", (unsigned)word(record + 0x14u));
    }
    for (i = 0; i < 32u; i += 8u) {
        xsdk_log_write("eidos360: FAULT r%u: %08X %08X %08X %08X %08X %08X %08X %08X", (unsigned)i,
                       (unsigned)gpr(context, i), (unsigned)gpr(context, i + 1u), (unsigned)gpr(context, i + 2u),
                       (unsigned)gpr(context, i + 3u), (unsigned)gpr(context, i + 4u), (unsigned)gpr(context, i + 5u),
                       (unsigned)gpr(context, i + 6u), (unsigned)gpr(context, i + 7u));
    }
    /* The return addresses up the back chain, while it stays inside this thread's stack (a fiber's stack is the
     * heap's, outside it: then the walk is bounded by the frame count and by word alignment alone, and only goes
     * upwards). */
    r1 = gpr(context, 1u);
    __asm__("mr %0, 13" : "=r"(pcr));
    high = word(pcr + PCR_STACK_BASE);
    low = word(pcr + PCR_STACK_END);
    xsdk_log_write("eidos360: FAULT r1 0x%08X, the thread's stack 0x%08X to 0x%08X", (unsigned)r1, (unsigned)low,
                   (unsigned)high);
    for (i = 0; i < WALK_FRAMES; i++) {
        uint32_t next;

        if (r1 < 0x10000u || (r1 & 3u) != 0u) {
            break;
        }
        next = word(r1);
        if (next <= r1 || next - r1 > 0x100000u) {
            break;
        }
        xsdk_log_write("eidos360: FAULT frame %u: return 0x%08X", (unsigned)i, (unsigned)word(next + 4u));
        r1 = next;
    }
    xsdk_log_write("eidos360: FAULT report done; the title ends");
    XamLoaderTerminateTitle();
    return 0;
}

void host_xsdk_fault_install(void)
{
    HANDLE kernel = 0;
    SetHandler set = NULL;

    if (XexGetModuleHandle("xboxkrnl.exe", &kernel) != 0 ||
        XexGetProcedureAddress(kernel, ORDINAL_SET_HANDLER, (void **)&set) < 0 || set == NULL) {
        xsdk_log_write("eidos360: no fault handler (the kernel's hook was not found)");
        return;
    }
    (void)set((uint32_t)(uintptr_t)handler, (uint32_t)(uintptr_t)handler);
    xsdk_log_write("eidos360: fault handler set");
}
