/* (Grapnel Shot Next, 28/12/2026) The console's display: each picture shown for as many refreshes as the game's frame rate gives it, evenly.
   The rule and why: screen_even.h. Here are the thread that waits for the display's refreshes, the driver's flips on their way to the
   system, and the frame's period for the game (host/nn_vi.c).

   The driver flips a picture (sceVideoOutSubmitFlip) from a thread of its own once the chip has drawn it. That call is wrapped: a picture
   whose turn has not come is kept here, the driver told that it is flipped (it takes a picture's memory back when the display names it or a
   later one, so that stays right), and it goes to the system right after the refresh before its own. Only what waits at the display itself
   is held up so, neither the renderer nor the chip.

   HOOKSHOT_PS5_SCREEN_EVEN: 1 (default) this. 0: each picture as it comes, as before; what the display shows is counted all the same.
   2: the system does it (sceVideoOutSetFlipRate through the driver). Several digits (012): each for 20 s in turn, a line in the log after
   each, to put them side by side in one run.
   HOOKSHOT_PS5_DISPLAY=<w>x<h>@60: the output stays at 59.94 Hz (else the driver sets it to 119.88 where the television takes it).

   Linked with --wrap=sceVideoOutSubmitFlip and --wrap=sceVideoOutIsOutputSupported (builder/crates/build-compile/src/ps5.rs).
   tests/test_ps5_screen.py. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "screen_even.h"

#ifdef __PROSPERO__
#include <pthread_np.h>
#include <sched.h>
#include <sys/cpuset.h>
#include <ps5platform/libc.h>   /* ps5_pthread_setaffinity_np */
extern volatile uint64_t hos_ps5_replay_cpus;   /* host/posix/win32_posix.c: the render thread's core, once it has taken it */
uint64_t hos_ps5_title_cpus(void);              /* host/hos_thread.c */
void hos_ps5_tls_thread_starts(void);           /* host/posix/ps5_tls.c: a host thread's first act */
#endif
void hos_ps5_trail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int64_t hos_now_ns(void);                       /* host/hos_thread.c: the clock the game's frames are paced on */

int32_t __real_sceVideoOutSubmitFlip(int32_t handle, int32_t buffer, uint32_t mode, int64_t argument);
int32_t __wrap_sceVideoOutSubmitFlip(int32_t handle, int32_t buffer, uint32_t mode, int64_t argument);
int32_t __real_sceVideoOutIsOutputSupported(int32_t handle, uint32_t mode, const void *a, const void *b, const void *c);
int32_t __wrap_sceVideoOutIsOutputSupported(int32_t handle, uint32_t mode, const void *a, const void *b, const void *c);
int32_t sceVideoOutWaitVblank(int32_t handle);
int32_t sceVideoOutGetFlipStatus(int32_t handle, uint64_t status[16]);
int wsi_videoout_set_flip_rate(int rate) __attribute__((weak));   /* the driver's: 0 to 2, a flip shows for so many refreshes more */
int hos_ps5_screen_holds(void);
int64_t hos_ps5_screen_period(int64_t period);
void hos_ps5_screen_made(int pictures);
void hos_ps5_screen_behind(int64_t late);

enum { STATUS_WORDS = 16, STATUS_SHOWN = 3, HIGH_FRAME_RATE = 15, LOOKS = 5 };
#ifndef SCREEN_TURN_NS   /* (the test's are shorter) */
#define SCREEN_TURN_NS 20000000000ll
#define SCREEN_SAY_NS 10000000000ll
#endif

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static int state;            /* 0 not started, 1 the thread runs, -1 the driver's calls as they are */
static int32_t output;       /* VideoOut's handle */
static struct screen_even s; /* (under lock, as all of the below) */
static char ways[8] = "1";   /* the setting's digits */
static int way = 1, rate_set;
static uint32_t refused;

static int32_t give(const struct screen_flip *f, int64_t now) {
    const int32_t r = __real_sceVideoOutSubmitFlip(f->handle, f->buffer, f->mode, f->argument);
    if (r) refused++;
    else screen_given(&s, f->argument, now);
    return r;
}
static void give_due(int64_t now, int all) {
    struct screen_flip f;
    while (screen_next(&s, now, all || screen_too_long(&s, now), &f)) give(&f, now);
}

/* off the render thread's core, and before the game's threads when a refresh comes: this one works for some 30 us of 8 ms */
static void place(void) {
#ifdef __PROSPERO__
    static int first, placed;
    if (!first) {
        first = 1;
        int policy = 0;
        struct sched_param p;
        memset(&p, 0, sizeof p);
        int r = pthread_getschedparam(pthread_self(), &policy, &p);
        const int was = p.sched_priority;
        if (!r && was - 40 >= sched_get_priority_min(policy)) p.sched_priority = was - 40, r = pthread_setschedparam(pthread_self(), policy, &p);   /* (less is before) */
        hos_ps5_trail("ps5: screen: its thread's priority %d, %d before (%d)", p.sched_priority, was, r);
    }
    if (placed) return;
    const uint64_t replay = __atomic_load_n(&hos_ps5_replay_cpus, __ATOMIC_ACQUIRE);
    if (!replay) return;
    placed = 1;
    const uint64_t want = hos_ps5_title_cpus() & ~replay;
    if (!want) return;
    cpuset_t w;
    CPU_ZERO(&w);
    for (int i = 0; i < 64; i++)
        if (want >> i & 1) CPU_SET(i, &w);
    ps5_pthread_setaffinity_np(pthread_self(), sizeof w, &w);
#endif
}

