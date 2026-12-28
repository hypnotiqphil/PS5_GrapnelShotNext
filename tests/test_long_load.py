"""A loading that does not end tells where it stands (host/posix/ps5_long_load.h, in hos_thread.c's ten-second report).

Seen once on the PC (27/12/2026): pictures went on at 60 a second with five draws each, for good, and the log could not say which thread held the loading up. The watch asks the threads
after 40 seconds of that, once a session; never in play, in a menu, in the loadings the console has (7 seconds at the most), before Link has been there, in a movie, nor when the
pictures themselves stop, which the watch beside it is for. Then the source: the report calls it with its own period, the renderer's counts and the game's state.

python -I -B tests/test_long_load.py [--cc clang]
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]
CODE = r"""
#include "host/posix/ps5_long_load.h"
#include <stdio.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
static struct long_load s;
static int64_t p, d;
static int tell(int reports, int frames, int draws, int link) {   /* that many reports of ten seconds: how often it asked */
    int n = 0;
    for (int i = 0; i < reports; i++) p += frames, d += (int64_t)frames * draws, n += long_load(&s, 10.0, p, d, link);
    return n;
}
static void fresh(void) { struct long_load z = {0}; s = z, p = d = 0; }
int main(void) {
    CHECK(tell(30, 600, 5, 0) == 0);                     /* the start, no Link yet */
    CHECK(tell(60, 600, 2, 1) == 0 && tell(60, 600, 1, 1) == 0);   /* the title's movie after a game, any movie: one draw or two */
    CHECK(tell(60, 520, 1400, 1) == 0);                  /* play */
    for (int i = 0; i < 80; i++) {                       /* loadings: a report with next to no draws, two at the most, between play */
        CHECK(tell(1 + i % 2, 600, 5, 1) == 0);
        CHECK(tell(3, 500, 900, 1) == 0);
    }
    CHECK(tell(30, 600, 60, 1) == 0);                    /* a menu left open */
    CHECK(tell(3, 600, 5, 1) == 0);                      /* the loading that does not end: not after 30 s, */
    CHECK(tell(1, 600, 5, 1) == 1);                      /* after 40, */
    CHECK(tell(500, 600, 5, 1) == 0);                    /* once; */
    CHECK(tell(5, 520, 1400, 1) == 0 && tell(20, 600, 5, 1) == 0);   /* and once a session */
    fresh();
    CHECK(tell(30, 0, 0, 1) == 0 && tell(30, 20, 0, 1) == 0);        /* no pictures, or two a second: the other watch's */
    CHECK(tell(4, 60, 5, 1) == 1);                       /* a slow console's loading, six a second */
    fresh();
    p = 5000, d = 4000000;                               /* the first report of a game that has long run */
    CHECK(tell(1, 600, 5, 1) == 0 && tell(3, 600, 5, 1) == 0 && tell(1, 600, 5, 1) == 1);
    fresh();
    p = 6000, d = 9000000; CHECK(long_load(&s, 10.0, p, d, 1) == 0);
    d = 0; CHECK(tell(3, 600, 5, 1) == 0);               /* counts that begin again: no period of its own */
    fresh();
    for (int i = 0; i < 15; i++) { p += 180, d += 900; CHECK(long_load(&s, 3.0, p, d, 1) == (i == 13)); }   /* reports every 3 s: by the time, not their number */
    puts("ok");
    return 0;
}
"""


def main():
    ap = argparse.ArgumentParser(); ap.add_argument("--cc", default="clang"); a = ap.parse_args()
    with tempfile.TemporaryDirectory() as t:
        c, exe = Path(t) / "t.c", Path(t) / "t.exe"
        c.write_text(CODE, encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT), str(c), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        assert r.returncode == 0 and r.stdout.strip() == "ok", r.stdout + r.stderr
    s = (ROOT / "host/hos_thread.c").read_text(encoding="utf-8")
    report = s[s.index("static void sched_report(int number, double period_s"):]
    assert "long_load(&watch, period_s, presents, draws, game_state(&event, &loading, &child))" in report
    at = report.index("a loading that does not end? Its threads are asked where they are")
    for name in ("sead::MainThread", "SceneLowPriority", "BancModule", "ARes Loading"):
        assert name in report[at - 900:at], name
    assert "mkw_vk" not in report[at - 900:at + 300]   # (asking the renderer's own threads ended the game once)
    print("test_long_load: ok")


if __name__ == "__main__":
    main()
