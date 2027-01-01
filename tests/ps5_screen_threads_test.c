/* (Grapnel Shot Next) host/posix/ps5_screen.c with its thread, in real time, against stand-ins for VideoOut: tests/test_ps5_screen.py runs
   each case. The display: refreshes at 119.88 Hz by the clock, shows at a refresh the oldest flip that came 0.3 ms before it, one a refresh. */
#define SCREEN_TURN_NS 700000000ll
#define SCREEN_SAY_NS 400000000ll
#include "../host/posix/ps5_screen.c"

#include <stdarg.h>
#include <errno.h>

int64_t hos_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000ll + t.tv_nsec;
}
static pthread_mutex_t say = PTHREAD_MUTEX_INITIALIZER;
static char said[64][640];
static int nsaid;
void hos_ps5_trail(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    pthread_mutex_lock(&say);
    vsnprintf(said[nsaid++ % 64], sizeof said[0], fmt, a);
    pthread_mutex_unlock(&say);
    va_end(a);
}
static int told(const char *what) {
    int n = 0;
    pthread_mutex_lock(&say);
    for (int i = 0; i < nsaid && i < 64; i++) n += strstr(said[i], what) != NULL;
    pthread_mutex_unlock(&say);
    return n;
}

/* ---- the display ---- */
static pthread_mutex_t tv = PTHREAD_MUTEX_INITIALIZER;
static double refresh = 1e9 / 119.88012;
static int64_t begun;
static double line_at;                 /* the last refresh reckoned */
static int64_t tick_no;
static struct { int64_t argument, at; } way_in[4096], out_at[65536];
static unsigned in, done;
static int64_t showing, flips;
static int broken, dark, idle, rate;   /* the waits fail; nothing is shown; the waits do not wait; the system's flip rate */
static int64_t waits, shown_since;
static int stood[8];
static void reckon(int64_t now) {      /* (under tv) */
    while (line_at + refresh <= (double)now) {
        line_at += refresh, tick_no++;
        if (!dark && done != in && (double)way_in[done % 4096].at + 3e5 <= line_at && (!showing || tick_no - shown_since > rate)) {
            if (showing) { const int64_t n = tick_no - shown_since; stood[n > 7 ? 7 : n]++; }
            showing = way_in[done++ % 4096].argument, shown_since = tick_no;
            out_at[showing % 65536].argument = showing, out_at[showing % 65536].at = tick_no;
        }
    }
}
int32_t __real_sceVideoOutSubmitFlip(int32_t handle, int32_t buffer, uint32_t mode, int64_t argument) {
    if (handle != 7 || buffer != (int)(argument % 4) || mode != 1) abort();
    pthread_mutex_lock(&tv);
    const int64_t now = hos_now_ns();
    reckon(now);
    if (argument != flips + 1) printf("flip %lld after %lld\n", (long long)argument, (long long)flips), exit(3);   /* (each once, in order) */
    flips = argument;
    way_in[in % 4096].argument = argument, way_in[in % 4096].at = now, in++;
    pthread_mutex_unlock(&tv);
    return 0;
}
int32_t __real_sceVideoOutIsOutputSupported(int32_t handle, uint32_t mode, const void *a, const void *b, const void *c) {
    (void)a, (void)b, (void)c;
    return handle == 7 && mode == 15 ? 1 : 0;
}
int32_t sceVideoOutWaitVblank(int32_t handle) {
    if (handle != 7) abort();
    pthread_mutex_lock(&tv);
    waits++;
    reckon(hos_now_ns());
    const double next = line_at + refresh;
    const int no = broken, quick = idle;
    pthread_mutex_unlock(&tv);
    if (no) return -5;
    if (quick) return 0;
    const struct timespec t = {(time_t)(next / 1e9), (long)(next - (double)(time_t)(next / 1e9) * 1e9)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) == EINTR) {}
    return 0;
}
int32_t sceVideoOutGetFlipStatus(int32_t handle, uint64_t status[16]) {
    if (handle != 7) abort();
    pthread_mutex_lock(&tv);
    reckon(hos_now_ns());
    memset(status, 0, 16 * 8);
    status[3] = (uint64_t)showing;
    pthread_mutex_unlock(&tv);
    return 0;
}
int wsi_videoout_set_flip_rate(int r) {
    pthread_mutex_lock(&tv);
    reckon(hos_now_ns());
    rate = r;
    pthread_mutex_unlock(&tv);
    return 0;
}

