/* (Grapnel Shot Next, 28/12/2026) Where the render thread is, a thousand times a second, on the console itself. Off, but in a start that asks for it.

   The PC tells which of the renderer's functions a frame's time goes to, not how long the console's own processor, memory and libraries take over them
   (a read of the clock is 20 ns here and 886 there). HOOKSHOT_PS5_SAMPLES=<draws>: in every view of that many draws a frame and more, a helper thread
   signals the render thread every HOOKSHOT_PS5_SAMPLES_US (1000) microseconds, and the handler notes the address it was at; for one that is not in the
   eboot's code (the system's libraries) also the first word of its stack that is: most likely who called. No lock, no allocation, no file there.
   The helper counts them by address and writes samples.txt in the data folder, whole, about once a minute (its own thread: no picture waits for that).
   pc-try/profile/ps5samples.py names the functions.

   A signal cuts a wait short: what the renderer waits for is asked again by those who wait, as after any wake-up. tests/test_ps5_samples.py */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __PROSPERO__
#include <ps5platform/context.h>
#define AT(u) ((uint64_t)(u)->uc_mcontext.mc_rip)
#define SP(u) ((uint64_t)(u)->uc_mcontext.mc_rsp)
#else
#include <ucontext.h>
#define AT(u) ((uint64_t)(u)->uc_mcontext.gregs[REG_RIP])
#define SP(u) ((uint64_t)(u)->uc_mcontext.gregs[REG_RSP])
#endif

int hos_posix_signal(const char *prefix, int sig);   /* (win32_posix.c) to the live threads of that name; how many */
int rx_control_frame_info(int64_t *presents, int64_t *draws, int *width, int *height);
const char *hos_ps5_data_root(void);
void hos_log(const char *fmt, ...);
void hos_ps5_samples_poll(void);

enum { RING = 8192, PLACES = 1 << 16, LOOK = 96 };
static struct { uint64_t at, by; } ring[RING];   /* (the handler's to fill, the helper's to empty) */
static uint32_t head, tail;
static uint64_t code_lo, code_hi, lost;
struct place { uint64_t at, by, n; };
static struct place *places;

