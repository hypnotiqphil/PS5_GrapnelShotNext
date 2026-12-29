/* (Grapnel Shot Next) host/posix/screen_even.h against a made-up console display, in made-up time: tests/test_ps5_screen.py runs it.
   The game: a frame a period, its picture ready after the frames' work, which is never twice the same. The display: refreshes at its own
   rate, shows at most one picture a refresh, the first refresh that comes a moment after it was handed over. */
#include <stdio.h>
#include <stdlib.h>

#include "../host/posix/screen_even.h"

static uint64_t seed = 88172645463325252ull;
static double rnd(void) { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return (double)(seed >> 11) / 9007199254740992.0; }
static double about(void) { double t = 0; for (int i = 0; i < 12; i++) t += rnd(); return t - 6; }   /* (a bell curve, 1 wide) */

typedef struct Case {
    const char *name;
    double refresh;      /* the display's, ns */
    int64_t taken;       /* what is taken for it, ns */
    int64_t cap;         /* the game's period at its cap, ns */
    double work, wide;   /* the frames' work, ms, and how much it goes up and down */
    double busy;         /* the least time from one picture done to the next, ms (the chip's), as wide */
    double hitch;        /* the share of frames 40 ms late */
    double close, word;  /* ms: a picture must come so long before a refresh; the display's word comes so long after it */
    double sleepy;       /* the share of ticks the thread wakes 1 to 5 ms late for */
    int even;            /* the rule, or each picture handed over as it comes */
    double from;         /* when the game's first frame begins, ms */
    double slow, by;     /* the share of pictures that take the chip longer, by a third of `by` ms up to all of it: the game's own frames go on as they were */
} Case;

typedef struct Out { int stood[8], pictures; double fps, wait_ms; struct screen_counts n; double period; int least; } Out;

typedef struct Given { int64_t argument, at; } Given;

