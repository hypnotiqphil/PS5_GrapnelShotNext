"""The console's driver gets its memory in pieces when it is free in pieces, and what the renderer can do without is refused, not the
title's end (host/posix/ps5_heap_pieces.c, ps5_platform.c's wraps; no game, no console).

In the house of skulltulas at Kakariko (run of 27b4aad7 on the PS5, 26/12/2026) 291 MiB were free in 771 pieces, the largest 2 MiB, and
a render target of 9 MB was not made: the driver takes 2 MiB and more in one piece, or in parts of 2 MiB at places of 2 MiB. On the way
to Death Mountain an allocation of 128 MiB with 228 MiB free ended the title, whose floor is 192. The wraps and the pieces are the
source's; the kernel (units of 64 KiB with an owner, an address map) and the driver's own two ways (read off its machine code,
radv_ps5_memory_alloc and _free in the kit's libvulkan) are a model's.

python -I -B tests/test_ps5_memory_pieces.py [--cc clang]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "clang"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block, between

MODEL = r"""
#include <assert.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps5.h"
#define MIB ((uint64_t)1 << 20)
#define UNIT ((uint64_t)1 << 16)
#define UNITS 16384            /* (1 GiB of direct memory) */
#define TOTAL ((int64_t)UNITS << 16)
#define VA0 ((uintptr_t)0x4000000000)
#define VAUNITS (1 << 20)      /* (64 GiB of addresses: none is used twice) */
static int owner[UNITS];       /* 0: free; else the allocation's number */
static int allocations, va[VAUNITS];   /* (an address' unit: the direct memory's unit + 1) */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
int64_t hos_ps5_free_estimate;
static __thread int me;
static int tids;
int hos_ps5_tid(void) { if (!me) me = __atomic_add_fetch(&tids, 1, __ATOMIC_RELAXED); return me; }
static char trail[4000];
void hos_ps5_trail(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(trail, sizeof trail, f, a); va_end(a); }
static uint64_t free_units(uint64_t *largest) {
    uint64_t n = 0, run = 0, most = 0;
    for (int u = 0; u < UNITS; u++) { if (owner[u]) run = 0; else n++, run++; if (run > most) most = run; }
    if (largest) *largest = most;
    return n;
}
static int measures;   /* (each a call to the console's kernel for every free piece) */
int hos_ps5_memory_free(uint64_t *direct, uint64_t *flexible, uint64_t *largest) {
    __atomic_add_fetch(&measures, 1, __ATOMIC_RELAXED);
    pthread_mutex_lock(&mu);
    *direct = free_units(largest) * UNIT / MIB, *flexible = 100;
    pthread_mutex_unlock(&mu);
    return 1;
}
static int32_t kernel_allocate(int64_t lo, int64_t hi, size_t length, size_t align, int64_t *start) {
    const uint64_t n = (length + UNIT - 1) / UNIT, step = align > UNIT ? align / UNIT : 1;
    int32_t r = (int32_t)0x8002000c;
    pthread_mutex_lock(&mu);
    for (uint64_t u = 0; u + n <= (uint64_t)hi / UNIT && r; u += step) {
        uint64_t k = 0;
        while (k < n && !owner[u + k]) k++;
        if (k < n) continue;
        allocations++;
        for (k = 0; k < n; k++) owner[u + k] = allocations;
        *start = (int64_t)(u * UNIT), r = 0;
    }
    pthread_mutex_unlock(&mu);
    if (!r) __atomic_fetch_sub(&hos_ps5_free_estimate, (int64_t)length, __ATOMIC_RELAXED);
    return r;
}
static int32_t release_counted(int64_t start, size_t length) {
    pthread_mutex_lock(&mu);
    for (uint64_t u = start / UNIT; u < (start + length + UNIT - 1) / UNIT; u++) assert(owner[u]), owner[u] = 0;
    pthread_mutex_unlock(&mu);
    __atomic_fetch_add(&hos_ps5_free_estimate, (int64_t)length, __ATOMIC_RELAXED);
    return 0;
}
static int32_t direct_counted(int64_t lo, int64_t hi, size_t length, size_t align, int32_t type, int64_t *start) {
    assert(type == 12);
    return kernel_allocate(lo, hi, length, align, start);
}
int32_t hos_ps5_piece_take(int64_t end, size_t length, size_t align, int32_t type, int64_t *start) { return direct_counted(0, end, length, align, type, start); }
int32_t hos_ps5_piece_give(int64_t start, size_t length) { return release_counted(start, length); }
uint64_t hos_ps5_piece_largest(void) { uint64_t l; pthread_mutex_lock(&mu); free_units(&l); pthread_mutex_unlock(&mu); return l * UNIT; }
/* an address given is where it goes when nothing is there (flags 0: else the next free place); FIXED: over what is there */
static int elsewhere;
int32_t __real_sceKernelMapDirectMemory(void **address, size_t length, int prot, int flags, int64_t start, size_t align) {
    assert(prot == 0x33 && !((uintptr_t)*address & (align - 1)) && !(start & (UNIT - 1)));
    uint64_t at = ((uintptr_t)*address - VA0) / UNIT, n = (length + UNIT - 1) / UNIT;
    pthread_mutex_lock(&mu);
    if (elsewhere && !(flags & 0x10) && !--elsewhere) at += 4096;
    for (uint64_t k = 0; k < n; k++) {
        assert(owner[start / UNIT + k]);   /* (mapped: allocated) */
        assert((flags & 0x10) || !va[at + k]);
        va[at + k] = (int)(start / UNIT + k) + 1;
    }
    pthread_mutex_unlock(&mu);
    *address = (void *)(VA0 + at * UNIT);
    return 0;
}
static void unmap(void *address, size_t length) {
    pthread_mutex_lock(&mu);
    for (uint64_t k = 0; k < (length + UNIT - 1) / UNIT; k++) va[((uintptr_t)address - VA0) / UNIT + k] = 0;
    pthread_mutex_unlock(&mu);
}
int32_t hos_ps5_piece_map(void **address, size_t length, int prot, int flags, int64_t start, size_t align) {
    return __real_sceKernelMapDirectMemory(address, length, prot, flags, start, align);
}
void hos_ps5_piece_unmap(void *address, size_t length, int reserve) { unmap(address, length); }
static __thread jmp_buf *stopped;   /* (the title's end) */
#define abort() longjmp(*stopped, 1)
void hos_ps5_memory_where(char *b, size_t n, uint64_t used) { if (n) *b = 0; }
uint64_t hos_ps5_memory_total_mb(void) { return TOTAL / MIB; }
static int32_t hos_heap_pieces_after_refusal_(int32_t r, int64_t a, int64_t b, size_t l, size_t al, int32_t t, int64_t *s) {
    return hos_heap_pieces_after_refusal(r, a, b, l, al, t, s);
}
"""

MAIN = r"""
/* ---- the driver's two ways (radv_ps5_memory_alloc), and its giving back (radv_ps5_memory_free) ---- */
struct mem { uintptr_t addr; size_t size; int64_t start; int n; struct { int64_t start; size_t at, size; } part[256]; };
static uintptr_t region = VA0;
static int driver_alloc(size_t size, struct mem *m) {
    memset(m, 0, sizeof *m);
    size = (size + 0x3fff) & ~(size_t)0x3fff;
    const size_t align = size >= 2 * MIB ? 2 * MIB : UNIT;
    const uintptr_t hint = __atomic_fetch_add(&region, (size + 2 * MIB - 1) & ~(2 * MIB - 1), __ATOMIC_RELAXED);
    m->size = size;
    if (__wrap_sceKernelAllocateDirectMemory(0, TOTAL, size, align, 12, &m->start) == 0) {
        void *p = (void *)hint;
        if (__wrap_sceKernelMapDirectMemory(&p, size, 0x33, 0, m->start, align) == 0 && p == (void *)hint) return m->addr = hint, 1;
        __wrap_sceKernelReleaseDirectMemory(m->start, size);
        return 0;
    }
    if (size <= 2 * MIB) return 0;
    size = (size + 2 * MIB - 1) & ~(size_t)(2 * MIB - 1);
    size_t off = 0;
    while (off < size && m->n < 256) {
        uint64_t most = 0;
        pthread_mutex_lock(&mu);
        for (int u = 0; u < UNITS; u += 32) {
            uint64_t k = 0;
            while (u + k < UNITS && !owner[u + k]) k++;
            if (k > most) most = k;
        }
        pthread_mutex_unlock(&mu);
        size_t part = (most * UNIT) & ~(size_t)(2 * MIB - 1);
        if (part > size - off) part = size - off;
        int64_t start;
        if (!part || __wrap_sceKernelAllocateDirectMemory(0, TOTAL, part, 2 * MIB, 12, &start)) break;
        void *p = (void *)(hint + off);
        assert(__wrap_sceKernelMapDirectMemory(&p, part, 0x33, 0, start, 2 * MIB) == 0);
        m->part[m->n].start = start, m->part[m->n].at = off, m->part[m->n++].size = part, off += part;
    }
    if (off == size) return m->addr = hint, 1;
    for (int i = 0; i < m->n; i++) unmap((void *)(hint + m->part[i].at), m->part[i].size), __wrap_sceKernelReleaseDirectMemory(m->part[i].start, m->part[i].size);
    m->n = 0;
    return 0;
}
static void driver_free(struct mem *m) {
    if (m->n)
        for (int i = 0; i < m->n; i++) unmap((void *)(m->addr + m->part[i].at), m->part[i].size), __wrap_sceKernelReleaseDirectMemory(m->part[i].start, m->part[i].size);
    else unmap((void *)m->addr, m->size), assert(__wrap_sceKernelReleaseDirectMemory(m->start, m->size) == 0);
}
/* the renderer's allocator (vk_vma.cpp allocate_by_room) */
static int renderer_alloc(size_t size, struct mem *m, int *said) {
    int slot = hos_ps5_ask(0), r = driver_alloc(size, m), s = hos_ps5_ask_end(slot);
    if (!r && !(s & HOS_ASK_REFUSED)) slot = hos_ps5_ask(1), r = driver_alloc(size, m), s |= hos_ps5_ask_end(slot);
    if (said) *said = s;
    return r;
}
/* a block is whole: each of its units at an address of its own, no unit twice */
static void whole(struct mem *m) {
    static __thread char seen[UNITS];
    memset(seen, 0, sizeof seen);
    for (size_t k = 0; k < m->size / UNIT; k++) {
        const int u = va[(m->addr - VA0) / UNIT + k] - 1;
        assert(u >= 0 && owner[u] && !seen[u]);
        seen[u] = 1;
    }
}
/* the free memory of that house: `free_mib` in pieces of 64 KiB to `most` units, none at a place of 2 MiB that holds one */
static void in_pieces(uint64_t free_mib, unsigned most) {
    memset(owner, 0, sizeof owner), memset(va, 0, sizeof va);
    for (int u = 0; u < UNITS; u++) owner[u] = -1;
    uint64_t left = free_mib * MIB / UNIT;
    unsigned seed = 5;
    for (int u = 3; u + 40 < UNITS && left;) {
        unsigned n = 1 + rand_r(&seed) % most;
        if (n > left) n = (unsigned)left;
        for (unsigned k = 0; k < n; k++)
            if ((u + k) % 32) owner[u + k] = 0, left--;
        u += (int)n + 1 + (int)(rand_r(&seed) % 3);
    }
    hos_ps5_free_estimate = (int64_t)(free_units(NULL) * UNIT);
}
static void *many(void *arg) {
    unsigned seed = (unsigned)(uintptr_t)arg;
    static __thread struct mem m[6];
    int have[6] = {0};
    for (int k = 0; k < 400; k++) {
        const int i = (int)(rand_r(&seed) % 6);
        if (have[i]) whole(&m[i]), driver_free(&m[i]), have[i] = 0;
        else if ((have[i] = renderer_alloc((1 + rand_r(&seed) % 90) * UNIT, &m[i], NULL))) whole(&m[i]);
    }
    for (int i = 0; i < 6; i++) if (have[i]) whole(&m[i]), driver_free(&m[i]);
    return NULL;
}

