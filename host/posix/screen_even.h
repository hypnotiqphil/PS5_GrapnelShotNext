/* (Grapnel Shot Next, 28/12/2026) How long each picture stands on the console's screen: the rule, without threads, clocks or the system
   (host/posix/ps5_screen.c has those; tests/test_ps5_screen.py runs this against a made-up display).

   The console's display refreshes at 119.88 Hz whenever the television takes it: the driver sets the output so at its start, for a title
   that declares it, whatever mode the renderer then asks for (PS5_Mesa wsi_common_videoout.c, videoout_open_locked). The start menu,
   which waits for nothing else, showed 7,219 pictures in 60.3 s. The renderer took the display for one of 59.94 Hz, and handed each
   picture over as soon as it was done: at 60 a second, their work ending now a little sooner and now a little later, one stood for one
   refresh, the next for three (8 and 25 ms, not 17 and 17), and a turn of the camera was uneven at a frame rate of a steady 60.

   Here a picture stands for at least as many refreshes as the game's frame rate cap has to a frame (two at 60), and the next one, ready
   sooner, waits for its refresh. One that comes late is shown at the very next refresh, 8 ms later and not 17.

   With frame generation on, a frame of the game's is shown as several pictures, and they share its refreshes: one each at 60 and twice
   the pictures, two each at 30 and twice. (1/1/2027: each had the whole frame's, so that at 60 the display took 60 pictures a second, half
   of them made ones, and the game stood at 30.) They come as fast as the display takes them when they are behind, faster than two refreshes
   each: then they would wait here in a row, each as long as the one before it, and nothing would ever end that. So once all of them have a
   refresh and more to spare, one in four stands for one refresh less until they have not.
   Where the display takes no more than it is given (60 and twice on 120 Hz) a row of waiting pictures stands before it, in the renderer's own
   thread, and stays as well (1/1/2027, on a PS5: the game's own picture 59 ms after the game was done with it, 17 with Auto, which skips).
   The renderer says how late they are (screen_behind), and the game's frames are longer by up to a sixteenth until they are not.

   Refreshes are counted (ticks). A picture handed to the display shows at the next tick, or at the one after when it came too close
   before it: the display's own word (the number of the picture it shows) then says which. How close is too close, and how many ticks that
   word comes behind, are learned from it as the game runs. */
#ifndef LONGSHOT_SCREEN_EVEN_H
#define LONGSHOT_SCREEN_EVEN_H

#include <stdint.h>
#include <string.h>

enum { SCREEN_ROOM = 8, SCREEN_STOOD = 6, SCREEN_SPARES = 512, SCREEN_FEW = 32, SCREEN_USUAL = 8 };
#define SCREEN_CLOSE_NS 1500000ll    /* handed over so close before a tick, a picture may miss it: taken for so much at first */
#define SCREEN_TARGET_NS 1000000ll   /* the pictures' smallest spare that the game's frames are moved to, over that */
#define SCREEN_MADE_NS 250000000ll   /* how many pictures a game's frame is shown as: the most of so long and of as long before */
enum { SCREEN_BEHIND = 8, SCREEN_PUSHES = 300, SCREEN_RESTS = 3000 };   /* (screen_behind, screen_row) */

/* a picture the driver flips: sceVideoOutSubmitFlip's arguments, and when it came */
struct screen_flip {
    int32_t handle, buffer;
    uint32_t mode;
    int64_t argument, ready;
};

/* counted since they were last read */
struct screen_counts {
    uint32_t stood[SCREEN_STOOD];   /* pictures that stood for 1, 2, 3, 4, 5, and 6 or more refreshes, by the display's word */
    uint32_t held, late, unsure, missed, forced;
    int64_t held_ns, spare_ns, least_spare, later_ns;
    uint32_t spares, laters;
};

