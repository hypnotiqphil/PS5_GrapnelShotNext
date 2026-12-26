/* (tests/test_ps5_first_touch.py) host/posix/ps5_window.c over a model of the console's kernel: direct memory is a file in
   memory whose units come back with what they held, a map of it is a shared mapping, a reservation is a mapping nobody may
   touch, and a first touch is a real SIGSEGV answered by the window's own handler. The model calls a hook right after it has
   mapped a unit read-write at its place in the window, so that another thread's access can be placed there and not left to
   chance. The write-watch table's parts (host/posix/ps5_dirty_part.h) the same way. */
#define _GNU_SOURCE
#define HOOKSHOT_PS5_HOST_MODEL 1
#include "../host/posix/ps5_window.c"
#include "../host/posix/ps5_dirty_part.h"

#include <signal.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <sys/syscall.h>

#define DIRECT ((int64_t)1 << 30)
#define HELD 0xA5A5A5A5A5A5A5A5ull   /* what the direct memory "last held" */
static int direct_fd;
static uint8_t taken[DIRECT >> UNIT_SHIFT];
static int taken_lock;
static uint8_t prot_at[(uint64_t)8 << 30 >> UNIT_SHIFT];   /* (the window's units: the model's answer to a protection query) */
static void (*volatile mapped_hook)(uint8_t *unit);   /* (read from the fault handler) */
static unsigned maps_aside;
static uint8_t *table;   /* a write-watch table of 32 parts */
#define TABLE_PARTS 32
void hos_ps5_dirty_aside(void *at) { __atomic_store_n(&dirty_aside, (uint8_t *)at, __ATOMIC_RELEASE); }
static volatile unsigned way_back_ns;   /* (a map's way back to its caller: other threads may use the unit already) */