static uint64_t now;
static uint64_t clock_ms(void) { return now; }

int main(void) {
    static struct mem a, b;
    int said = 0;
    uint64_t largest;
    setvbuf(stdout, NULL, _IONBF, 0);
    setenv("HOOKSHOT_PS5_MEMORY_FLOOR_MB", "192", 1), setenv("HOOKSHOT_PS5_HEAP_PIECES_KB", "1024", 1);
    /* 1: the render target of that house. As it was: not made */
    in_pieces(291, 24);
    const uint64_t before = free_units(&largest);
    printf("free: %llu MiB, the largest piece %llu KiB\n", (unsigned long long)(before * UNIT / MIB), (unsigned long long)(largest * 64));
    const size_t target = 1552ull * 1552 * 4 & ~(size_t)(UNIT - 1);
    assert(!driver_alloc(target, &a) && free_units(NULL) == before);
    /* and now: made of pieces, every unit its own, and all back after */
    assert(renderer_alloc(target, &a, &said) && said == (HOS_ASK_PIECES | HOS_ASK_MADE));
    whole(&a);
    printf("%s\n", trail);
    /* a part of it bound at another place (a sparse bind: fixed, 64 KiB steps) shows the same units */
    void *p = (void *)(VA0 + 900000 * UNIT);
    assert(__wrap_sceKernelMapDirectMemory(&p, 11 * UNIT, 0x33, 0x10, a.start + 7 * (int64_t)UNIT, UNIT) == 0);
    for (int k = 0; k < 11; k++) assert(va[900000 + k] == va[(a.addr - VA0) / UNIT + 7 + k]);
    unmap(p, 11 * UNIT);
    p = (void *)(VA0 + 900000 * UNIT);   /* (past its end: no) */
    assert(__wrap_sceKernelMapDirectMemory(&p, 11 * UNIT, 0x33, 0x10, a.start + (int64_t)(a.size - UNIT), UNIT) != 0 && !va[900000]);
    driver_free(&a);
    assert(free_units(NULL) == before);
    for (int k = 0; k < VAUNITS; k++) assert(!va[k]);
    /* the kernel puts a piece elsewhere: nothing stays mapped or taken */
    elsewhere = 3;
    int slot = hos_ps5_ask(1);
    assert(!driver_alloc(target, &a) && !(elsewhere = 0));
    hos_ps5_ask_end(slot);
    assert(free_units(NULL) == before);
    for (int k = 0; k < VAUNITS; k++) assert(!va[k]);
    /* 2: the way to Death Mountain: 128 MiB with 228 free. The renderer's is refused, once for both of the driver's ways, and nothing is
       taken; anyone else's ends the title as before */
    in_pieces(228, 24);
    const uint64_t then = free_units(NULL);
    assert(!renderer_alloc(128 * MIB, &a, &said) && (said & HOS_ASK_REFUSED) && free_units(NULL) == then);
    printf("%s\n", trail);
    jmp_buf end;
    volatile int ended = 0;
    stopped = &end;
    if (!setjmp(end)) driver_alloc(128 * MIB, &a);
    else ended = 1;
    assert(ended && strstr(trail, "at the stop"));
    /* the last 32 MiB over the floor are not the renderer's, the game's and the heap's are */
    in_pieces(230, 24);
    assert(!renderer_alloc(9 * MIB, &a, &said) && (said & HOS_ASK_REFUSED));
    in_pieces(240, 24);
    assert(renderer_alloc(9 * MIB, &a, &said) && !(said & HOS_ASK_REFUSED));
    whole(&a), driver_free(&a);
    /* with too little for a place's textures it asks thousands of times in a row: none of those measures the free pieces again */
    in_pieces(223, 24);
    const int measured = measures;
    for (int k = 0; k < 3000; k++) assert(!renderer_alloc((1 + k % 16) * MIB, &a, &said) && (said & HOS_ASK_REFUSED));
    printf("3000 asks with 223 MiB free: %d measures of the free pieces\n", measures - measured);
    assert(measures == measured);
    /* 3: the heap grows inside the driver's call: its block is the heap's, not refused with the ask, and not the driver's */
    in_pieces(300, 400);
    slot = hos_ps5_ask(0);
    int64_t start = -1;
    const int mapper = hos_heap_mapper_enter();
    assert(hos_ps5_ask_state() == -1);
    assert(__wrap_sceKernelAllocateDirectMemory(0, TOTAL, 16 * MIB, UNIT, 12, &start) == 0);
    hos_heap_mapper_leave(mapper);
    assert(hos_ps5_ask_state() == 0 && hos_ps5_ask_end(slot) == 0 && hos_ps5_ask_state() == -1);
    if (hos_heap_pieces_is(start)) {
        p = (void *)(VA0 + 950000 * UNIT);
        assert(__wrap_sceKernelMapDirectMemory(&p, 16 * MIB, 0x33, 0x10, start, UNIT) == 0);   /* (whole and fixed, as the heap maps it) */
        unmap(p, 16 * MIB);
    }
    assert(__wrap_sceKernelReleaseDirectMemory(start, 16 * MIB) == 0);
    /* 4: eight threads at once, sizes of 64 KiB to 6 MiB; with room for a 2 MiB part here and there */
    in_pieces(420, 60);
    const uint64_t all = free_units(NULL);
    pthread_t t[8];
    for (int i = 0; i < 8; i++) pthread_create(&t[i], NULL, many, (void *)(uintptr_t)(i + 1));
    for (int i = 0; i < 8; i++) pthread_join(t[i], NULL);
    assert(free_units(NULL) == all && hos_ps5_ask_state() == -1);
    for (int k = 0; k < VAUNITS; k++) assert(!va[k]);
    struct hos_heap_pieces_stats s;
    hos_heap_pieces_stats(&s);
    printf("made of pieces for the driver: %llu, now %llu (%llu bytes); refused %llu; not mapped %llu\n", (unsigned long long)s.driver_made,
           (unsigned long long)s.driver_blocks, (unsigned long long)s.driver_bytes, (unsigned long long)s.ask_refused, (unsigned long long)s.map_failed);
    assert(s.driver_made > 300 && !s.driver_blocks && !s.driver_bytes && s.map_failed == 1);
    /* 5: the heap after 23 minutes and 19 places (27/12/2026): 215 MiB free in 1,300 pieces, 9 of them of 1 MiB and more, 16,512 KiB asked for. As it was:
       refused. And now: what the large pieces leave comes in small ones, every unit once; and all back after */
    in_pieces(203, 5);
    for (int k = 0; k < 9; k++) for (int i = 0; i < 22; i++) owner[UNITS - 1000 + k * 40 + i] = 0;   /* (nine of 1,408 KiB) */
    hos_ps5_free_estimate = (int64_t)(free_units(NULL) * UNIT);
    const uint64_t late = free_units(&largest);
    printf("free: %llu MiB, the largest piece %llu KiB\n", (unsigned long long)(late * UNIT / MIB), (unsigned long long)(largest * 64));
    const size_t block = 16512 * 1024;
    for (int small = 0; small < 2; small++) {
        if (small) unsetenv("HOOKSHOT_PS5_HEAP_PIECES_LAST_KB");
        else setenv("HOOKSHOT_PS5_HEAP_PIECES_LAST_KB", "0", 1);
        const int in = hos_heap_mapper_enter();
        start = -1;
        const int32_t r = __wrap_sceKernelAllocateDirectMemory(0, TOTAL, block, UNIT, 12, &start);
        hos_heap_mapper_leave(in);
        printf("%s\n", trail);
        if (!small) { assert(r != 0 && free_units(NULL) == late); continue; }
        assert(r == 0 && hos_heap_pieces_is(start) && free_units(NULL) == late - block / UNIT);
        p = (void *)(VA0 + 970000 * UNIT);
        assert(__wrap_sceKernelMapDirectMemory(&p, block, 0x33, 0x10, start, UNIT) == 0);
        struct mem h = {.addr = VA0 + 970000 * UNIT, .size = block};
        whole(&h);
        unmap(p, block);
        assert(__wrap_sceKernelReleaseDirectMemory(start, block) == 0 && free_units(NULL) == late);
    }
    /* 6: refused all the same: the same answer at once for a quarter of a second, until as much came free, and never for a smaller block */
    assert(!hos_heap_rests(block, clock_ms, 0));
    now = 5000, hos_heap_refused(block, now, 215 * MIB);
    for (int k = 0; k < 1000; k++) assert(hos_heap_rests(block, clock_ms, 215 * MIB) && hos_heap_rests(2 * block, clock_ms, 214 * MIB));
    assert(!hos_heap_rests(block - UNIT, clock_ms, 215 * MIB));                 /* (a smaller one may be had) */
    assert(!hos_heap_rests(block, clock_ms, 215 * MIB + (int64_t)block));       /* (the memory for it came free) */
    now = 5249; assert(hos_heap_rests(block, clock_ms, 215 * MIB));
    now = 5250; assert(!hos_heap_rests(block, clock_ms, 215 * MIB));            /* (asked again) */
    setenv("HOOKSHOT_PS5_HEAP_REST_MS", "0", 1), hos_heap_refused(block, now, 0);
    assert(!hos_heap_rests(block, clock_ms, 0) && hos_heap_rested() == 2001);
    return 0;
}
"""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    host = ROOT / "host/posix"
    platform = (host / "ps5_platform.c").read_text(encoding="utf-8")
    wraps = [block(platform, "int32_t __wrap_sceKernelReleaseDirectMemory("), block(platform, "int32_t __wrap_sceKernelAllocateDirectMemory("),
             block(platform, "int32_t __wrap_sceKernelMapDirectMemory(")]
    vma = (ROOT / "gpu/vk/vk_vma.cpp").read_text(encoding="utf-8")
    refused = between((host / "ps5.h").read_text(encoding="utf-8"), "#define HOS_ASK_REFUSED ", "\n").split()[-1]
    assert f"static constexpr int HOS_ASK_REFUSED = {refused};" in vma, "vk_vma.cpp's copy of ps5.h's number"
    assert "f.vkAllocateMemory = allocate_by_room" in vma
    with tempfile.TemporaryDirectory() as d:
        src, exe = Path(d) / "t.c", Path(d) / "t"
        src.write_text(MODEL + "\n".join(wraps) + MAIN, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-O1", "-g", "-DHOOKSHOT_PS5_HOST_MODEL", "-Wno-unused-function", "-I", str(host), str(src),
                        str(host / "ps5_heap_pieces.c"), "-o", str(exe), "-pthread"], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(r.stdout.strip(), r.stderr[-600:])
        assert r.returncode == 0, r.returncode
    print("ok")


if __name__ == "__main__":
    main()