static void on_sample(int sig, siginfo_t *si, void *ctx) {
    (void)sig, (void)si;
    const uint32_t h = __atomic_load_n(&head, __ATOMIC_RELAXED);
    if (h - __atomic_load_n(&tail, __ATOMIC_ACQUIRE) >= RING) return;
    const ucontext_t *uc = (const ucontext_t *)ctx;
    const uint64_t at = AT(uc);
    uint64_t by = 0;
    if (at < code_lo || at >= code_hi) {
        const uint64_t sp = (SP(uc) + 7) & ~7ull, end = (sp | 0xffff) + 1;   /* (a stack's last word is at the end of a 64 KiB unit at the least) */
        for (int i = 0; i < LOOK && sp + 8 * (uint64_t)i < end && !by; i++) {
            const uint64_t v = ((const uint64_t *)sp)[i];
            if (v >= code_lo && v < code_hi) by = v;
        }
    }
    ring[h % RING].at = at, ring[h % RING].by = by;
    __atomic_store_n(&head, h + 1, __ATOMIC_RELEASE);
}
static uint64_t drain(void) {
    const uint32_t h = __atomic_load_n(&head, __ATOMIC_ACQUIRE);
    uint32_t t = tail;
    const uint64_t many = h - t;
    for (; t != h; t++) {
        const uint64_t at = ring[t % RING].at, by = ring[t % RING].by;
        uint64_t k = (at * 0x9E3779B97F4A7C15ull ^ by * 0xBF58476D1CE4E5B9ull) >> 48;
        int i = 0;
        while (i < 64 && places[k].n && (places[k].at != at || places[k].by != by)) k = (k + 1) % PLACES, i++;
        if (i == 64) { lost++; continue; }
        places[k].at = at, places[k].by = by, places[k].n++;
    }
    __atomic_store_n(&tail, t, __ATOMIC_RELEASE);
    return many;
}
static void put_down(uint64_t samples, double seconds, int64_t frames, int64_t draws, int us) {
    size_t n = 0, most = 400;
    for (int i = 0; i < PLACES; i++) most += places[i].n ? 48 : 0;
    char *b = (char *)malloc(most), path[300];
    if (!b) return;
    n += (size_t)snprintf(b, most, "samples %llu every %d us, %llu lost; %.1f s, %lld frames, %lld draws; hos_ps5_samples_poll at %llx\n", (unsigned long long)samples, us,
                          (unsigned long long)lost, seconds, (long long)frames, (long long)draws, (unsigned long long)(uintptr_t)&hos_ps5_samples_poll);
    for (int i = 0; i < PLACES; i++)
        if (places[i].n) n += (size_t)snprintf(b + n, most - n, "%llx %llx %llu\n", (unsigned long long)places[i].at, (unsigned long long)places[i].by, (unsigned long long)places[i].n);
    const char *root = hos_ps5_data_root();
    snprintf(path, sizeof path, "%s/samples.txt", root ? root : ".");
    const int f = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (f >= 0) {
        for (size_t at = 0; at < n;) {
            const ssize_t w = write(f, b + at, n - at);
            if (w <= 0) break;
            at += (size_t)w;
        }
        close(f);
    }
    hos_log("ps5: samples: %llu of the render thread in %lld busy frames, %s written (%zu KB)", (unsigned long long)samples, (long long)frames, path, n >> 10);
    free(b);
}
static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}
static int least, every_us;
static double write_s = 60;
static void *samples_main(void *arg) {
    int64_t p0 = 0, d0 = 0, frames = 0, draws = 0;
    uint64_t samples = 0, written = 0;
    double look = 0, told = now_s(), seconds = 0;
    int busy = 0, w, h;
    for (;;) {
        usleep((useconds_t)every_us);
        samples += drain();
        const double t = now_s();
        if (t - look >= 0.1) {   /* (ten times a second: is this a view to look at?) */
            int64_t p = 0, d = 0;
            if (rx_control_frame_info(&p, &d, &w, &h) && p > p0) {
                const int is = p0 && (d - d0) / (p - p0) >= least;
                if (is && busy) frames += p - p0, draws += d - d0, seconds += t - look;
                busy = is, p0 = p, d0 = d, look = t;
            } else if (t - look > 0.5) busy = 0, p0 = 0, look = t;   /* (no pictures: a loading) */
        }
        if (busy) hos_posix_signal("mkw_vk replay", SIGUSR1);
        if (t - told >= write_s) {
            if (samples - written >= 1000) put_down(samples, seconds, frames, draws, every_us), written = samples;
            told = now_s();
        }
    }
    return arg;
}
/* (hos_thread.c's report, every ten seconds: the first one starts it) */
void hos_ps5_samples_poll(void) {
    static int done;
    if (done) return;
    done = 1;
    const char *e = getenv("HOOKSHOT_PS5_SAMPLES"), *u = getenv("HOOKSHOT_PS5_SAMPLES_US"), *s = getenv("HOOKSHOT_PS5_SAMPLES_WRITE_S");
    least = e ? atoi(e) : 0;
    if (least <= 0) return;
    every_us = u && atoi(u) >= 100 ? atoi(u) : 1000;
    if (s && atof(s) > 0) write_s = atof(s);
    const uint64_t here = (uint64_t)(uintptr_t)&hos_ps5_samples_poll;
#ifdef __PROSPERO__
    code_lo = 4u << 20, code_hi = here + (64u << 20);   /* (the eboot is loaded low, its code first: win32_posix.c ps5_trail_signal) */
#else
    extern char __executable_start, etext;
    code_lo = (uint64_t)(uintptr_t)&__executable_start, code_hi = (uint64_t)(uintptr_t)&etext, (void)here;
#endif
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_sample, sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigfillset(&sa.sa_mask);
    pthread_t t;
    pthread_attr_t a;
    if (!(places = (struct place *)calloc(PLACES, sizeof *places)) || sigaction(SIGUSR1, &sa, NULL)) return;
    pthread_attr_init(&a), pthread_attr_setstacksize(&a, 256 << 10), pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, samples_main, NULL)) return;
    hos_log("ps5: samples: the render thread is looked at every %d us in views of %d draws and more (HOOKSHOT_PS5_SAMPLES)", every_us, least);
}