static int posix_prot(int p) { return (p & 1 ? PROT_READ : 0) | (p & 2 ? PROT_WRITE : 0); }
static void note_prot(void *at, size_t n, int p) {
    if (guest_hi && (uint64_t)(uintptr_t)at >= guest_lo && (uint64_t)(uintptr_t)at < guest_hi)
        for (size_t k = 0; k < n; k += UNIT) __atomic_store_n(&prot_at[((uint64_t)(uintptr_t)at + k - guest_lo) >> UNIT_SHIFT], (uint8_t)p, __ATOMIC_RELEASE);
}
int64_t sceKernelGetDirectMemorySize(void) { return DIRECT; }
int32_t sceKernelAllocateDirectMemory(int64_t lo, int64_t hi, size_t n, size_t align, int type, int64_t *start) {
    (void)lo, (void)hi, (void)align, (void)type;
    const size_t want = n >> UNIT_SHIFT, all = (size_t)(DIRECT >> UNIT_SHIFT);
    int32_t r = 12;
    while (__atomic_exchange_n(&taken_lock, 1, __ATOMIC_ACQUIRE)) sched_yield();
    for (size_t at = 0, run = 0; at < all; at++) {
        run = taken[at] ? 0 : run + 1;
        if (run < want) continue;
        for (size_t k = 0; k < want; k++) taken[at - k] = 1;
        *start = (int64_t)(at + 1 - want) << UNIT_SHIFT;
        r = 0;
        break;
    }
    __atomic_store_n(&taken_lock, 0, __ATOMIC_RELEASE);
    return r;
}
int32_t sceKernelReleaseDirectMemory(int64_t start, size_t n) {
    for (size_t k = 0; k < n >> UNIT_SHIFT; k++) __atomic_store_n(&taken[(start >> UNIT_SHIFT) + (int64_t)k], 0, __ATOMIC_RELEASE);
    return 0;
}
int32_t sceKernelMapDirectMemory(void **at, size_t n, int prot, int flags, int64_t start, size_t align) {
    (void)align;
    void *p = mmap(*at, n, posix_prot(prot), MAP_SHARED | (flags & PS5_KERNEL_MAP_FIXED ? MAP_FIXED : 0), direct_fd, start);
    if (p == MAP_FAILED) return errno;
    note_prot(p, n, prot);
    *at = p;
    const uint64_t a = (uint64_t)(uintptr_t)p;
    if (scratch_base && a >= (uint64_t)(uintptr_t)scratch_base && a < (uint64_t)(uintptr_t)scratch_base + GIBS * UNIT)
        __atomic_add_fetch(&maps_aside, 1, __ATOMIC_RELAXED);
    const uint64_t t = (uint64_t)(uintptr_t)table;
    if (((guest_hi && a >= guest_lo && a < guest_hi) || (t && a >= t && a < t + TABLE_PARTS * DIRTY_PART)) && (prot & PS5_KERNEL_PROT_CPU_WRITE)) {
        if (mapped_hook) mapped_hook(p);
        for (const uint64_t t0 = now_ns(), wait = way_back_ns; now_ns() - t0 < wait;) {}
    }
    return 0;
}
int32_t sceKernelReserveVirtualRange(void **at, size_t n, int flags, size_t align) {
    (void)align;
    void *p = mmap(*at, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | (flags & PS5_KERNEL_MAP_FIXED ? MAP_FIXED : 0), -1, 0);
    if (p == MAP_FAILED) return errno;
    note_prot(p, n, 0);
    *at = p;
    return 0;
}
int32_t sceKernelMunmap(void *at, size_t n) { return munmap(at, n) ? errno : 0; }
int32_t sceKernelMprotect(const void *at, size_t n, int prot) {
    if (mprotect((void *)(uintptr_t)at, n, posix_prot(prot))) return errno;
    note_prot((void *)(uintptr_t)at, n, prot);
    return 0;
}
int32_t sceKernelQueryMemoryProtection(void *at, void **s, void **e, uint32_t *prot) {
    const uint64_t u = ((uint64_t)(uintptr_t)at - guest_lo) >> UNIT_SHIFT;
    *s = (void *)(uintptr_t)(guest_lo + (u << UNIT_SHIFT)), *e = (uint8_t *)*s + UNIT;
    *prot = __atomic_load_n(&prot_at[u], __ATOMIC_ACQUIRE);
    return 0;
}
int sceKernelDebugOutText(int channel, const char *text) { (void)channel, (void)text; return 0; }
int ps5_vrange_reserve(size_t n, void *hint, size_t align, void **base) {
    (void)hint;
    uint8_t *p = mmap(NULL, n + align, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) return errno;
    *base = (void *)(((uintptr_t)p + align - 1) & ~(uintptr_t)(align - 1));
    return 0;
}
int ps5_vrange_reserve_at(void *at, size_t n) {
    void *p = mmap(at, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    return p == at ? 0 : PS5_SHM_NO_PLACE;
}
int ps5_vrange_release(void *at, size_t n) { return munmap(at, n); }

static void on_fault(int sig, siginfo_t *info, void *context) {
    (void)sig;
    const ucontext_t *c = context;
    const int saved = errno;
    const uintptr_t a = (uintptr_t)info->si_addr, t = (uintptr_t)table;
    if (t && a >= t && a < t + TABLE_PARTS * DIRTY_PART) {
        if (!dirty_part_back(table, (a - t) / DIRTY_PART)) _exit(8);
        errno = saved;
        return;
    }
    if (!hos_ps5_guest_fault2(info->si_addr, (c->uc_mcontext.gregs[REG_ERR] & 2) != 0)) {
        static const char said[] = "a fault nobody answered\n";
        if (write(2, said, sizeof said - 1)) {}
        _exit(9);
    }
    errno = saved;
}

/* ---- one thread's access placed right after another's map ---- */
static struct { uint64_t *read_at, *write_at; uint64_t value, seen; int go, done; } other;
static void *other_main(void *arg) {
    (void)arg;
    for (;;) {
        while (!__atomic_load_n(&other.go, __ATOMIC_ACQUIRE)) sched_yield();
        if (other.go < 0) return NULL;
        other.seen = __atomic_load_n(other.read_at, __ATOMIC_RELAXED);
        __atomic_store_n(other.write_at, other.value, __ATOMIC_RELAXED);
        __atomic_store_n(&other.go, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&other.done, 1, __ATOMIC_RELEASE);
    }
}
static uint8_t *volatile hook_unit;   /* the unit hook_one acts in */
static uint64_t placed, stale;
static void run_other(uint8_t *unit) {
    other.read_at = (uint64_t *)(unit + 0x2000), other.write_at = (uint64_t *)(unit + 0x4008), other.value = 0x1122334455667788ull;
    other.done = 0;
    __atomic_store_n(&other.go, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&other.done, __ATOMIC_ACQUIRE)) sched_yield();
    placed++, stale += other.seen != 0;
}
static void hook_one(uint8_t *unit) { if (unit == hook_unit) run_other(unit); }
static void hook_all(uint8_t *unit) { run_other(unit); }
/* the memory holds the other thread's word, the toucher's (when it has one) and zeros */
static int right(const uint8_t *at, size_t bytes, uint64_t mine_at, uint64_t mine) {
    const uint64_t *w = (const uint64_t *)at;
    for (size_t i = 0; i < bytes / 8; i++) {
        const uint64_t want = i == 0x4008 / 8 ? 0x1122334455667788ull : mine && i == mine_at / 8 ? mine : 0;
        if (w[i] != want) return 0;
    }
    return 1;
}
static int unit_right(const uint8_t *unit, uint64_t mine_at, uint64_t mine) { return right(unit, UNIT, mine_at, mine); }

