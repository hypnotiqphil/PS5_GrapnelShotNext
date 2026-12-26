/* (ps5) The write-watch table's parts, each backed at its first touch (host/posix/ps5_early.c hos_ps5_dirty_fault; a file of its
   own for tests/test_ps5_first_touch.py). A part of 256 KiB holds the marks of 1 GiB of the window. The threads that write into
   that GiB for the first time come to it together, and a mark made while the part was being zeroed at its place was gone: the
   renderer then never heard that those bytes were written, and drew what it had read before. So, since 25/12/2026, a part is
   zeroed at an address of its own first (host/posix/ps5_zeroed.h), given once the settings are read (dirty_aside); before that
   the start has one thread, and the part is zeroed at its place. */
#ifndef HOOKSHOT_PS5_DIRTY_PART_H
#define HOOKSHOT_PS5_DIRTY_PART_H
#include "ps5_zeroed.h"
#include <sched.h>

#define DIRTY_PART ((size_t)1 << 18)
#define DIRTY_PARTS (((size_t)1 << 27) / DIRTY_PART)
static uint8_t dirty_part_backed[DIRTY_PARTS];
static int dirty_lock;
static uint64_t dirty_backed_parts, dirty_refused;
static uint8_t *dirty_aside;   /* DIRTY_PART bytes of address space, used with dirty_lock held; NULL: zeroed at its place */

/* the table's part `part` backed (by this thread or another one): 1, or 0 when no memory was found for it. Nothing here can
   wait on the faulting thread: a spin lock of its own, kernel calls, no log, no heap */
static int dirty_part_back(uint8_t *table, size_t part) {
    int ok = 1;
    while (__atomic_exchange_n(&dirty_lock, 1, __ATOMIC_ACQUIRE)) sched_yield();
    if (!dirty_part_backed[part]) {
        void *want = table + part * DIRTY_PART, *placed = want;
        int64_t start = -1;
        int zeroed = 0;
        int r = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), DIRTY_PART, (size_t)1 << 16, PS5_KERNEL_DIRECT_TYPE_CPU, &start);
        if (r == 0) {
            uint8_t *const aside = __atomic_load_n(&dirty_aside, __ATOMIC_ACQUIRE);
            struct ps5_aside a;
            if (aside && ps5_zero_aside(aside, DIRTY_PART, start, &a) == 0) {
                zeroed = 1;
                if (a.lost) __atomic_store_n(&dirty_aside, NULL, __ATOMIC_RELEASE);
            }
            r = sceKernelMapDirectMemory(&placed, DIRTY_PART, PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE, PS5_KERNEL_MAP_FIXED,
                                         start, PS5_KERNEL_PAGE_SIZE);
            if (r == 0 && placed != want) sceKernelMunmap(placed, DIRTY_PART), r = PS5_SHM_NO_PLACE;
            if (r) sceKernelReleaseDirectMemory(start, DIRTY_PART);
        }
        if (r == 0) {
            if (!zeroed) memset(want, 0, DIRTY_PART);   /* (direct memory comes back with what it held) */
            __atomic_store_n(&dirty_part_backed[part], 1, __ATOMIC_RELEASE);
            __atomic_add_fetch(&dirty_backed_parts, 1, __ATOMIC_RELAXED);
        } else {
            __atomic_add_fetch(&dirty_refused, 1, __ATOMIC_RELAXED);
            ok = 0;
        }
    }
    __atomic_store_n(&dirty_lock, 0, __ATOMIC_RELEASE);
    return ok;
}
#endif
