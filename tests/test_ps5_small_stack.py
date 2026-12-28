"""A thread asked for with a small stack starts on the PS5 (host/posix/win32_posix.c CreateThread, host/posix/ps5_platform.c hos_ps5_stack).

Seen there on 27/12/2026: "quit: no thread for the last way out". That thread, the one that ends the title when the shell does not, was asked for with 64 KiB. A stack there is reserved in units of 64 KiB
and its lowest unit is the guard, so nothing was left to back, the console refuses to back nothing, and CreateThread had no stack to give. Here both pieces are cut from the sources and every size asked
for gets a guard and a stack behind it.

python -I -B tests/test_ps5_small_stack.py [--cc clang]
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]
CODE = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef size_t SIZE_T;
#define UNIT ((uint64_t)1 << 16)
#define PS5_SHM_READ 1
#define PS5_SHM_WRITE 2
static size_t acct_stacks, acct_stack_n, reserved, backed;
static char room[1];
static void *hos_ps5_reserve(size_t size, int whole) { (void)whole; reserved = size; return room; }
static int ps5_vrange_commit(void *p, size_t size, int prot) { (void)p, (void)prot; backed = size; return size ? 0 : 22; }   /* (the console's: nothing to back is an error) */
static int ps5_vrange_release(void *p, size_t size) { (void)p, (void)size; return 0; }
STACK
static SIZE_T wanted(SIZE_T stack) {
WANT
    return want;
}
int main(void) {
    const SIZE_T asked[] = {0, 1, 4096, 16384, 65535, 65536, 65537, 131072, 1u << 18, 1u << 20, 8u << 20, 64u << 20};
    int bad = 0;
    for (size_t i = 0; i < sizeof asked / sizeof *asked; i++) {
        const SIZE_T want = wanted(asked[i]);
        backed = 0;
        const int there = hos_ps5_stack(want) != NULL;
        if (!there || want < asked[i] || reserved != want || backed < UNIT || reserved - backed < UNIT) bad = 1, printf("%zu asked: %zu reserved, %zu backed%s\n", asked[i], reserved, backed, there ? "" : ", refused");
    }
    return bad;
}
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", default="clang")
    o = ap.parse_args()
    platform = (ROOT / "host/posix/ps5_platform.c").read_text(encoding="utf-8")
    stack = re.search(r"^void \*hos_ps5_stack\(size_t size\) \{.*?^\}\n", platform, re.S | re.M).group(0)
    create = (ROOT / "host/posix/win32_posix.c").read_text(encoding="utf-8")
    want = re.search(r"^    SIZE_T want = stack \? \(stack \+ 0xFFFF\).*?\n(?=    \{)", create, re.S | re.M).group(0)
    old = re.sub(r"\n    if \(want < .*", "\n", want)
    assert old != want, "the least size is gone from CreateThread"
    with tempfile.TemporaryDirectory() as d:
        def run(lines):
            c, exe = Path(d) / "t.c", Path(d) / "t"
            c.write_text(CODE.replace("STACK", stack).replace("WANT", lines), encoding="utf-8")
            subprocess.run([o.cc, "-std=c11", "-Wall", "-O1", str(c), "-o", str(exe)], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            return r.returncode, r.stdout
        rc, out = run(want)
        assert rc == 0, out
        rc, out = run(old)
        assert rc == 1 and "65536 asked: 65536 reserved, 0 backed, refused" in out, "the old size should have been refused: " + out
    last = (ROOT / "host/posix/ps5_relaunch.c").read_text(encoding="utf-8")
    assert re.search(r"CreateThread\(NULL, 1u << 18, end_main,", last), "the last way out has room to say what it does"
    print("PASS: every stack asked for has a guard and a stack behind it, and 64 KiB alone had none")


if __name__ == "__main__":
    main()