/* ---- many threads into the same new units at once ---- */
enum { THREADS = 8, UNITS = 1500 };
static uint8_t *many_at;
static int ready[UNITS];
static uint64_t bad_reads;
static void *many_main(void *arg) {
    const unsigned me = (unsigned)(uintptr_t)arg;
    uint32_t dice = 2463534242u + me * 7919u;
    for (unsigned u = 0; u < UNITS; u++) {
        uint64_t *const w = (uint64_t *)(many_at + (uint64_t)u * UNIT);
        __atomic_add_fetch(&ready[u], 1, __ATOMIC_ACQ_REL);
        while (__atomic_load_n(&ready[u], __ATOMIC_ACQUIRE) < THREADS) __builtin_ia32_pause();
        dice ^= dice << 13, dice ^= dice >> 17, dice ^= dice << 5;
        for (const uint64_t t0 = now_ns(), wait = dice % 200000u; now_ns() - t0 < wait;) {}   /* (over the time a unit takes) */
        for (size_t i = me; i < UNIT / 8; i += 64) {   /* (eight words of every 512 bytes: this thread's one) */
            /* (written first: a unit read first is behind the shared zeros, whose way out of them never lost anything) */
            __atomic_store_n(&w[i], (uint64_t)u << 32 | (uint64_t)me << 16 | i, __ATOMIC_RELAXED);
            if (__atomic_load_n(&w[i + 32], __ATOMIC_RELAXED) != 0) __atomic_add_fetch(&bad_reads, 1, __ATOMIC_RELAXED);   /* (nobody's) */
        }
    }
    return NULL;
}