struct screen_even {
    int64_t refresh;            /* ns from a tick to the next, 0 not known: then nothing is held */
    int64_t tick, tick_at;      /* the last tick, and when it was */
    int frame;                  /* the refreshes the game's frame has at its cap, 1 to 4 */
    int made[2];                /* the most pictures that one was shown as: in the SCREEN_MADE_NS before, and since made_at (0: none told) */
    int64_t made_at;
    /* how long after its time on the game's timeline a frame's last picture was given, the least of eight and of those since; when that was last
       said; for how many frames in a row the game's have been longer for it */
    int64_t row[2], row_at;
    unsigned rows, pushed;
    int least;                  /* the refreshes a picture is to stand for at the least: its share of the frame's */
    int hold;                   /* 1: held here until then. 0: given as it comes */
    int sooner, whole;          /* 1: the next picture comes a refresh sooner than that; the pictures given since one did */
    int64_t period;             /* the game's frame at its cap when that is a whole number of refreshes, else 0: its pictures come as they come */
    int apart;                  /* the refreshes the display itself leaves between two (1; its own flip rate's) */
    struct screen_flip queue[SCREEN_ROOM];   /* pictures ready and held, the oldest first */
    unsigned held;
    /* the last picture given to the display */
    int64_t given;              /* its argument, 0 none yet */
    int64_t asked, shows;       /* the tick it was in time for, and the one it shows from as far as is known */
    int64_t to_go;              /* (how long before that tick it was given) */
    int alone, named;           /* (none before it on its way; the display has named it) */
    uint32_t behind[3];         /* how many ticks behind its word was, for pictures alone with half a refresh to go and more */
    int lag;                    /* the most common of these */
    int64_t close;              /* a picture given closer than this before a tick misses it */
    /* what the display says it shows, and since which tick */
    int64_t shown, since;
    /* the smallest spare of the last 512 to 1,024 pictures: how long before their refresh they were ready (below 0: late) */
    int64_t spare[2];           /* (of the 512 before, and of those since) */
    unsigned spares;            /* (pictures since; + SCREEN_SPARES when there were 512 before) */
    int64_t usual;              /* the spare a picture usually has, by those since the last late one */
    unsigned steady;            /* (how many those are, SCREEN_FEW at the most) */
    struct screen_counts n;
};

static inline void screen_start(struct screen_even *s, int64_t refresh, int64_t now) {
    memset(s, 0, sizeof *s);
    s->refresh = refresh, s->tick_at = now, s->frame = s->least = s->hold = s->apart = 1, s->close = SCREEN_CLOSE_NS;
    s->n.least_spare = s->spare[0] = s->spare[1] = s->row[0] = s->row[1] = INT64_MAX;
}

/* the spares of before say nothing about the pictures to come: a hitch, another cap */
static inline void screen_forget(struct screen_even *s) { s->spare[0] = s->spare[1] = INT64_MAX, s->spares = 0, s->steady = 0; }

/* the display shows a picture from `tick` on, which was to be shown from `due`: every one after it has so much longer until its refresh, and
   so would those have had that came before */
static inline void screen_moved(struct screen_even *s, int64_t due, int64_t tick) {
    if (s->least <= 1 || tick <= due) return;
    s->steady = 0;
    for (int i = 0; i < 2; i++)
        if (s->spare[i] != INT64_MAX) s->spare[i] += (tick - due) * s->refresh;
}

/* the tick that has passed at `now`, counted on from the last one seen (the thread that sees them may be late) */
static inline int64_t screen_tick_at(const struct screen_even *s, int64_t now) {
    return now > s->tick_at ? s->tick + (now - s->tick_at) / s->refresh : s->tick;
}

/* whether a picture given now stands clear of the one before it */
static inline int screen_may(const struct screen_even *s, int64_t now) {
    return !s->refresh || !s->hold || !s->given || s->least <= 1 || screen_tick_at(s, now) + 1 - s->shows >= s->least - s->sooner;
}

/* how many pictures a frame of the game's is shown as, the most of late: 1, or what frame generation makes of it */
static inline int screen_pictures(const struct screen_even *s) {
    const int most = s->made[0] > s->made[1] ? s->made[0] : s->made[1];
    return most > 1 ? most : 1;
}

/* how much longer than it needs to every picture of late waited for its refresh, or how much longer they usually wait than a refresh more
   than that, which is room enough for one that comes late (one that is later still leaves the picture before it for longer, and is not
   waited for by all). 0 and less: none does */
static inline int64_t screen_over(const struct screen_even *s) {
    if (!s->refresh || s->least <= 1 || s->spares < SCREEN_FEW) return 0;
    const int64_t over = (s->spare[0] < s->spare[1] ? s->spare[0] : s->spare[1]) - s->close - SCREEN_TARGET_NS;
    const int64_t usual = s->steady < SCREEN_USUAL ? 0 : s->usual - s->refresh - s->close - SCREEN_TARGET_NS;
    return over > usual ? over : usual;
}