/* ---- the game and the driver's flip thread, in one ---- */
static uint64_t seed = 88172645463325252ull;
static double rnd(void) { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return (double)(seed >> 11) / 9007199254740992.0; }
static void until(int64_t at) {
    const struct timespec t = {at / 1000000000, at % 1000000000};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) == EINTR) {}
}
static int64_t made, frame_at;
static int pictures = 1;   /* (frame generation: a frame of the game's is shown as so many) */
static void play(double seconds, int64_t cap, double wide_ms) {
    const int64_t end = hos_now_ns() + (int64_t)(seconds * 1e9);
    if (frame_at < hos_now_ns() - 100000000) frame_at = hos_now_ns();
    while (frame_at < end) {
        const int64_t p = hos_ps5_screen_period(cap);
        if (pictures > 1) hos_ps5_screen_made(pictures);
        for (int i = 0; i < pictures; i++) {
            until(frame_at + 6000000 + i * p / pictures + (int64_t)((rnd() + rnd() + rnd() - 1.5) * wide_ms * 1e6));
            made++;
            if (__wrap_sceVideoOutSubmitFlip(7, (int)(made % 4), 1, made)) abort();
        }
        if (pictures > 1) hos_ps5_screen_behind(hos_now_ns() - (frame_at + 6000000 + (pictures - 1) * p / pictures));
        frame_at += p;
        for (;;) {   /* (four images: a frame waits until the display has one to give back) */
            pthread_mutex_lock(&tv);
            reckon(hos_now_ns());
            const int64_t ahead = made - showing;
            pthread_mutex_unlock(&tv);
            if (ahead < 4 || dark || broken) break;
            until(hos_now_ns() + 500000);
        }
    }
}
static void counts(int out[8]) { pthread_mutex_lock(&tv); memcpy(out, stood, sizeof stood), memset(stood, 0, sizeof stood); pthread_mutex_unlock(&tv); }
static double part(const int c[8], int n) { int all = 0; for (int i = 0; i < 8; i++) all += c[i]; return all ? 100.0 * c[n] / all : 0; }
#define WANT(x, ...) do { if (!(x)) { printf("NOT SO (%s): ", #x); printf(__VA_ARGS__); printf("\n"); for (int i_ = 0; i_ < nsaid && i_ < 64; i_++) puts(said[i_]); exit(1); } } while (0)