static void rest(int64_t ns) {
    const struct timespec t = {0, ns};
    nanosleep(&t, NULL);
}

/* what the pictures did since the last line (under lock; `line` is said after) */
static void sum_up(char *line, size_t room, double seconds) {
    const struct screen_counts *n = &s.n;
    snprintf(line, room,
             "ps5: screen: %.1f s, a refresh every %.4f ms; pictures shown for 1 refresh %u, for 2 %u, 3 %u, 4 %u, 5 %u, more %u; %s, for %d at the "
             "least; held %u (%.2f ms each), late %u, their refresh missed %u, let go %u, refused %u; ready %.2f ms before their refresh, %.2f "
             "at the least; the game's frames moved %.2f ms; too late under %.2f ms, its word %d behind",
             seconds, (double)s.refresh / 1e6, n->stood[0], n->stood[1], n->stood[2], n->stood[3], n->stood[4], n->stood[5],
             way == 0 ? "each as it comes" : way == 2 ? "the system's flip rate" : "held until their refresh", s.least, n->held,
             n->held ? (double)n->held_ns / n->held / 1e6 : 0, n->late, n->missed, n->forced, refused,
             n->spares ? (double)n->spare_ns / n->spares / 1e6 : 0, n->spares ? (double)n->least_spare / 1e6 : 0, (double)n->later_ns / 1e6,
             (double)s.close / 1e6, s.lag);
    const size_t n_said = strlen(line);
    if (screen_pictures(&s) > 1 && n_said < room) {
        const int64_t row = s.row[0] < s.row[1] ? s.row[0] : s.row[1];
        const size_t n = n_said + snprintf(line + n_said, room - n_said, "; frame generation: up to %d pictures a frame", screen_pictures(&s));
        if (row != INT64_MAX && hos_now_ns() - s.row_at < SCREEN_MADE_NS && n < room) snprintf(line + n, room - n, ", given %.1f ms after their time", (double)row / 1e6);
    }
    memset(&s.n, 0, sizeof s.n);
    s.n.least_spare = INT64_MAX;
    refused = 0;
}

static void *screen_main(void *unused) {
    (void)unused;
#ifdef __PROSPERO__
    hos_ps5_tls_thread_starts();
#endif
    struct screen_clock clock;
    memset(&clock, 0, sizeof clock);
    char line[640];
    int failed = 0, quick = 0;
    int64_t last = 0, said_at = hos_now_ns(), turned_at = said_at;
    for (unsigned turn = 0;;) {
        place();
        const int32_t display = __atomic_load_n(&output, __ATOMIC_RELAXED), r = sceVideoOutWaitVblank(display);
        const int64_t now = hos_now_ns();
        if (r) {
            if (++failed < 10) {
                rest(2000000);
                continue;
            }
            pthread_mutex_lock(&lock);
            give_due(now, 1);
            __atomic_store_n(&state, -1, __ATOMIC_RELEASE);
            pthread_mutex_unlock(&lock);
            hos_ps5_trail("ps5: screen: the wait for a refresh failed (%#x): each picture as it comes", (unsigned)r);
            return NULL;
        }
        failed = 0;
        if (now - last < 1000000 && ++quick >= 8) rest(4000000), quick = 0;   /* (a wait that does not wait: no spinning on it) */
        else if (now - last >= 1000000) quick = 0;
        last = now;
        pthread_mutex_lock(&lock);
        screen_tick(&s, now);
        if (screen_measure(&s, &clock, now)) {
            const double hz = 1e9 / (double)s.refresh;
            give_due(now, 1);
            pthread_mutex_unlock(&lock);
            hos_ps5_trail("ps5: screen: the display refreshes at %.3f Hz (HOOKSHOT_PS5_SCREEN_EVEN=%s)", hz, ways);
            pthread_mutex_lock(&lock);
        }
        give_due(now, 0);
        pthread_mutex_unlock(&lock);
        for (int look = 0;; look++) {   /* (its word may come a moment after the refresh) */
            uint64_t status[STATUS_WORDS] = {0};
            const int known = sceVideoOutGetFlipStatus(display, status) == 0;
            pthread_mutex_lock(&lock);
            if (known) screen_shown(&s, (int64_t)status[STATUS_SHOWN], look == LOOKS);
            const int again = known && screen_due(&s) && look < LOOKS;
            if (!again) give_due(now, 0);
            pthread_mutex_unlock(&lock);
            if (!again) break;
            rest(200000);
        }
        const int turns = ways[1] && now - turned_at >= SCREEN_TURN_NS;
        if (turns || now - said_at >= SCREEN_SAY_NS) {
            pthread_mutex_lock(&lock);
            sum_up(line, sizeof line, (double)(now - said_at) / 1e9);
            if (turns) {
                turn = ways[turn + 1] ? turn + 1 : 0;
                way = ways[turn] - '0', turned_at = now;
            }
            pthread_mutex_unlock(&lock);
            said_at = now;
            hos_ps5_trail("%s", line);
        }
    }
}

