/* (ps5, 25/12/2026) Direct memory that reads zero from the first moment anybody can reach it.

   The kernel hands direct memory out with what it last held, and a mapping belongs to every thread the moment it is made. Memory
   mapped read-write at its place and zeroed there is therefore wrong for as long as the zeroing takes: a thread that comes to it
   in between takes no fault, reads what was there before, and what it writes is zeroed away behind it. It happened twice at the
   start of the game (20/12 and 25/12/2026, the same registers both times): the game's network library fills a list of names in a
   page of its heap while a thread it has just made takes its first step on a stack in the same 64 KiB. The stack's first touch
   mapped the unit, the list was written into it, the zeroing went over the list, and the next look at it read a null name.

   So the memory is zeroed at an address range of the caller's own first (reserved, used by one thread at a time, nobody else's),
   and mapped at its place after that. Two more calls for each: the map aside, and the reservation laid over it again.
   Safe in a fault handler: kernel calls and a memset of memory that is mapped. tests/test_ps5_first_touch.py */
#ifndef HOOKSHOT_PS5_ZEROED_H
#define HOOKSHOT_PS5_ZEROED_H
#include <ps5platform/kernel.h>
#include <ps5platform/shm.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct ps5_aside {
    int again;   /* the reservation could not be laid over the mapping in one call: unmapped, then reserved again */
    int lost;    /* nor that way: the range may be somebody else's from here on, and must never be mapped over again */
};
/* [start, start + bytes) of direct memory zeroed through `aside`: 0; or the kernel's error, nothing of it mapped there */
static inline int32_t ps5_zero_aside(void *aside, size_t bytes, int64_t start, struct ps5_aside *o) {
    const size_t unit = (size_t)1 << 16;   /* (a reservation's alignment, as the window's) */
    o->again = o->lost = 0;
    void *placed = aside;
    int32_t r = sceKernelMapDirectMemory(&placed, bytes, PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE, PS5_KERNEL_MAP_FIXED, start,
                                         PS5_KERNEL_PAGE_SIZE);
    if (r == 0 && placed != aside) sceKernelMunmap(placed, bytes), r = PS5_SHM_NO_PLACE;
    if (r) return r;
    memset(aside, 0, bytes);
    placed = aside;
    int32_t gone = sceKernelReserveVirtualRange(&placed, bytes, PS5_KERNEL_MAP_FIXED, unit);
    if (gone == 0 && placed != aside) sceKernelMunmap(placed, bytes), gone = PS5_SHM_NO_PLACE;
    if (gone) {
        o->again = 1;
        placed = aside;
        gone = sceKernelMunmap(aside, bytes);
        if (gone == 0) gone = sceKernelReserveVirtualRange(&placed, bytes, PS5_KERNEL_MAP_FIXED, unit);
        if (gone == 0 && placed != aside) sceKernelMunmap(placed, bytes), gone = PS5_SHM_NO_PLACE;
        o->lost = gone != 0;
    }
    return 0;
}
#endif