static Out run(const Case *c, int frames) {
    Out o = {0};
    struct screen_even s;
    screen_start(&s, c->taken, 0);
    static Given q[1 << 16];
    unsigned head = 0, tail = 0;
    double vblank = 1e6;            /* the next refresh */
    double woken = 0;               /* the thread's next wake-up */
    int64_t ticks = 0, on_screen = 0, on_since = 0;
    double word_at = -1; int64_t word = 0, word_next = 0;
    double game = (5 + c->from) * 1e6, ready = 0, last_ready = 0, first = 0, last = 0;
    static double ready_at[1 << 16];
    int64_t made = 0;
    int least = 1;
    double wait = 0; int waited = 0;
#define FRAME() do { \
        int64_t p = c->even ? screen_period(&s, c->cap, &least) : c->cap; \
        if (c->even) screen_least(&s, least), p += screen_later(&s); \
        o.period = (double)p, o.least = least; \
        double w = (c->work + c->wide * about()) * 1e6; if (rnd() < c->hitch) w += 40e6; \
        if (c->slow > 0 && rnd() < c->slow) w += c->by * (1 + 2 * rnd()) / 3 * 1e6; \
        const double chip = (c->busy > 0 ? c->busy + c->wide * about() : 2) * 1e6; \
        ready = game + (w > 1e6 ? w : 1e6); if (ready < last_ready + chip) ready = last_ready + chip; \
        last_ready = ready; ready_at[++made & 65535] = ready; \
        /* (the game's next frame: a period on, or when the frame before last is done: two on their way at most) */ \
        game = game + p > ready - 14e6 ? game + p : ready - 14e6; \
    } while (0)
    FRAME();
    while (made <= frames) {
        const double wake = woken > 0 ? woken : 1e30;
        if (ready <= vblank && ready <= wake && made - on_screen > 3) {   /* (four images: none free before a refresh frees one) */
            last_ready = ready = vblank + 4e6;
            ready_at[made & 65535] = ready;
        } else if (ready <= vblank && ready <= wake) {   /* a picture is done */
            const struct screen_flip f = {1, (int)(made & 3), 1, made, (int64_t)ready};
            if (!c->even) { q[tail++ & 65535] = (Given){made, (int64_t)ready}; }
            else {
                const int r = screen_ready(&s, &f);
                if (r < 0) { fprintf(stderr, "%s: no room\n", c->name); exit(1); }
                if (r) q[tail++ & 65535] = (Given){made, (int64_t)ready}, screen_given(&s, made, (int64_t)ready);
            }
            FRAME();
        } else if (vblank <= wake) {                     /* a refresh */
            ticks++;
            if (head != tail && q[head & 65535].at + c->close * 1e6 <= vblank) {
                const int64_t arg = q[head++ & 65535].argument;
                if (on_screen) { const int64_t n = ticks - on_since; if (on_screen > 200) o.stood[n > 7 ? 7 : n]++, o.pictures++; }
                on_screen = arg, on_since = ticks;
                if (arg == 200) first = vblank;
                if (arg > 200) wait += vblank - ready_at[arg & 65535], waited++, last = vblank;
                word_next = arg, word_at = vblank + c->word * 1e6;
            }
            if (word_at >= 0 && word_at <= vblank) word = word_next, word_at = -1;
            woken = vblank + 20e3 + 40e3 * rnd() + (rnd() < c->sleepy ? 1e6 + 4e6 * rnd() : 0);
            vblank += c->refresh;
        } else {                                         /* the thread wakes */
            const int64_t now = (int64_t)woken;
            struct screen_flip f;
            screen_tick(&s, now);
            while (c->even && screen_next(&s, now, 0, &f)) q[tail++ & 65535] = (Given){f.argument, now}, screen_given(&s, f.argument, now);
            for (int look = 0;; look++) {                /* (its looks at the display's word, 0.2 ms apart) */
                const double t = woken + look * 200e3;
                const int64_t says = word_at >= 0 && word_at <= t ? word_next : word;
                screen_shown(&s, says, look == 5);
                if (!screen_due(&s) || look == 5) break;
            }
            while (c->even && screen_next(&s, now, 0, &f)) q[tail++ & 65535] = (Given){f.argument, now}, screen_given(&s, f.argument, now);
            woken = 0;
        }
        if (word_at >= 0 && word_at <= vblank - c->refresh + 8e6 && woken == 0) word = word_next, word_at = -1;
    }
    o.fps = waited / ((last - first) / 1e9), o.wait_ms = wait / waited / 1e6, o.n = s.n;
    return o;
}

static double share(const Out *o, int from, int to) { int n = 0; for (int i = from; i <= to; i++) n += o->stood[i]; return 100.0 * n / o->pictures; }
static void say(const Case *c, const Out *o) {
    printf("%-34s %-7s %6.2f fps; stood for 1 refresh %5.1f %%, 2 %5.1f, 3 %5.1f, 4+ %4.1f; %5.2f ms from ready to shown; held %u, late %u, missed %u, frames made longer %u\n",
           c->name, c->even ? "even" : "before", o->fps, share(o, 1, 1), share(o, 2, 2), share(o, 3, 3), share(o, 4, 7), o->wait_ms, o->n.held, o->n.late, o->n.missed, o->n.laters);
}
static int bad;
#define WANT(x, ...) do { if (!(x)) bad++, printf("  NOT SO: " __VA_ARGS__), printf("  (%s)\n", #x); } while (0)

