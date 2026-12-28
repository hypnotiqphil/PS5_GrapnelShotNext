"""The console's samples of the render thread (host/posix/ps5_samples.c), on this PC (Linux; no game, no console).

A thread that spends two parts of its time in one function, one in another and some in the C library: found so in samples.txt, the library's with who called it; none
in a view of few draws, and nothing at all without the setting."""
import argparse
import bisect
import os
import shutil
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cxx", "{cxx}"]
TEST = r"""
#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
void hos_ps5_samples_poll(void);
static pthread_t worker; static volatile int asked, stop, few = 1; volatile uint64_t sink; static char from[1 << 16], to[1 << 16];
int hos_posix_signal(const char *p, int sig) { if (strcmp(p, "mkw_vk replay")) abort(); asked++; return !pthread_kill(worker, sig); }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int rx_control_frame_info(int64_t *p, int64_t *d, int *w, int *h) { static int64_t P = 1, D; P += 6, D += 6 * (few ? 200 : 2500); *p = P, *d = D, *w = *h = 1; return 1; }
const char *hos_ps5_data_root(void) { return getenv("OUT"); }
void hos_log(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); }
__attribute__((noinline)) void spin_a(double t) { while (now() < t) for (int i = 0; i < 20000; i++) sink += (uint64_t)i * i; }
__attribute__((noinline)) void spin_b(double t) { while (now() < t) for (int i = 0; i < 20000; i++) sink ^= (uint64_t)i * i; }
__attribute__((noinline)) void copies_c(double t) { while (now() < t) { for (int i = 0; i < 40; i++) memcpy(to, from, sizeof to - (size_t)(sink & 7)); from[5]++; } }
static void *work(void *x) { while (!stop) { spin_a(now() + 0.008), spin_b(now() + 0.004), copies_c(now() + 0.004); } return x; }
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    pthread_create(&worker, NULL, work, NULL);
    hos_ps5_samples_poll(), hos_ps5_samples_poll();
    usleep(700000);
    printf("in a view of few draws: %d\n", asked);
    few = 0;
    usleep(3300000);
    printf("in a busy one: %d\n", asked);
    stop = 1, pthread_join(worker, NULL);
    _exit(0);
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="gcc")
    parser.parse_args()
    if not sys.platform.startswith("linux"):
        print("SKIP: Linux only")
        return
    code = (ROOT / "host/posix/win32_posix.c").read_text(encoding="utf-8")
    assert "int hos_posix_signal(const char *prefix, int sig) {" in code and '"ps5_samples.c",' in (ROOT / "builder/crates/build-compile/src/ps5.rs").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="ps5-samples-") as tmp:
        c, exe = Path(tmp) / "t.c", Path(tmp) / "t"
        c.write_text(TEST, encoding="utf-8")
        subprocess.run([shutil.which("gcc") or "cc", "-O1", "-g0", "-no-pie", "-fno-pie", "-Wall", "-Wextra", "-Wno-unused-parameter", str(c), str(ROOT / "host/posix/ps5_samples.c"), "-o", str(exe), "-lpthread"], check=True)
        env = {k: v for k, v in os.environ.items() if not k.startswith("HOOKSHOT_")}
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30, env={**env, "OUT": tmp})
        assert r.returncode == 0 and "in a busy one: 0\n" in r.stdout and not (Path(tmp) / "samples.txt").exists(), "without the setting something ran: " + r.stdout
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30, env={**env, "OUT": tmp, "HOOKSHOT_PS5_SAMPLES": "1500", "HOOKSHOT_PS5_SAMPLES_US": "500", "HOOKSHOT_PS5_SAMPLES_WRITE_S": "0.9"})
        print(r.stdout.strip())
        assert r.returncode == 0, r.stderr[-800:]
        assert "in a view of few draws: 0\n" in r.stdout, "looked at in a view of few draws"
        syms = sorted((int(f[0], 16), f[2]) for f in (l.split() for l in subprocess.run(["nm", str(exe)], capture_output=True, text=True, check=True).stdout.splitlines()) if len(f) == 3 and f[1] in "tT")
        at = [s[0] for s in syms]
        head, *rows = (Path(tmp) / "samples.txt").read_text().splitlines()
        print(head)
        own, asked = Counter(), Counter()
        end = next(a for a, n in syms if n == "_fini")
        for l in rows:
            a, by, n = l.split()
            a, by, n = int(a, 16), int(by, 16), int(n)
            name = lambda v: syms[bisect.bisect_right(at, v) - 1][1]
            if at[0] <= a < end:
                own[name(a)] += n
            else:
                asked[name(by) if by else "?"] += n
        total = sum(own.values()) + sum(asked.values())
        print(total, dict(own), dict(asked))
        assert total > 2000, "too few samples"
        a, b = own["spin_a"] / total, own["spin_b"] / total
        assert 0.38 < a < 0.62 and 0.17 < b < 0.33, "not where the time went"
        assert asked["copies_c"] > 0.6 * sum(asked.values()), "the library's callers not found"
    print("OK")


if __name__ == "__main__":
    main()
