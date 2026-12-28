// ps5_long_load.h: a loading that does not end tells where it stands (27/12/2026).
//
// Once in some 700 loadings on the PC one never ended: frames went on at 60 a second with five draws each, the game's files had all been read, and the log could not say which thread held it up.
// The watch for a stopped picture (hos_thread.c sched_report) sees nothing then: there are pictures. So the same report, every ten seconds, counts how long frames have come with next to nothing
// drawn once Link has been there; after 40 seconds the threads that make a loading are asked where they are, once a session. The longest of 81 loadings on the console took 7. A movie of that
// length is taken for one too: some lines in the log for nothing.
#ifndef PS5_LONG_LOAD_H
#define PS5_LONG_LOAD_H
#include <stdint.h>

#define LONG_LOAD_S 40
#define LONG_LOAD_DRAWS 8   /* (a frame of a loading has five or six, one of play hundreds, one of a menu fifty and more) */

struct long_load { int64_t presents, draws; double few_s; int told; };

/* at each report, period_s after the last: the renderer's counts so far, and whether Link has been there. 1 when the threads are to be asked */
static inline int long_load(struct long_load *s, double period_s, int64_t presents, int64_t draws, int link) {
    const int64_t frames = presents - s->presents, drawn = draws - s->draws;
    s->presents = presents, s->draws = draws;
    const int few = link && drawn >= 0 && frames >= 5 * period_s && drawn < LONG_LOAD_DRAWS * frames;   /* (fewer frames than five a second: the other watch's) */
    s->few_s = few ? s->few_s + period_s : 0;
    if (s->few_s < LONG_LOAD_S || s->told) return 0;
    return s->told = 1;
}
#endif
