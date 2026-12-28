"""std::chrono::steady_clock by the time stamp counter on the console (host/posix/ps5_steady_clock.c; no game, no console).

The real function and tsc_clock.h's measured rate, linked as the console's build links them (--wrap): the clock goes on where the system's was, keeps its rate,
never goes back, from any thread; the switch gives the system's back; libc++'s waits take no such time as it is; and the build has it."""
import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NAME = "_ZNSt3__16chrono12steady_clock3nowEv"
TEST = r"""
#define HOS_TSC_CLOCK_START
#include <pthread.h>
#include "HOST/tsc_clock.h"
volatile int hos_tsc_qpc;
HosTscClock hos_tsc_clk;
#include "HOST/ps5_steady_clock.c"
static long system_reads;
int64_t NAME(void);
int64_t __real_NAME(void) {
    struct timespec t;
    __atomic_fetch_add(&system_reads, 1, __ATOMIC_RELAXED);
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}
static int64_t mono(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec; }
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static void *watch(void *back) {   /* (each thread sees it go forward only) */
    int64_t last = 0;
    for (int i = 0; i < 300000; i++) { const int64_t t = __wrap_NAME(); if (t < last) *(long *)back += 1; last = t; }
    return NULL;
}
int main(int c, char **v) {
    const int off = c > 1 && !strcmp(v[1], "off");
    int64_t a = __wrap_NAME();
    CHECK(system_reads == 1);   /* (not measured yet: the system's) */
    HosTscPair none = {0};
    HosTscClock clk;
    char line[400];
    CHECK(hos_tsc_clock_start(1, &none, 200000000, &clk, line, sizeof line));
    hos_tsc_clk = clk;
    __atomic_store_n(&hos_tsc_qpc, 1, __ATOMIC_RELEASE);
    int64_t b = __wrap_NAME();
    CHECK(b > a && hos_ps5_steady_tsc() == !off);
    CHECK(system_reads == (off ? 2 : 1));
    /* one clock before and after, and the same rate: 1 ms apart at the most after 300 ms (a PC's rate is measured as the console's is) */
    struct timespec rest = {0, 300000000};
    nanosleep(&rest, NULL);
    int64_t worst = 1000000000;
    for (int i = 0; i < 50; i++) { const int64_t m = mono(), s = __wrap_NAME(), n = mono(), d = s < m ? m - s : s > n ? s - n : 0; if (d < worst) worst = d; }
    CHECK(worst < 1000000);
    long back[4] = {0};
    pthread_t t[4];
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, watch, &back[i]);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    CHECK(!back[0] && !back[1] && !back[2] && !back[3]);
    CHECK(off ? system_reads > 1200000 : system_reads == 1);
    printf("%s: %.3f ms from the system's at the most\n", off ? "off" : "on", worst / 1e6);
    return 0;
}
"""


def build_has_it():
    link = (ROOT / "builder/crates/build-compile/src/ps5.rs").read_text(encoding="utf-8")
    names = re.search(r"pub const POSIX_SOURCES: \[&str; (\d+)\] = \[(.*?)\];", link, re.S)
    listed = re.findall(r'"([\w.]+)"', names[2])
    assert int(names[1]) == len(listed) and "ps5_steady_clock.c" in listed, "the console's build does not compile ps5_steady_clock.c"
    assert f'const CLOCK_WRAPS: [&str; 1] = ["{NAME}"];' in link and "args.extend(CLOCK_WRAPS.iter()" in link, "steady_clock::now is not wrapped at the link"


def waits_take_what_is_left():
    """The kit's own libc++, where it is: a wait until a steady_clock time asks how long that is from now"""
    headers = ROOT.parent / "kit/sdk/target/include/c++/v1"
    if not headers.is_dir():
        return print("the kit is not here: its libc++ not looked at")
    config = (headers / "__config").read_text(encoding="utf-8")
    where = [m.start() for m in re.finditer(r"define _LIBCPP_HAS_COND_CLOCKWAIT", config)]
    assert len(where) == 2 and all(re.search(r"__ANDROID__|_LIBCPP_GLIBC_PREREQ", config[w - 200:w]) for w in where), "another system waits on the monotonic clock now"
    wait = (headers / "__condition_variable/condition_variable.h").read_text(encoding="utf-8")
    left = wait[wait.index("template <class _Clock>\ninline void condition_variable::__do_timed_wait("):]
    assert "wait_for(__lk, __tp - _Clock::now());" in left[:400], "a wait until a steady_clock time is not a wait for what is left of it"


def main():
    argparse.ArgumentParser(description=__doc__).parse_args()
    build_has_it()
    waits_take_what_is_left()
    cc = shutil.which("gcc") or shutil.which("clang")
    with tempfile.TemporaryDirectory(prefix="ps5-steady-") as tmp:
        c = Path(tmp) / "test.c"
        c.write_text(TEST.replace("HOST", str(ROOT / "host/posix")).replace("NAME", NAME), encoding="utf-8")
        for name, flags in [("plain", ["-O2"]), ("tsan", ["-g", "-fsanitize=thread"]), ("asan", ["-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"])]:
            exe = Path(tmp) / name
            subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-pthread", *flags, str(c), "-o", str(exe)], check=True)
            for way, env in [("on", {}), ("off", {"HOOKSHOT_PS5_STEADY_TSC": "0"})]:
                r = subprocess.run([str(exe), way], env=env, capture_output=True, text=True, timeout=60)
                print(name, r.stdout.strip() or r.stderr.strip())
                if r.returncode:
                    sys.exit(1)
    print("OK")


if __name__ == "__main__":
    main()
