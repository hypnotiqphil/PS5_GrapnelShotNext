"""New memory on the console reads zero from the first moment another thread can reach it, and keeps what that thread writes
(host/posix/ps5_window.c back_unit, ps5_dirty_part.h, ps5_zeroed.h; no game, no console): direct memory comes back with what it
held, so it is zeroed at an address of its own before it is mapped at its place. Zeroed after the map, a first touch by one thread
wiped what another had just written into the same 64 KiB: the game's start ended that way on 20/12 and 25/12/2026 (a list of names
the network library had just filled in read null). Over a model of the kernel, with the other thread's access placed right after
each map, and with eight threads into the same 1,500 new units; and HOOKSHOT_PS5_ZERO_ASIDE=0, the way before, must show the loss."""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# what the console's headers declare (PS5_PayloadSDK platform/include/ps5platform), for a PC without the kit
HEADERS = {
    "kernel.h": """#pragma once
#include <stddef.h>
#include <stdint.h>
#define PS5_KERNEL_PROT_CPU_READ 0x01
#define PS5_KERNEL_PROT_CPU_WRITE 0x02
#define PS5_KERNEL_PROT_GPU_READ 0x10
#define PS5_KERNEL_PROT_GPU_WRITE 0x20
#define PS5_KERNEL_MAP_FIXED 0x10
#define PS5_KERNEL_DIRECT_TYPE_CPU 12
#define PS5_KERNEL_PAGE_SIZE ((size_t)0x4000)
int32_t sceKernelAllocateDirectMemory(int64_t, int64_t, size_t, size_t, int, int64_t *);
int32_t sceKernelReleaseDirectMemory(int64_t, size_t);
int32_t sceKernelMapDirectMemory(void **, size_t, int, int, int64_t, size_t);
int64_t sceKernelGetDirectMemorySize(void);
int32_t sceKernelMprotect(const void *, size_t, int);
int32_t sceKernelReserveVirtualRange(void **, size_t, int, size_t);
int32_t sceKernelMunmap(void *, size_t);
int32_t sceKernelQueryMemoryProtection(void *, void **, void **, uint32_t *);
""",
    "klog.h": "#pragma once\nint sceKernelDebugOutText(int, const char *);\n",
    "shm.h": """#pragma once
#include <stddef.h>
#define PS5_SHM_NO_PLACE ((int)0x80ff0101)
#define PS5_SHM_BAD_REQUEST ((int)0x80ff0102)
int ps5_vrange_reserve(size_t, void *, size_t, void **);
int ps5_vrange_reserve_at(void *, size_t);
int ps5_vrange_release(void *, size_t);
""",
}


def test_ps5_first_touch():
    with tempfile.TemporaryDirectory(prefix="ps5-first-touch-") as tmp:
        (Path(tmp) / "ps5platform").mkdir()
        for name, text in HEADERS.items():
            (Path(tmp) / "ps5platform" / name).write_text(text, encoding="utf-8")
        exe = str(Path(tmp) / "first-touch")
        made = subprocess.run(["gcc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Wno-unused-function", "-I", tmp, "-I", str(ROOT / "host"),
                               str(ROOT / "tests/ps5_first_touch_test.c"), "-pthread", "-o", exe], capture_output=True, text=True)
        assert made.returncode == 0, made.stderr
        assert "error" not in made.stderr and "ps5_window.c" not in made.stderr, made.stderr
        for aside in ("1", "0"):
            for case in ("placed", "table", "many"):
                r = subprocess.run([exe, case], env={**os.environ, "HOOKSHOT_PS5_ZERO_ASIDE": aside}, capture_output=True, text=True, timeout=90)
                print(("zeroed aside, " if aside == "1" else "the way before, ") + r.stdout.strip())
                # (the way before has to lose: a test that sees nothing there would say nothing of the fix)
                assert r.returncode == (0 if aside == "1" else 1), f"{case} (HOOKSHOT_PS5_ZERO_ASIDE={aside}): {r.returncode} {r.stdout}{r.stderr}"


if __name__ == "__main__":
    argparse.ArgumentParser(description=__doc__).parse_args()
    test_ps5_first_touch()
    print("ok")
