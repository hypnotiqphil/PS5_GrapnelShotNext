"""gpu/vk/copy_small.h: a short copy without the library's memcpy (no game, no GPU). Every length up to 200 at every offset of both sides: the bytes copied, and not one beside them."""
import argparse
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cxx", "{cxx}"]
TEST = r"""
#include <cstdio>
#include <vector>
#include "copy_small.h"
int main() {
    for (size_t n = 0; n <= 200; n++)
        for (size_t a = 0; a < 9; a++)
            for (size_t b = 0; b < 9; b++) {
                std::vector<unsigned char> from(a + n), to(b + n + 1, 0xEE);   // (exactly as long: the sanitizer sees a byte read past it)
                for (size_t i = 0; i < from.size(); i++) from[i] = (unsigned char)(i * 7 + n);
                copy_small(to.data() + b, from.data() + a, n);
                for (size_t i = 0; i < to.size(); i++)
                    if (to[i] != (i >= b && i < b + n ? from[a + i - b] : 0xEE)) return std::printf("%zu bytes from +%zu to +%zu: byte %zu\n", n, a, b, i), 1;
            }
    std::puts("OK");
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="copy-small-") as tmp:
        c = Path(tmp) / "t.cpp"
        c.write_text(TEST, encoding="utf-8")
        for flags in (["-O2"], ["-O1", "-fsanitize=address,undefined"]):
            exe = Path(tmp) / "t"
            subprocess.run([shutil.which(args.cxx) or args.cxx, "-std=c++20", "-Wall", "-Wextra", *flags, "-I" + str(ROOT / "gpu/vk"), str(c), "-o", str(exe)], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            print(r.stdout.strip() or r.stderr[:1500])
            r.check_returncode()


if __name__ == "__main__":
    main()