/* the spares known, as if the pictures had come so much later already */
static inline void screen_spend(struct screen_even *s, int64_t ns) {
    if (s->spare[0] != INT64_MAX) s->spare[0] -= ns;
    if (s->spare[1] != INT64_MAX) s->spare[1] -= ns;
    s->usual -= ns;
}

/* a picture has gone to the display at `now` */
static inline void screen_given(struct screen_even *s, int64_t argument, int64_t now) {
    if (!s->refresh) return;
    const int64_t next = screen_tick_at(s, now) + 1, to_go = s->tick_at + (next - s->tick) * s->refresh - now;
    const int64_t after = s->given ? s->shows + s->apart : next;   /* (one a refresh, or what the display leaves) */
    s->alone = !s->given || s->named;
    s->to_go = after > next ? to_go + (after - next) * s->refresh : to_go;
    if (s->given) screen_moved(s, s->shows + s->least, after > next ? after : next);
    if (s->sooner && s->given && (after > next ? after : next) < s->shows + s->least) screen_spend(s, s->refresh), s->whole = 0;
    /* (frame generation's pictures in a row, with time to spare: nothing else ends that, screen_later leaves the game's frames alone then) */
    s->sooner = s->whole++ >= 3 && s->hold && screen_pictures(s) > 1 && screen_over(s) >= s->refresh;
    s->asked = s->shows = after > next ? after : next;
    s->given = argument, s->named = 0;
    if (s->to_go < s->close) s->n.unsure++;
    if (s->least <= 1 && screen_pictures(s) > 1) {   /* (none held here: how long they wait at the display) */
        s->n.spares++, s->n.spare_ns += s->to_go;
        if (s->to_go < s->n.least_spare) s->n.least_spare = s->to_go;
    }
}

/* a picture is ready: 1 when it is the display's at once, 0 when it is held here. -1: no room (the caller gives the held ones first) */
static inline int screen_ready(struct screen_even *s, const struct screen_flip *f) {
    if (s->refresh && s->given && s->least > 1) {
        const int64_t due = s->tick_at + (s->shows + s->least * (int64_t)(1 + s->held) - s->tick) * s->refresh;
        const int64_t spare = due - f->ready;
        if (spare > -s->least * s->refresh) {   /* (later than that is a hitch or a load, not the frames' work) */
            if (spare < s->spare[1]) s->spare[1] = spare;
            if (++s->spares == 2 * SCREEN_SPARES || s->spares == SCREEN_SPARES)
                s->spare[0] = s->spare[1], s->spare[1] = INT64_MAX, s->spares = SCREEN_SPARES;
            s->n.spares++, s->n.spare_ns += spare;
            if (spare < s->n.least_spare) s->n.least_spare = spare;
            if (spare < 0) s->n.late++;
            else s->steady += s->steady < SCREEN_FEW, s->usual = s->steady == 1 ? spare : s->usual + (spare - s->usual) / (int64_t)s->steady;
        } else {
            screen_forget(s);
        }
    }
    if (!s->held && screen_may(s, f->ready)) return 1;
    if (s->held == SCREEN_ROOM) return -1;
    s->queue[s->held++] = *f;
    return 0;
}

/* whether the oldest one held has waited for longer than any rule here asks for: the display names none (nothing is shown, the console's
   own screen is up), so it goes */
static inline int screen_too_long(const struct screen_even *s, int64_t now) {
    return s->held && (!s->refresh || now - s->queue[0].ready > (s->least * (int64_t)(1 + s->held) + 2) * s->refresh);
}

/* the next held picture, when its turn has come (or `all`: whatever its turn): 1, and it is out of the queue */
static inline int screen_next(struct screen_even *s, int64_t now, int all, struct screen_flip *out) {
    if (!s->held || (!all && !screen_may(s, now))) return 0;
    *out = s->queue[0];
    memmove(s->queue, s->queue + 1, --s->held * sizeof s->queue[0]);
    s->n.held++, s->n.held_ns += now - out->ready;
    if (all) s->n.forced++;
    return 1;
}

/* a refresh was seen at `now`: a new one each time. The thread wakes a little late, never early: the ticks' line follows the earliest */
static inline void screen_tick(struct screen_even *s, int64_t now) {
    if (!s->refresh || now - s->tick_at < s->refresh / 4) return;   /* (a wait that did not wait) */
    int64_t n = (now - s->tick_at + s->refresh / 16) / s->refresh;
    if (n < 1) n = 1;
    const int64_t line = s->tick_at + n * s->refresh, off = now - line;
    s->tick += n;
    s->tick_at = off < 0 || n > 8 ? now : line + (off < s->refresh / 256 ? off : s->refresh / 256);
}

