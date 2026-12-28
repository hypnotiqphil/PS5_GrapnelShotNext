/* (Grapnel Shot Next, 28/12/2026) std::chrono::steady_clock on the time stamp counter, on the console.

   A clock_gettime is a system call there, 0.886 us each (host/posix/tsc_clock.h). HOS_TSC_CLOCK=1 gives the host's and the game's clock
   the counter instead, and left the renderer's std::chrono::steady_clock where it was. The render thread reads that one 709 times a frame
   in Castle Town, two or three times a job (pc-try/profile/rt_census.c counts them): 0.6 ms of a frame of 17.

   The same reading as QueryPerformanceCounter's (hos_tsc_clk): it starts at CLOCK_MONOTONIC's time and keeps its rate to a few parts in a
   million, so a time taken before the switch and one after it are of one clock. No wait is handed such a time as it is: libc++'s waits
   until a steady_clock time take what is left of it and wait for that on the system's own clock (__condition_variable/condition_variable.h
   without _LIBCPP_HAS_COND_CLOCKWAIT, which this system does not have; tests/test_ps5_steady_clock.py looks).

   Linked with --wrap of steady_clock::now (builder/crates/build-compile/src/ps5.rs). HOOKSHOT_PS5_STEADY_TSC=0: a system call each, as before */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "tsc_clock.h"

extern volatile int hos_tsc_qpc;   /* (host/posix/ps5_platform.c: the counter is measured, set once) */
extern HosTscClock hos_tsc_clk;
int hos_ps5_steady_tsc(void);

/* what the C++ function returns is one 64-bit count of nanoseconds, in a register like any integer */
int64_t __real__ZNSt3__16chrono12steady_clock3nowEv(void);
int64_t __wrap__ZNSt3__16chrono12steady_clock3nowEv(void);

int hos_ps5_steady_tsc(void) {
    static int known;   /* (0: not asked yet, 1: by the counter, 2: by the system) */
    int k = __atomic_load_n(&known, __ATOMIC_RELAXED);
    if (__builtin_expect(!k, 0)) {
        if (!__atomic_load_n(&hos_tsc_qpc, __ATOMIC_ACQUIRE)) return 0;   /* (before the settings are read: the system's) */
        const char *e = getenv("HOOKSHOT_PS5_STEADY_TSC");
        k = e && !strcmp(e, "0") ? 2 : 1;
        __atomic_store_n(&known, k, __ATOMIC_RELAXED);
    }
    return k == 1;
}

int64_t __wrap__ZNSt3__16chrono12steady_clock3nowEv(void) {
    if (__builtin_expect(hos_ps5_steady_tsc() && __atomic_load_n(&hos_tsc_qpc, __ATOMIC_ACQUIRE), 1))
        return hos_tsc_clock_ns(&hos_tsc_clk, __builtin_ia32_rdtsc());
    return __real__ZNSt3__16chrono12steady_clock3nowEv();
}