int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "placed";
    alarm(60);
    direct_fd = (int)syscall(SYS_memfd_create, "direct", 0u);
    if (direct_fd < 0 || ftruncate(direct_fd, DIRECT)) return 2;
    {   /* (the first 256 MiB held something) */
        uint64_t *p = mmap(NULL, (size_t)256 << 20, PROT_READ | PROT_WRITE, MAP_SHARED, direct_fd, 0);
        if (p == MAP_FAILED) return 2;
        for (size_t i = 0; i < ((size_t)256 << 20) / 8; i++) p[i] = HELD;
        munmap(p, (size_t)256 << 20);
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault, sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL), sigaction(SIGBUS, &sa, NULL);
    setenv("HOOKSHOT_PS5_FAULT_KB", "64", 1);
    if (!hos_ps5_guest_reserve(0x7C00000000ull, (uint64_t)8 << 30)) return printf("no window\n"), 2;
    hos_ps5_guest_settings();
    uint8_t *const window = (uint8_t *)(uintptr_t)guest_lo;

    if (!strcmp(what, "placed")) {
        pthread_t t;
        pthread_create(&t, NULL, other_main, NULL);
        unsigned lost_touch = 0, lost_read = 0, lost_commit = 0, lost_pin = 0;
        const unsigned rounds = 50;
        for (unsigned k = 0; k < rounds; k++) {   /* a first write */
            hook_unit = window + ((uint64_t)k + 16) * UNIT, mapped_hook = hook_one;
            *(volatile uint64_t *)(hook_unit + 0x100) = 77;
            mapped_hook = NULL;
            lost_touch += !unit_right(hook_unit, 0x100, 77);
        }
        const uint64_t stale_touch = stale;
        for (unsigned k = 0; k < rounds; k++) {   /* a first read (the shared zeros), then the first write */
            hook_unit = window + ((uint64_t)k + 200) * UNIT;
            const uint64_t first = *(volatile uint64_t *)(hook_unit + 0x100);
            mapped_hook = hook_one;
            *(volatile uint64_t *)(hook_unit + 0x100) = 77;
            mapped_hook = NULL;
            lost_read += first != 0 || !unit_right(hook_unit, 0x100, 77);
        }
        for (unsigned k = 0; k < rounds; k++) {   /* a range backed for a file's read: the units at its ends are shared */
            uint8_t *const at = window + (400 + (uint64_t)k * 8) * UNIT;
            for (int end = 0; end < 2; end++) {
                hook_unit = end ? at + 4 * UNIT : at, mapped_hook = hook_one;
                if (end) at[0] = 1;   /* (the other end is backed already, by its own touch) */
                uint8_t *const from = at + (end ? UNIT : 0) + 0x8000;
                if (hos_ps5_guest_commit(from, (size_t)(at + 4 * UNIT + 0x1000 - from))) return printf("a commit refused\n"), 2;
                mapped_hook = NULL;
                lost_commit += !unit_right(hook_unit, 0, 0);
                if (!end && hos_ps5_guest_decommit(at, 5 * UNIT)) return 2;
            }
        }
        placed = 0;
        for (unsigned k = 0; k < rounds; k++) {   /* a range the renderer takes over while the game writes into it */
            uint8_t *const at = window + (1000 + (uint64_t)k * 4) * UNIT;
            mapped_hook = hook_all;
            if (hos_ps5_guest_pin(at, 3 * UNIT)) return printf("a pin refused\n"), 2;
            mapped_hook = NULL;
            for (int i = 0; i < 3; i++) lost_pin += !unit_right(at + i * UNIT, 0, 0);
        }
        const int all_placed = placed == 3 * rounds;
        __atomic_store_n(&other.go, -1, __ATOMIC_RELEASE);
        pthread_join(t, NULL);
        const unsigned lost = lost_touch + lost_read + lost_commit + lost_pin;
        printf("placed: of %u first writes %u lost the other thread's word, %llu showed old data; after a first read %u; commits' ends "
               "%u of %u; pins %u of %u; units zeroed aside %u\n",
               rounds, lost_touch, (unsigned long long)stale_touch, lost_read, lost_commit, 2 * rounds, lost_pin, 3 * rounds, maps_aside);
        return !all_placed ? 3 : lost || stale ? 1 : 0;
    }
    if (!strcmp(what, "table")) {
        void *m = NULL;
        if (ps5_vrange_reserve(TABLE_PARTS * DIRTY_PART, NULL, UNIT, &m)) return 2;
        table = m;
        pthread_t t;
        pthread_create(&t, NULL, other_main, NULL);
        unsigned lost = 0;
        for (unsigned k = 0; k < TABLE_PARTS; k++) {
            hook_unit = table + k * DIRTY_PART, mapped_hook = hook_one;
            *(volatile uint64_t *)(hook_unit + 0x20100) = 77;
            mapped_hook = NULL;
            lost += !right(hook_unit, DIRTY_PART, 0x20100, 77);
        }
        __atomic_store_n(&other.go, -1, __ATOMIC_RELEASE);
        pthread_join(t, NULL);
        printf("table: of %d parts %u lost another thread's mark, %llu showed old marks\n", TABLE_PARTS, lost, (unsigned long long)stale);
        return placed != TABLE_PARTS || dirty_backed_parts != TABLE_PARTS ? 3 : lost || stale ? 1 : 0;
    }
    if (!strcmp(what, "many")) {
        many_at = window + (uint64_t)4000 * UNIT, way_back_ns = 5000;
        pthread_t t[THREADS];
        for (unsigned k = 0; k < THREADS; k++) pthread_create(&t[k], NULL, many_main, (void *)(uintptr_t)k);
        for (unsigned k = 0; k < THREADS; k++) pthread_join(t[k], NULL);
        unsigned lost_units = 0;
        uint64_t lost = 0;
        for (unsigned u = 0; u < UNITS; u++) {
            const uint64_t *const w = (const uint64_t *)(many_at + (uint64_t)u * UNIT);
            const uint64_t before_unit = lost;
            for (size_t i = 0; i < UNIT / 8; i++) lost += w[i] != (i % 64 < THREADS ? (uint64_t)u << 32 | (uint64_t)(i % 64) << 16 | i : 0);
            lost_units += lost != before_unit;
        }
        struct hos_ps5_guest_stats s;
        hos_ps5_guest_stats(&s);
        printf("many: %d threads into %d new units: %llu words wrong in %u units, %llu reads of old data; a first touch %.1f us in the "
               "middle of %llu\n", THREADS, UNITS, (unsigned long long)lost, lost_units, (unsigned long long)bad_reads,
               s.faults ? (double)s.fault_ns / (double)s.faults / 1e3 : 0.0, (unsigned long long)s.faults);
        return lost || bad_reads ? 1 : 0;
    }
    return 2;
}
