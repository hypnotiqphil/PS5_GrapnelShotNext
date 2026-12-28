"""The PS5's render thread gets a whole core (CPUs 10 and 11), not the half one of the title's last CPU; the game's threads stay on the other half of the processor; the ways back work.

Until 27/12/2026 hos_reserved_cpus (host/hos_thread.c) kept the last CPU a title may use on the PS5, 12: half of a core whose other half, 13, is the console's own. In the fullest views of
Castle Town and Kakariko, where a frame waits for this thread, its work took 19.0 ms a frame there and 17.5 on a core of its own.

This check cuts the console's branch out of the real function and runs it over made-up machines: the title's 13 CPUs give the core, a console that gives a title fewer falls through to the choice
of before, no render thread keeps none, HOOKSHOT_PS5_AFFINITY=pinned keeps none, HOS_RESERVE_CORE=0 none, HOS_RESERVE_CORE_MASK what it says.

The processor is two halves of four cores with a cache each. With that core kept the game's threads go to CPUs 0 to 7 (hos_thread_pin, HOOKSHOT_PS5_GAME_CPUS) and the recorder to 8, 9 and 12
beside the render thread (gpu/vk/vk_replay.cpp, RX_VK_RECORDER_PIN); with CPU 12 kept, as before, both go where they went.

python -I -B tests/test_ps5_own_core.py [--cc clang]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]

HEAD = r'''
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint64_t title; static int mode; static char said[400];
static int env_on_or(const char *n, int d) { const char *e = getenv(n); return e ? atoi(e) != 0 : d; }
static int ps5_affinity_mode(void) { return mode; }
uint64_t hos_ps5_title_cpus(void) { return title; }
static void hos_log(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(said, sizeof said, f, a); va_end(a); }
'''
TAIL = r'''
typedef unsigned long long DWORD_PTR;
static DWORD_PTR given, calling;   /* (what the last SetThreadAffinityMask was asked; the calling thread's own CPUs) */
static void *GetCurrentProcess(void) { return NULL; }
static int GetProcessAffinityMask(void *p, DWORD_PTR *a, DWORD_PTR *b) { *a = calling, *b = 0xffff; return 1; }
static DWORD_PTR SetThreadAffinityMask(void *h, DWORD_PTR m) { given = m; return 1; }
static void thread_pin(void *h) {
PIN
}
static unsigned long long recorder(void) {
    given = 0;
    const unsigned long long kept = hos_reserved_cpus();
RECORDER
    return given;
}
int main(int argc, char **argv) {
    title = strtoull(argv[1], NULL, 16), mode = atoi(argv[2]);
    if (argc > 3) {
        calling = strtoull(argv[3], NULL, 16);
        thread_pin(NULL);
        const DWORD_PTR game = given;
        printf("%llx %llx|\n", game, recorder());
        return 0;
    }
    const unsigned long long m = hos_reserved_cpus();
    if (hos_reserved_cpus() != m) return 3;   /* (asked again: the same) */
    printf("%llx|%s\n", m, said);
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default="clang")
    o = p.parse_args()
    text = (ROOT / "host/hos_thread.c").read_text(encoding="utf-8").replace("\r\n", "\n")
    at = text.index("uint64_t hos_reserved_cpus(void) {")
    head = text[at:text.index("#if defined(_WIN32)\n    /* (longshot) none where the game is kept", at)]
    if "#ifdef __PROSPERO__" not in head:
        sys.exit("FAIL: the console's branch is not in hos_reserved_cpus any more")
    pin = text[text.index("static uint64_t ps5_game_cpus(uint64_t reserved) {"):text.index("#endif\nvoid hos_thread_pin(void *h, const char *name) {")]
    body = text[text.index("void hos_thread_pin(void *h, const char *name) {\n") + len("void hos_thread_pin(void *h, const char *name) {\n"):]
    body = body[:body.index("    static NameSpec pins[24]")]
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8").replace("\r\n", "\n")
    rec = replay[replay.index('    const char* pin = getenv("RX_VK_RECORDER_PIN");'):]
    rec = rec[:rec.index("    ::mkwvk::logf(")].replace("host && host->reserved_cpus ? host->reserved_cpus() : 0", "kept").replace("nullptr", "NULL").replace("if (!pin || !*pin) return;", "if (!pin || !*pin) return 0;")
    rec = rec.replace("GetCurrentThread()", "NULL").replace("const bool ok", "const int ok")
    # (what comes after the console's branch: the choice of before, here a mark)
    code = HEAD + head + "    return mask = 0x5555;   /* (the choice of before) */\n}\n" + pin + TAIL.replace("PIN\n", body, 1).replace("RECORDER\n", rec, 1)
    cases = [
        # title, mode, environment, the mask, a word of the log line
        ("1fff", 0, {"RX_VK_ASYNC": "1"}, "c00", "a whole core"),
        ("ffff", 0, {"RX_VK_ASYNC": "1"}, "c00", "a whole core"),
        ("1fff", 1, {}, "c00", "a whole core"),
        ("0fff", 0, {"RX_VK_ASYNC": "1"}, "5555", ""),            # fewer CPUs than were measured: as before
        ("1fff", 0, {}, "0", ""),                                  # no render thread: none kept
        ("1fff", 0, {"RX_VK_ASYNC": "0"}, "0", ""),
        ("1fff", 2, {"RX_VK_ASYNC": "1"}, "0", ""),                # HOOKSHOT_PS5_AFFINITY=pinned
        ("1fff", 0, {"RX_VK_ASYNC": "1", "HOS_RESERVE_CORE": "0"}, "0", "no core reserved"),
        ("1fff", 0, {"RX_VK_ASYNC": "1", "HOS_RESERVE_CORE_MASK": "1000"}, "1000", "override"),   # the way back
        ("1fff", 0, {"RX_VK_ASYNC": "1", "HOS_RESERVE_CORE_MASK": "zz"}, "0", "not a valid hex"),
    ]
    with tempfile.TemporaryDirectory() as d:
        c, exe = Path(d) / "t.c", Path(d) / "t"
        c.write_text(code, encoding="utf-8")
        r = subprocess.run([o.cc, "-std=gnu2x", "-D__PROSPERO__=1", "-Wall", "-Wno-unused-function", "-Wno-unused-variable", "-o", str(exe), str(c)], capture_output=True, text=True)
        if r.returncode:
            sys.exit("FAIL: the cut code does not compile:\n" + r.stderr[:3000])
        for title, mode, env, want, word in cases:
            r = subprocess.run([str(exe), title, str(mode)], capture_output=True, text=True, env=env)
            got, _, said = r.stdout.strip().partition("|")
            if r.returncode or got != want or word not in said:
                sys.exit("FAIL: title %s, affinity mode %d, %s: %s (%s), wanted %s" % (title, mode, env, got, said, want))
        on = {"RX_VK_ASYNC": "1"}
        for calls, env, want in [
            # the maker's CPUs, environment, the game thread's CPUs and the recorder's (0: not pinned)
            ("1fff", on, "ff 1300"), ("13ff", on, "ff 1300"), ("ff", on, "ff 1300"),
            ("1fff", {**on, "HOOKSHOT_PS5_GAME_CPUS": "0"}, "13ff 1300"),                                # wherever the render thread is not
            ("1fff", {**on, "HOOKSHOT_PS5_GAME_CPUS": "3ff"}, "3ff 1300"),
            ("1fff", {**on, "RX_VK_RECORDER_PIN": "0"}, "ff 0"), ("1fff", {**on, "RX_VK_RECORDER_PIN": "300"}, "ff 300"),
            ("1fff", {**on, "HOS_RESERVE_CORE_MASK": "1000"}, "fff 0"),                                  # all as before
            ("1fff", {}, "0 0"),                                                                         # no render thread: nothing is placed
        ]:
            r = subprocess.run([str(exe), "1fff", "0", calls], capture_output=True, text=True, env=env)
            if r.returncode or r.stdout.strip() != want + "|":
                sys.exit("FAIL: a thread made on %s, %s: %s, wanted %s" % (calls, env, r.stdout.strip(), want))
    if not re.search(r"HOS_RESERVE_CORE_MASK=1000: as before", text):
        sys.exit("FAIL: the way back is not said beside the code")
    print("test_ps5_own_core: ok")


main()
