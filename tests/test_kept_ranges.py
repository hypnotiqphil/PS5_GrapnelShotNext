"""Where the retired imports lie (gpu/vk/kept_ranges.h, vk_memory.cpp retired_kept) against a plain list of what was added.

With imports of 1 MB (the PS5 since 27/12/2026) over a thousand retired ones are kept, and every question whether the GPU may still reach a piece of the game's memory
walked them all. The list says "none near" at once; it may never say so of a range that a retired import touches, as the memory would then be given back under the GPU.
Then the source: retire_pool puts each import's range in, memory_guest_imported walks only where the list touches, and an import has no other way into retired_pools.

python -I -B tests/test_kept_ranges.py [--cxx clang++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
CODE = r"""
#include "gpu/vk/kept_ranges.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main() {
    std::mt19937_64 r(27);
    for (int round = 0; round < 400; round++) {
        kept_ranges::Kept k;
        std::vector<std::pair<uint64_t, uint64_t>> plain;
        const uint64_t space = 40 + r() % 4000, most = 1 + r() % 60;
        CHECK(!k.touches(0, ~0ull) && k.size() == 0);
        for (int i = 0; i < 120; i++) {
            const uint64_t lo = r() % space, hi = lo + r() % most;   // (some empty)
            k.add(lo, hi);
            if (hi > lo) plain.push_back({lo, hi});
            for (int q = 0; q < 40; q++) {
                const uint64_t a = r() % (space + most), b = a + r() % (q & 1 ? 3 : most);
                bool is = false;
                for (auto& p : plain) is |= p.first < b && a < p.second && a < b;
                CHECK(k.touches(a, b) == is);
            }
        }
        size_t parts = 0;   // (as few ranges as there are: what overlaps or meets is one)
        std::vector<char> in(space + most + 2);
        for (auto& p : plain) for (uint64_t x = p.first; x < p.second; x++) in[x] = 1;
        for (size_t x = 1; x < in.size(); x++) parts += in[x] && !in[x - 1];
        parts += in[0];
        CHECK(k.size() == parts);
    }
    // the PS5 after ten minutes: 1,600 retired imports of 1 to 60 MB in 8 GB, asked about a small texture's 4 KB
    kept_ranges::Kept k;
    for (int i = 0; i < 1600; i++) { const uint64_t lo = (0x1000000000ull >> 20) + r() % 8192; k.add(lo << 20, (lo + 1 + (r() % 40 ? r() % 6 : r() % 60)) << 20); }
    const auto t = std::chrono::steady_clock::now();
    uint64_t yes = 0;
    for (int i = 0; i < 2000000; i++) { const uint64_t a = 0x1000000000ull + (r() % (8ull << 30)); yes += k.touches(a, a + 4096); }
    std::printf("%zu ranges of 1600 imports; %.0f ns a question, %llu of 2000000 touch one\n", k.size(),
                std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t).count() / 2e6, (unsigned long long)yes);
    return 0;
}
"""


def body(text, marker):
    start = text.index(marker)
    end, depth = text.index("{", start) + 1, 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cxx", default="clang++")
    a = p.parse_args()
    memory = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    retire = body(memory, "void retire_pool(std::map<uint64_t, Pool>::iterator it) {")
    assert retire.index("retired_kept.add(") < retire.index("retired_pools.push_back("), "a retired import's range is in the list before the import is kept"
    assert len(re.findall(r"retired_pools\.(?:push|emplace|insert)\w*\(", memory)) == 1, "an import is retired in one place"
    asked = body(memory, "int memory_guest_imported(")
    assert "if (retired_kept.touches(" in asked and asked.index("retired_kept.touches(") < asked.index(": retired_pools"), "the walk is behind the list"
    with tempfile.TemporaryDirectory() as d:
        src, exe = Path(d) / "k.cpp", Path(d) / "k"
        src.write_text(CODE, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT), str(src), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(r.stdout.strip())
        assert r.returncode == 0, r.stdout + r.stderr
    print("ok")


if __name__ == "__main__":
    main()