static void start(void) {
    const char *e = getenv("HOOKSHOT_PS5_SCREEN_EVEN");
    unsigned n = 0;
    char digits[sizeof ways] = "";
    for (; e && *e && n + 1 < sizeof digits; e++)
        if (*e >= '0' && *e <= '2') digits[n++] = *e;
    pthread_mutex_lock(&lock);
    if (n) memcpy(ways, digits, sizeof ways);
    way = ways[0] - '0';
    screen_start(&s, 0, hos_now_ns());
    pthread_mutex_unlock(&lock);
    pthread_t t;
    const int err = pthread_create(&t, NULL, screen_main, NULL);
    if (err) hos_ps5_trail("ps5: screen: no thread (%s): each picture as it comes", strerror(err));
    else pthread_detach(t);
    __atomic_store_n(&state, err ? -1 : 1, __ATOMIC_RELEASE);
}

int32_t __wrap_sceVideoOutSubmitFlip(int32_t handle, int32_t buffer, uint32_t mode, int64_t argument) {
    __atomic_store_n(&output, handle, __ATOMIC_RELAXED);   /* (the title has one, opened once) */
    pthread_once(&once, start);
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) != 1) return __real_sceVideoOutSubmitFlip(handle, buffer, mode, argument);
    pthread_mutex_lock(&lock);
    const struct screen_flip f = {handle, buffer, mode, argument, hos_now_ns()};
    int32_t r = 0;
    int go = screen_ready(&s, &f);
    if (go < 0) give_due(f.ready, 1), go = 1;   /* (no room, which the driver's few pictures cannot come to) */
    if (go) r = give(&f, f.ready);
    pthread_mutex_unlock(&lock);
    return r;
}

int32_t __wrap_sceVideoOutIsOutputSupported(int32_t handle, uint32_t mode, const void *a, const void *b, const void *c) {
    unsigned w = 0, h = 0, hz = 0;
    const char *e = getenv("HOOKSHOT_PS5_DISPLAY");
    if (mode == HIGH_FRAME_RATE && e && sscanf(e, "%ux%u@%u", &w, &h, &hz) == 3 && hz && hz < 100) {
        hos_ps5_trail("ps5: screen: the output stays at 59.94 Hz (HOOKSHOT_PS5_DISPLAY=%s)", e);
        return 0;
    }
    return __real_sceVideoOutIsOutputSupported(handle, mode, a, b, c);
}

/* 1: the pictures' times are kept here, so that nothing else is to hold them (gpu/vk/vk_replay.cpp's present pacer) */
int hos_ps5_screen_holds(void) { return __atomic_load_n(&state, __ATOMIC_ACQUIRE) == 1; }

/* frame generation hands a frame of the game's over, to be shown as so many pictures (gpu/vk/vk_framegen.cpp framegen_queue) */
void hos_ps5_screen_made(int pictures) {
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) != 1) return;
    const int64_t now = hos_now_ns();
    pthread_mutex_lock(&lock);
    screen_made(&s, pictures, now);
    pthread_mutex_unlock(&lock);
}

/* and its display thread gave such a frame's last picture to the display so long after its time (display_main; a fixed multiplier's alone: Auto's skip) */
void hos_ps5_screen_behind(int64_t late) {
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) != 1) return;
    const int64_t now = hos_now_ns();
    pthread_mutex_lock(&lock);
    screen_behind(&s, late, now);
    pthread_mutex_unlock(&lock);
}

/* the game's next frame (host/nn_vi.c, once a frame on its main thread): how long it is on this display, for one of `period` ns. A cap that
   is a whole number of refreshes becomes that, by the display's own clock, and a little longer while the pictures wait for nothing */
int64_t hos_ps5_screen_period(int64_t period) {
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) != 1) return period;
    int least = 1, rate = 0;
    const int64_t now = hos_now_ns();
    pthread_mutex_lock(&lock);
    screen_made(&s, 0, now);
    if (way) period = screen_period(&s, period, &least, now);
    screen_least(&s, least);
    if (way == 2 && wsi_videoout_set_flip_rate) rate = s.least > 3 ? 2 : s.least - 1;
    s.hold = way == 1, s.apart = 1 + rate;
    if (way) period += screen_later(&s);
    const int set = rate != rate_set;
    rate_set = rate;
    pthread_mutex_unlock(&lock);
    if (set) {   /* (not under the lock: the driver takes its own, under which it flips) */
        const int r = wsi_videoout_set_flip_rate(rate);
        hos_ps5_trail("ps5: screen: the system's flip rate %d (%#x)", rate, (unsigned)r);
    }
    return period;
}