int main(void) {
    const double R = 1e9 / 119.88012;
    const Case base = {"", R, 8341667, 16666667, 12, 1.2, 0, 0, 0.3, 0.05, 0, 0, 0, 0, 0};
    const struct { const char *name; double ppm, work, wide, busy, hitch, close, word, sleepy; } kinds[] = {
        {"60 on 119.88 Hz, quiet", 0, 12, 0.5, 0, 0, 0.3, 0.05, 0},
        {"60 on 119.88 Hz", 0, 12, 1.2, 0, 0, 0.3, 0.05, 0},
        {"60, the frames' work wild", 0, 12, 2.0, 0, 0, 0.3, 0.05, 0},
        {"60, a hitch in 300 frames", 0, 12, 1.2, 0, 1 / 300.0, 0.3, 0.05, 0},
        {"60, the display 60 ppm slower", -60, 12, 1.2, 0, 0, 0.3, 0.05, 0},
        {"60, the display 60 ppm faster", 60, 12, 1.2, 0, 0, 0.3, 0.05, 0},
        {"60, its word a tick behind", 0, 12, 1.2, 0, 0, 0.3, 4.0, 0},
        {"60, its word 0.9 ms late", 0, 12, 1.2, 0, 0, 0.3, 0.9, 0},
        {"60, late ones miss, 1.4 ms", 0, 12, 1.2, 0, 0, 1.4, 0.05, 0},
        {"60, late ones miss, 3.5 ms", 0, 12, 1.2, 0, 0, 3.5, 0.05, 0},
        {"60, and its word behind", 0, 12, 1.2, 0, 0, 3.5, 5.0, 0},
        {"60, the thread sleepy", 0, 12, 1.2, 0, 0, 0.3, 0.05, 0.1},
    };
    for (unsigned i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        Case c = base;
        c.name = kinds[i].name, c.refresh = R / (1 + kinds[i].ppm / 1e6), c.work = kinds[i].work, c.wide = kinds[i].wide, c.busy = kinds[i].busy;
        c.hitch = kinds[i].hitch, c.close = kinds[i].close, c.word = kinds[i].word, c.sleepy = kinds[i].sleepy;
        c.even = 0; const Out was = run(&c, 40000); say(&c, &was);
        c.even = 1; const Out is = run(&c, 40000); say(&c, &is);
        const double hitches = 100 * kinds[i].hitch;
        WANT(is.fps > 59.90 - 1.3 * hitches, "%.2f fps\n", is.fps);
        WANT(share(&is, 1, 1) <= 0.05, "%.2f %% stood for one refresh\n", share(&is, 1, 1));
        WANT(share(&is, 2, 2) >= 99.9 - 1.5 * hitches, "%.2f %% stood for two\n", share(&is, 2, 2));
        WANT(is.wait_ms < was.wait_ms + 6, "%.2f ms from ready to shown, %.2f before\n", is.wait_ms, was.wait_ms);
        WANT(share(&was, 2, 2) < share(&is, 2, 2) - 3, "no better than before\n");
    }
    /* a picture late now and then moves those after it on, and each would wait for so much longer: the game's frames follow within a second or two,
       so that a picture is not shown a frame and more after it was ready from then on (29/12/2026: 48 to 62 ms at 30 a second in the whole game) */
    const struct { const char *name; int64_t cap; double work, slow, by; int least; } slows[] = {
        {"60, one in 500 up to 14 ms late", 16666667, 12, 1 / 500.0, 14, 2}, {"60, one in 50 up to 14 ms late", 16666667, 12, 1 / 50.0, 14, 2},
        {"60, one in 20 up to 9 ms late", 16666667, 12, 1 / 20.0, 9, 2},     {"40, one in 200 up to 22 ms late", 25000000, 14, 1 / 200.0, 22, 3},
        {"30, one in 200 up to 30 ms late", 33333333, 14, 1 / 200.0, 30, 4}, {"30, one in 30 up to 30 ms late", 33333333, 14, 1 / 30.0, 30, 4},
    };
    for (unsigned i = 0; i < sizeof slows / sizeof slows[0]; i++) {
        Case c = base;
        c.name = slows[i].name, c.cap = slows[i].cap, c.work = slows[i].work, c.wide = 0.8, c.slow = slows[i].slow, c.by = slows[i].by;
        c.even = 0; const Out was = run(&c, 40000); say(&c, &was);
        c.even = 1; const Out is = run(&c, 40000); say(&c, &is);
        const int often = c.slow * c.by > 0.5;         /* (one a second, nearly a frame late each: some are still waited for) */
        const double most = R / 1e6 + 1.5 + 1 + (often ? 6 : 1);   /* (a refresh, what a picture needs before it, the spare aimed at, and what each late one brings for a while) */
        WANT(is.wait_ms < most, "%.2f ms from ready to shown, %.2f before\n", is.wait_ms, was.wait_ms);
        WANT(is.fps > was.fps * (often ? 0.985 : 0.995), "%.2f fps, %.2f before\n", is.fps, was.fps);
        WANT(share(&is, 1, slows[i].least - 1) <= 0.05, "%.2f %% stood too short\n", share(&is, 1, slows[i].least - 1));
        WANT(share(&is, slows[i].least, slows[i].least) > share(&was, slows[i].least, slows[i].least) + 3, "no better than before\n");
    }
    /* a full place: the chip needs longer than the cap's frame. The rule takes nothing from the frame rate, and no picture flits by */
    for (int busy = 17; busy <= 24; busy++) {
        char name[64];
        snprintf(name, sizeof name, "a full place, %d ms a frame", busy);
        Case c = base;
        c.name = name, c.busy = busy, c.even = 0; const Out was = run(&c, 40000); say(&c, &was);
        c.even = 1; const Out is = run(&c, 40000); say(&c, &is);
        WANT(is.fps > was.fps * 0.998, "%.2f fps, %.2f before\n", is.fps, was.fps);
        WANT(share(&is, 1, 1) <= 0.05, "%.2f %% stood for one refresh\n", share(&is, 1, 1));
        WANT(is.wait_ms < was.wait_ms + 3, "%.2f ms from ready to shown, %.2f before\n", is.wait_ms, was.wait_ms);
    }
    /* the other caps, and a television of 59.94 Hz */
    const struct { const char *name; double refresh; int64_t taken, cap; double work, period; int least; } caps[] = {
        {"40 on 119.88 Hz", R, 8341667, 25000000, 18, 3 * R, 3},     {"30 on 119.88 Hz", R, 8341667, 33333333, 18, 4 * R, 4},
        {"45 on 119.88 Hz", R, 8341667, 22222222, 18, 22222222, 2},  {"120 on 119.88 Hz", R, 8341667, 8333333, 5, R, 1},
        {"no cap on 119.88 Hz", R, 8341667, 1000000, 5, 1000000, 1}, {"60 on 59.94 Hz", 2 * R, 16683333, 16666667, 12, 2 * R, 1},
        {"30 on 59.94 Hz", 2 * R, 16683333, 33333333, 18, 4 * R, 2}, {"60, a display not known", R, 0, 16666667, 12, 16666667, 1},
    };
    for (unsigned i = 0; i < sizeof caps / sizeof caps[0]; i++) {
        Case c = base;
        c.name = caps[i].name, c.refresh = caps[i].refresh, c.taken = caps[i].taken, c.cap = caps[i].cap, c.work = caps[i].work, c.wide = 0.8;
        c.even = 1; const Out is = run(&c, 20000); say(&c, &is);
        WANT(is.least == caps[i].least, "each for %d refreshes at the least\n", is.least);
        WANT(is.period > caps[i].period * (1 - 25e-6) - 200 && is.period < caps[i].period * (1 + 1 / 16.0) + 200, "%.0f ns a frame\n", is.period);
        if (caps[i].least > 1) WANT(share(&is, 1, caps[i].least - 1) <= 0.05, "%.2f %% stood too short\n", share(&is, 1, caps[i].least - 1));
        /* (one refresh a picture: a picture that is late moves those after it a refresh on, and then none is, wherever the game began) */
        for (int from = 1; caps[i].least == 1 && caps[i].period > 2000000 && c.taken && from < 17; from += 3) {
            c.from = from;
            const Out one = run(&c, 20000);
            WANT(share(&one, 1, 1) > 99.9, "begun %d ms on, %.2f %% stood for one refresh\n", from, share(&one, 1, 1));
        }
        if (c.cap > 20000000 && caps[i].least != 2) WANT(share(&is, caps[i].least, caps[i].least) > 99.5, "%.2f %% stood for %d\n", share(&is, caps[i].least, caps[i].least), caps[i].least);
    }
    return bad ? 1 : 0;
}
