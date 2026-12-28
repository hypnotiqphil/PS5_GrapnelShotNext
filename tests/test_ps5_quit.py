#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The title's way out on the PS5 (host/posix/ps5_relaunch.h), its calls made up: the close work first, then a thread that ends the process by itself if it is
still there after some seconds, and only then the shell is asked to close it. Seen on a console on 27/12/2026: the shell was asked, and the title was still there
41 s later, its picture standing. And why, on 28/12/2026: it had never been asked. What every stream held was written out first, and one stream's writer never let go of it, the
log's, which the console's disk keeps busy nearly all the time. So that is waited for a second at most (host/posix/ps5_flush.h)."""
import os
import subprocess
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
C = r"""
#include <string.h>
#include "ps5_relaunch.h"
static char did[512];
static int close_done, answer;
static void add(const char *w) { strcat(did, w), strcat(did, ";"); }
static void say(const char *l) { if (strstr(l, "did not end")) add("late"); }
static int close_work(unsigned ms) { add(ms == 15000 ? "close" : "close?"); return close_done; }
static int load_exec(const char *p) { add(p); return answer; }
static void sleep_ms(unsigned ms) { (void)ms; }
static void exit_title(void) { add("exit"); }
static void end_later(unsigned ms) { char w[40]; snprintf(w, sizeof w, "end in %u", ms); add(w); }
static int same(const char *what, const char *want) {
    const int ok = !strcmp(did, want);
    printf("%s: %s%s%s\n", ok ? "ok" : "FAIL", what, ok ? "" : ": ", ok ? "" : did);
    did[0] = 0;
    return ok;
}
int main(void) {
    HosPs5Relaunch o = {say, close_work, load_exec, sleep_ms, exit_title, end_later};
    int ok = 1;
    close_done = 1;
    hos_ps5_quit_run(&o);
    ok &= same("Quit: the close work, the last way out armed, then the shell", "close;end in 8000;exit;");
    close_done = 0;
    hos_ps5_quit_run(&o);
    ok &= same("a close work that does not end holds nothing up", "close;late;end in 8000;exit;");
    close_done = 1, answer = -1;
    hos_ps5_relaunch_run(&o);
    ok &= same("started again, refused: closed the same way", "close;/app0/eboot.bin;end in 8000;exit;");
    o.end_later = 0;
    hos_ps5_quit_run(&o);
    ok &= same("without a last way out: as before", "close;exit;");
    return !ok;
}
"""

FLUSH = r"""
#include <string.h>
#include <time.h>
#include "ps5_flush.h"
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static char much[1 << 20];
static void *writer(void *f) { fwrite(much, 1, sizeof much, f); return NULL; }   /* (nobody reads the pipe: it never comes back, and the stream's lock is its own) */
static void *old_way(void *done) { fflush(NULL); __atomic_store_n((int *)done, 1, __ATOMIC_RELEASE); return NULL; }
int main(int argc, char **argv) {
    (void)argc;
    FILE *kept = fopen(argv[1], "w");
    fputs("held", kept);
    double a = now();
    const int all = hos_ps5_flush_streams(1000);
    FILE *back = fopen(argv[1], "r");
    char got[8] = "";
    const size_t n = fread(got, 1, 7, back);
    const int one = all == 1 && n == 4 && !strcmp(got, "held") && now() - a < 0.5;
    printf("%s: nothing in the way: what a stream held is in its file, %.0f ms\n", one ? "ok" : "FAIL", (now() - a) * 1e3);
    int ends[2];
    if (pipe(ends)) return 1;
    FILE *log = fdopen(ends[1], "w");
    setvbuf(log, NULL, _IONBF, 0);
    pthread_t t;
    pthread_create(&t, NULL, writer, log);
    usleep(100000);
    a = now();
    const int some = hos_ps5_flush_streams(1000);
    const double took = now() - a;
    const int two = !some && took > 0.9 && took < 1.6;
    printf("%s: a log whose writer never lets go of it: %.1f s, then on\n", two ? "ok" : "FAIL", took);
    static int done;
    pthread_create(&t, NULL, old_way, &done);
    usleep(1500000);
    const int three = !__atomic_load_n(&done, __ATOMIC_ACQUIRE);
    printf("%s: the way it was is still waiting there\n", three ? "ok" : "FAIL");
    fflush(stdout);
    _exit(!(one && two && three));
}
"""

with tempfile.TemporaryDirectory() as d:
    c, exe = os.path.join(d, "t.c"), os.path.join(d, "t")
    with open(c, "w") as f:
        f.write(C)
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(ROOT, "host", "posix"), c, "-o", exe], check=True)
    r = subprocess.run([exe], capture_output=True, text=True)
    print(r.stdout, end="")
    f, flush = os.path.join(d, "f.c"), os.path.join(d, "f")
    with open(f, "w") as o:
        o.write(FLUSH)
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-pthread", "-I", os.path.join(ROOT, "host", "posix"), f, "-o", flush], check=True)
    q = subprocess.run([flush, os.path.join(d, "held.txt")], stdout=subprocess.PIPE, text=True, timeout=30)
    print(q.stdout, end="")
    # the real calls: each of the two ways hands the last way out over, and the exit says what the shell answered
    src = open(os.path.join(ROOT, "host", "posix", "ps5_relaunch.c")).read()
    out = open(os.path.join(ROOT, "host", "posix", "ps5_platform.c")).read()
    wired = src.count("sleep_ms, exit_title, end_later}") == 2 and "_exit(0);" in src and "exit: the shell answered" in out
    leave = out[out.index("void hos_ps5_exit(int code) {"):]
    wired = wired and "hos_ps5_flush_streams(" in leave and "fflush(" not in leave and "fprintf(" not in leave and "fflush(" not in src and "hos_log_flush" not in src
    good = r.returncode == 0 and q.returncode == 0 and wired
    print("PASS" if good else "FAIL", "the title's way out")
    raise SystemExit(0 if good else 1)