int main(int argc, char **argv) {
    const char *c = argc > 1 ? argv[1] : "even";
    const int quick = argc > 2;   /* (a slow build: only that nothing is lost) */
    int n[8];
    begun = hos_now_ns(), line_at = (double)begun;
    if (!strcmp(c, "asked")) {
        const char *e = getenv("HOOKSHOT_PS5_DISPLAY");
        const int32_t r = __wrap_sceVideoOutIsOutputSupported(7, 15, NULL, NULL, NULL);
        WANT(r == (e && strstr(e, "@60") ? 0 : 1), "%s: %d", e ? e : "none", r);
        printf("asked for %s: 119.88 Hz %s\n", e && *e ? e : "nothing", r ? "as the system says" : "not taken");
        return 0;
    }
    if (!strcmp(c, "other")) {   /* the output goes from 59.94 to 119.88 Hz and back */
        refresh = 1e9 / 59.94006;
        play(0.8, 16666667, 2);
        WANT(told("refreshes at 59.940 Hz") == 1, "59.94 Hz not found");
        int64_t p = hos_ps5_screen_period(16666667);
        WANT(p > 16682000 && p < 16684500, "%lld ns a frame", (long long)p);
        pthread_mutex_lock(&tv), reckon(hos_now_ns()), refresh = 1e9 / 119.88012, pthread_mutex_unlock(&tv);
        play(2.0, 16666667, 2);
        WANT(told("refreshes at 119.880 Hz") == 1, "119.88 Hz not found");
        counts(n);
        play(1.5, 16666667, 2);
        counts(n);
        WANT(quick || part(n, 2) > 90, "%.1f %% for two", part(n, 2));
        pthread_mutex_lock(&tv), reckon(hos_now_ns()), refresh = 1e9 / 59.94006, pthread_mutex_unlock(&tv);
        play(2.5, 16666667, 2);
        WANT(told("refreshes at 59.940 Hz") == 2, "59.94 Hz not found again");
        printf("other: 59.94, 119.88 (two refreshes each: %.1f %%) and 59.94 Hz again, %lld pictures\n", part(n, 2), (long long)made);
    } else {
        play(0.6, 16666667, 3);
        WANT(told("refreshes at 119.880 Hz") == 1, "119.88 Hz not found");
        counts(n);
        if (!strcmp(c, "even") || !strcmp(c, "before")) {
            play(quick ? 1.5 : 5, 16666667, 6);
            counts(n);
            const int before = !strcmp(c, "before");
            if (!quick) WANT(before ? part(n, 2) < 95 : part(n, 2) > 97 && part(n, 1) < 1, "one %.1f %%, two %.1f, three %.1f", part(n, 1), part(n, 2), part(n, 3));
            printf("%s: for one refresh %.1f %%, two %.1f, three %.1f; %lld pictures\n", c, part(n, 1), part(n, 2), part(n, 3), (long long)made);
        } else if (!strcmp(c, "caps")) {
            play(1.0, 33333333, 3), counts(n), play(2.0, 33333333, 3), counts(n);
            WANT(quick || part(n, 4) > 95, "30: four %.1f %%", part(n, 4));
            const double four = part(n, 4);
            play(0.5, 8333333, 0.5), counts(n), play(1.0, 8333333, 0.5), counts(n);
            WANT(quick || part(n, 1) > 80, "120: one %.1f %%", part(n, 1));
            const double one = part(n, 1);
            play(0.5, 1000000, 0.2);
            play(1.0, 16666667, 3), counts(n), play(2.0, 16666667, 3), counts(n);
            WANT(quick || part(n, 2) > 95, "60 again: two %.1f %%", part(n, 2));
            printf("caps: 30 four refreshes %.1f %%, 120 one %.1f %%, 60 two %.1f %%\n", four, one, part(n, 2));
        } else if (!strcmp(c, "made")) {   /* frame generation on and off again: its pictures share the frame's refreshes */
            double got[3], each[3];
            const struct { int pictures; int64_t cap; int stands; double rate; } t[3] = {{2, 16666667, 1, 119.88}, {2, 33333333, 2, 59.94}, {1, 16666667, 2, 59.94}};
            for (int i = 0; i < 3; i++) {
                pictures = t[i].pictures;
                play(1.0, t[i].cap, 0.5), counts(n);
                const int64_t from = made, at = hos_now_ns();
                play(2.0, t[i].cap, 0.5), counts(n);
                got[i] = (double)(made - from) / ((double)(hos_now_ns() - at) / 1e9), each[i] = part(n, t[i].stands);
                WANT(quick || got[i] > t[i].rate * 0.97, "%d: %.1f pictures a second", i, got[i]);
                WANT(quick || each[i] > (t[i].stands == 1 ? 80 : 95), "%d: %.1f %% stood for %d", i, each[i], t[i].stands);
            }
            WANT(told("frame generation: up to 2 pictures a frame") >= 1, "not in the log");
            printf("made: 60 and twice %.1f pictures a second, one refresh each %.1f %%; 30 and twice %.1f, two %.1f %%; off again %.1f, two %.1f %%\n",
                   got[0], each[0], got[1], each[1], got[2], each[2]);
        } else if (!strcmp(c, "turns")) {
            for (int i = 0; i < 3; i++) play(0.7, 16666667, 6);
            WANT(told("each as it comes") >= 1 && told("the system's flip rate, for 2") >= 1 && told("held until their refresh, for 2") >= 1, "not all three ways");
            printf("turns: each way had its turn, %d lines\n", told("a refresh every"));
        } else if (!strcmp(c, "fails")) {   /* the waits fail: each picture as it comes, none lost */
            pthread_mutex_lock(&tv), broken = 1, pthread_mutex_unlock(&tv);
            play(0.6, 16666667, 3);
            WANT(told("the wait for a refresh failed") == 1 && !hos_ps5_screen_holds(), "the thread went on");
            WANT(hos_ps5_screen_period(16666667) == 16666667, "the period not given back");
            WANT(flips == made, "%lld of %lld flipped", (long long)flips, (long long)made);
            printf("fails: %lld pictures, all flipped\n", (long long)made);
        } else if (!strcmp(c, "dark")) {    /* the console's own screen is up: nothing is shown for a second */
            pthread_mutex_lock(&tv), dark = 1, pthread_mutex_unlock(&tv);
            const int64_t before = made;
            play(1.0, 16666667, 3);
            until(hos_now_ns() + 150000000);
            pthread_mutex_lock(&tv);
            const int64_t went = flips;
            dark = 0;
            in = done = 0, way_in[in++] = way_in[(went - 1) % 4096], way_in[0].argument = went;   /* (what waited is not shown one by one) */
            pthread_mutex_unlock(&tv);
            WANT(made > before + 40 && went == made, "%lld of %lld flipped", (long long)went, (long long)made);
            play(1.0, 16666667, 3), counts(n), play(1.5, 16666667, 3), counts(n);
            WANT(quick || part(n, 2) > 95, "after it: two %.1f %%", part(n, 2));
            printf("dark: %lld pictures went on, after it two refreshes %.1f %%\n", (long long)(went - before), part(n, 2));
        } else if (!strcmp(c, "spins")) {   /* a wait that does not wait: no core burnt on it */
            pthread_mutex_lock(&tv), idle = 1, waits = 0, pthread_mutex_unlock(&tv);
            play(1.0, 16666667, 3);
            pthread_mutex_lock(&tv);
            const int64_t w = waits;
            pthread_mutex_unlock(&tv);
            WANT(w < 4000, "%lld waits in a second", (long long)w);
            WANT(flips + 8 > made, "%lld of %lld flipped", (long long)flips, (long long)made);
            printf("spins: %lld waits in a second\n", (long long)w);
        } else return 2;
    }
    return 0;
}
