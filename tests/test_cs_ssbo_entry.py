"""A dispatch's storage buffers found by its program's table (gpu/vk/vk_draw.cpp cs_ssbo_entry) as its bank has them word by word (vk_bank.cpp; no game, no GPU).

The real functions, cut from the two files, over control sections and bindings made at random: at every offset the same three words, or the way of before; and the
layout asked for once while one program's dispatches follow each other."""
import argparse
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cxx", "{cxx}"]


def body(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


TEST = r"""
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
constexpr int kNvnStages = 8;
struct nvn_p_bind_buf { uint64_t addr, size; };
struct NvnState {
    struct { uint64_t serial; } prog;
    uint32_t grid[3];
    uint8_t cs_push[256]; uint32_t cs_push_n;
    nvn_p_bind_buf ubo[kNvnStages][16], ssbo[kNvnStages][16];
    uint64_t tex[kNvnStages][128], img[kNvnStages][32], samp[kNvnStages][128];
};
struct Stage { int nvn_stage; };
struct PointerEntry { uint64_t addr, size; };
constexpr uint32_t kPointerTable = 0x880, kPointerEntries = 3;
const PointerEntry* pointer_table(const NvnState&, int) { static const PointerEntry e[3] = {{0x1234500000ull, 64}, {0x1234600000ull, 128}, {}}; return e; }
@LAYOUT@
uint8_t control[8][0x60];   // (a program's control section, by its serial)
int asked = 0;
CsLayout cs_layout(const NvnState& s) { asked++; return cs_layout_of(control[s.prog.serial & 7]); }
uint32_t driver_bank_word(const NvnState& s, int bank, int stage, uint32_t offset);
@TABLE@
struct { struct { struct { uint64_t minUniformBufferOffsetAlignment = 256; } limits; } props; } dev;
@WORD@
struct DrawOwn { uint64_t cs_table_of = 0; uint32_t cs_table_at = 0, cs_table_n = 0; } own_now;
DrawOwn& draw_own() { return own_now; }
@ENTRY@
int main() {
    std::mt19937_64 r(28122026);
    long entries = 0, others = 0;
    for (int turn = 0; turn < 4000; turn++) {
        NvnState s{};
        s.prog.serial = 1 + r() % 7 + 8 * (r() % 1000);
        uint8_t* const c = control[s.prog.serial & 7];
        std::memset(c, 0, 0x60);
        c[0xb1 - 0x58] = (uint8_t)(r() % 17), c[0xb2 - 0x58] = (uint8_t)(r() % 20), c[0xb3 - 0x58] = (uint8_t)(r() % 33), c[0xb6 - 0x58] = (uint8_t)(r() % 9), c[0xa9 - 0x58] = (uint8_t)(r() % 30);
        for (auto* t : {s.ubo[5], s.ssbo[5]})
            for (int i = 0; i < 16; i++) t[i] = {r() >> 24, r() % 5 ? r() % 100000 : r()};
        for (int i = 0; i < 128; i++) s.tex[5][i] = r();
        s.cs_push_n = (uint32_t)(r() % 128) & ~3u;
        own_now = {};
        const Stage st{5};
        for (uint32_t off = 0; off < 0xA20; off += 4) {
            uint64_t addr = 0, size = 0;
            if (!cs_ssbo_entry(s, st, 0, off, addr, size)) { others++; continue; }
            entries++;
            const uint64_t want = driver_bank_word(s, 0, 5, off) | (uint64_t)driver_bank_word(s, 0, 5, off + 4) << 32, n = driver_bank_word(s, 0, 5, off + 8);
            if (addr != want || size != n || driver_bank_word(s, 0, 5, off + 12)) return std::printf("turn %d, +%#x: %#llx %#llx, word by word %#llx %#llx\n", turn, off, (unsigned long long)addr, (unsigned long long)size, (unsigned long long)want, (unsigned long long)n), 1;
        }
        uint64_t a, b;
        if (cs_ssbo_entry(s, st, 2, 0x110, a, b) || cs_ssbo_entry(s, Stage{1}, 0, 0x510, a, b)) return std::puts("another bank's or stage's word taken for one"), 1;
        asked = 0;
        for (int i = 0; i < 40; i++) cs_ssbo_entry(s, st, 0, 0x10, a, b);
        if (asked) return std::puts("the layout asked for again"), 1;
        s.prog.serial += 1;
        cs_ssbo_entry(s, st, 0, 0x10, a, b);
        if (asked != 1) return std::puts("another program's layout not asked for"), 1;
    }
    std::printf("%ld entries the same, %ld words the way of before\n", entries, others);
    return entries > 20000 ? 0 : 1;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    bank = (ROOT / "gpu/vk/vk_bank.cpp").read_text(encoding="utf-8")
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    code = re.sub(r"//[^\n]*", "", draw)
    assert len(re.findall(r"cs_ssbo_entry\(s, st, d\.cbuf_index, off, ", code)) == 2, "build_descriptors asks it at two places"
    src = TEST.replace("@LAYOUT@", body(bank, "struct CsLayout {") + ";\n" + body(bank, "CsLayout cs_layout_of("))
    src = src.replace("@TABLE@", body(bank, "uint32_t compute_ssbo_table(")).replace("@WORD@", body(bank, "uint32_t driver_bank_word(")).replace("@ENTRY@", body(draw, "bool cs_ssbo_entry("))
    with tempfile.TemporaryDirectory(prefix="cs-entry-") as tmp:
        c = Path(tmp) / "t.cpp"
        c.write_text(src, encoding="utf-8")
        exe = Path(tmp) / "t"
        subprocess.run([shutil.which(args.cxx) or args.cxx, "-std=c++20", "-O1", "-fsanitize=address,undefined", str(c), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(r.stdout.strip() or r.stderr.strip()[:2000])
        r.check_returncode()
    print("OK")


if __name__ == "__main__":
    main()
