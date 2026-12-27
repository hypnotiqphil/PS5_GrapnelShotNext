#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The title's way out on the PS5 (host/posix/ps5_relaunch.h), its calls made up: the close work first, then a thread that ends the process by itself if it is
still there after some seconds, and only then the shell is asked to close it. Seen on a console on 27/12/2026: the shell was asked, and the title was still there
41 s later, its picture standing."""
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

with tempfile.TemporaryDirectory() as d:
    c, exe = os.path.join(d, "t.c"), os.path.join(d, "t")
    with open(c, "w") as f:
        f.write(C)
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(ROOT, "host", "posix"), c, "-o", exe], check=True)
    r = subprocess.run([exe], capture_output=True, text=True)
    print(r.stdout, end="")
    # the real calls: each of the two ways hands the last way out over, and the exit says what the shell answered
    src = open(os.path.join(ROOT, "host", "posix", "ps5_relaunch.c")).read()
    out = open(os.path.join(ROOT, "host", "posix", "ps5_platform.c")).read()
    wired = src.count("sleep_ms, exit_title, end_later}") == 2 and "_exit(0);" in src and "exit: the shell answered" in out
    print("PASS" if r.returncode == 0 and wired else "FAIL", "the title's way out")
    raise SystemExit(0 if r.returncode == 0 and wired else 1)