/* a picture is due that the display has not named: its word is worth another look, a moment after the tick */
static inline int screen_due(const struct screen_even *s) { return s->given && !s->named && s->tick - s->lag >= s->shows; }

/* the display says, after a tick, that it shows the picture with this argument. `last`: no more looks for this tick */
static inline void screen_shown(struct screen_even *s, int64_t argument, int last) {
    if (argument != s->shown) {
        if (s->shown) {
            const int64_t stood = s->tick - s->since;
            s->n.stood[stood < 1 ? 0 : stood > SCREEN_STOOD ? SCREEN_STOOD - 1 : stood - 1]++;
        }
        s->shown = argument, s->since = s->tick;
    }
    if (!s->given || s->named) return;
    if (argument >= s->given) {
        const int64_t behind = s->tick - s->asked;
        s->named = 1;
        if (s->to_go >= s->refresh / 2 && s->alone && behind >= 0 && behind < 3) {
            if (++s->behind[behind] >= 64) s->behind[0] /= 2, s->behind[1] /= 2, s->behind[2] /= 2;
            s->lag = s->behind[2] > s->behind[1] && s->behind[2] > s->behind[0] ? 2 : s->behind[1] > s->behind[0] ? 1 : 0;
        }
        if (s->tick - s->lag > s->shows) screen_moved(s, s->shows, s->tick - s->lag), s->shows = s->tick - s->lag;
        if (s->alone && s->shows == s->asked && s->to_go < s->close) s->close -= (s->close - s->to_go) / 16;   /* (in time after all) */
    } else if (last && screen_due(s)) {
        if (s->shows == s->asked) {
            s->n.missed++;
            if (s->alone && s->to_go < s->refresh / 2 && s->to_go + s->refresh / 32 > s->close) s->close = s->to_go + s->refresh / 32;
        }
        screen_moved(s, s->shows, s->tick - s->lag + 1);
        s->shows = s->tick - s->lag + 1;
    }
}

/* frame generation gave a frame's last picture to the display `late` ns after its time on the game's timeline */
static inline void screen_behind(struct screen_even *s, int64_t late, int64_t now) {
    if (now - s->row_at > SCREEN_MADE_NS) s->row[0] = s->row[1] = INT64_MAX, s->rows = 0;   /* (nothing of late: another multiplier, a hitch) */
    s->row_at = now;
    if (late < s->row[1]) s->row[1] = late;
    if (++s->rows % SCREEN_BEHIND == 0) s->row[0] = s->row[1], s->row[1] = INT64_MAX;
}

/* how much longer the game's next frame is to be for it: an eighth of what every one of late was behind, a sixteenth of a frame at the most,
   until that is a millisecond (60 and twice, 35 ms behind: a second). 300 frames of it at the most, then a rest: what it does not cure is not a row */
static inline int64_t screen_row(struct screen_even *s, int64_t line, int64_t now) {
    const int64_t row = s->row[0] < s->row[1] ? s->row[0] : s->row[1];
    if (s->rows < SCREEN_BEHIND || now - s->row_at > SCREEN_MADE_NS || row < SCREEN_TARGET_NS) {
        if (s->pushed <= SCREEN_PUSHES || ++s->pushed > SCREEN_RESTS) s->pushed = 0;
        return 0;
    }
    if (++s->pushed > SCREEN_RESTS) s->pushed = 1;
    if (s->pushed > SCREEN_PUSHES) return 0;
    const int64_t later = row / 8 < line / 16 ? row / 8 : line / 16;
    s->n.laters++, s->n.later_ns += later;
    return later;
}

/* a frame's period on this display: a whole number of refreshes where the cap is within 0.6 % of one, less 20 millionths, so that the
   game never falls behind the display however well its refresh is known (screen_later holds it back); else the period as it is. With frame
   generation 20 millionths more: its pictures have a timeline of their own, smoothed over many of the game's frames, which is not to be
   moved about, and a game a little faster than the display would leave them waiting for longer and longer. So one of them stands for a
   refresh more every few minutes. `least`: the refreshes the frame then has */
static inline int64_t screen_period(struct screen_even *s, int64_t period, int *least, int64_t now) {
    *least = 1, s->period = 0;
    if (!s->refresh || period <= 0) return period;
    const int64_t whole = (period + s->refresh / 2) / s->refresh, line = whole * s->refresh, off = line > period ? line - period : period - line;
    if (whole >= 1 && off * 1000 <= period * 6) {
        *least = whole > 4 ? 4 : (int)whole;
        if (screen_pictures(s) > 1) return line + line / 50000 + screen_row(s, line, now);
        return s->period = line - line / 50000;
    }
    const int64_t under = period / s->refresh;   /* (45 at 119.88 Hz: 2.66 refreshes, each for 2 at the least) */
    *least = under < 1 ? 1 : under > 4 ? 4 : (int)under;
    return period;
}

/* how much longer the game's next frame is to be: a part of what the pictures wait for longer than they need to */
static inline int64_t screen_later(struct screen_even *s) {
    const int64_t over = s->period ? screen_over(s) : 0;
    if (over < 16) return 0;
    const int64_t later = over / 8 < s->period / 16 ? over / 8 : s->period / 16;   /* (a sixteenth of a frame at the most: nothing to see) */
    screen_spend(s, later);
    s->n.laters++, s->n.later_ns += later;
    return later;
}

/* a picture's share of its frame's refreshes, one at the least */
static inline void screen_share(struct screen_even *s) {
    const int share = s->frame / screen_pictures(s), least = share > 1 ? share : 1;
    if (least == s->least) return;
    s->least = least;
    screen_forget(s);
}

/* the game's frames have at least so many refreshes from now on */
static inline void screen_least(struct screen_even *s, int least) { s->frame = least, screen_share(s); }

/* a frame of the game's is on its way as so many pictures. 0: nothing told, the time alone goes on (frame generation is off again) */
static inline void screen_made(struct screen_even *s, int pictures, int64_t now) {
    if (now - s->made_at >= SCREEN_MADE_NS) {
        s->made[0] = now - s->made_at < 2 * SCREEN_MADE_NS ? s->made[1] : 0;
        s->made[1] = 0, s->made_at = now;
    }
    if (pictures > s->made[1]) s->made[1] = pictures;
    screen_share(s);
}

/* ---- the display's refresh, from the times at which the waits for it end ---- */
enum { SCREEN_GAPS = 15 };
struct screen_clock {
    int64_t at, gap[SCREEN_GAPS];
    unsigned n;
    int64_t from_at, from_tick;
};
static inline int64_t screen_gap(const struct screen_clock *c) {   /* the middle one of the last 15 */
    int64_t g[SCREEN_GAPS];
    for (int i = 0; i < SCREEN_GAPS; i++) {
        int j = i;
        for (; j > 0 && g[j - 1] > c->gap[i]; j--) g[j] = g[j - 1];
        g[j] = c->gap[i];
    }
    return g[SCREEN_GAPS / 2];
}
/* a wait ended at `now`: 1 when the refresh is known now and was not, or is another. Of the two that a console's display has it is taken
   by name first, then measured over all the ticks since */
static inline int screen_measure(struct screen_even *s, struct screen_clock *c, int64_t now) {
    static const int64_t kinds[] = {8341667, 16683333};
    if (c->at) c->gap[c->n++ % SCREEN_GAPS] = now - c->at;
    c->at = now;
    if (c->n < SCREEN_GAPS) return 0;
    if (s->refresh) {
        if (c->n % 64) return 0;
        const int64_t ticks = s->tick - c->from_tick, gap = screen_gap(c);
        if (gap * 5 < s->refresh * 6 && gap * 6 > s->refresh * 5) {
            const int64_t mean = ticks >= 256 ? (s->tick_at - c->from_at) / ticks : 0;
            if (mean > s->refresh - s->refresh / 1000 && mean < s->refresh + s->refresh / 1000) s->refresh = mean;
            return 0;
        }
    }
    const int64_t gap = screen_gap(c);
    if (gap < 4000000 || gap > 50000000) return 0;   /* (no display's) */
    int64_t refresh = gap;
    for (unsigned i = 0; i < sizeof kinds / sizeof kinds[0]; i++)
        if (gap > kinds[i] - kinds[i] / 50 && gap < kinds[i] + kinds[i] / 50) refresh = kinds[i];
    s->refresh = refresh, s->tick++, s->tick_at = now;
    s->given = s->shown = 0, s->named = 0;
    memset(s->behind, 0, sizeof s->behind), s->lag = 0, s->close = SCREEN_CLOSE_NS;
    screen_forget(s);
    c->from_at = now, c->from_tick = s->tick, c->n = SCREEN_GAPS;
    return 1;
}

#endif
