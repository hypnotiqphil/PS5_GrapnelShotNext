"""A read by the game of what the GPU writes does not wait while the GPU has not come to that write yet (gpu/vk/read_before.h, RX_VK_READ_BEFORE).

Seen on the PS5 on 27/12/2026: with a frame recorded ahead of the game's signal all its marks are there at the signal, and in Gerudo Valley, the Haunted Wasteland and the Deku Tree one of the
game's reads stood still for the rest of the frame's GPU time, 8 ms, in every such frame: 48.0 fps for 56.2 before. The first part plays frames over the rule: a GPU that does eleven recordings a frame
one after the other, a write in one of them, reads at every moment. What must hold: a read that does not wait finds the frame before's result whole, and the game's answer to it is in memory before
the GPU's next write begins; a read early in the frame does not wait, one while the write is made or done waits as before. The second checks the source: every mark carries its recording's number, the
held ones that of the recording they were made in, writes too large for a mark are kept for the rule, and the read asks before it waits.

python -I -B tests/test_read_before.py [--cxx clang++]
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
CODE = r"""
#include "gpu/vk/read_before.h"
#include <cstdio>
using namespace mkwvk::read_before;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main() {
    {   // the marks alone
        Marks m(8);
        CHECK(m.first(0, 4096, 0) == 0 && !not_begun(m.first(0, 4096, 0), 0));           // nothing known: a read waits
        m.give(0x1000, 0x1040, 10, 0), m.give(0x1000, 0x1040, 10, 0), m.give(0x5000, 0x7001, 12, 0);
        CHECK(m.size() == 2);                                                            // the same again and again: once
        CHECK(m.first(0x1000, 0x1010, 9) == 10 && m.first(0x1f00, 0x1f10, 9) == 10);     // by the page, as the marks a read waits for
        CHECK(m.first(0x2000, 0x3000, 9) == 0 && m.first(0x7000, 0x8000, 9) == 12 && m.first(0x8000, 0x9000, 9) == 0 && m.first(0x4000, 0x5000, 9) == 0);
        CHECK(m.first(0x1000, 0x1010, 10) == 0);                                         // done
        m.give(0x1000, 0x1040, 14, 0);
        CHECK(m.first(0x1000, 0x1010, 9) == 10 && m.first(0x1000, 0x1010, 10) == 14);    // the first one still to come
        CHECK(m.first(0, 0x10000, 9) == 10 && m.first(0x1000, 0x1000, 9) == 0);
        CHECK(!not_begun(10, 9) && !not_begun(10, 8) && not_begun(10, 7));               // the next, and the one after it, may have begun
        for (uint64_t s = 15; s < 40; s++) m.give(s << 12, (s << 12) + 64, s, 0);        // more than it holds, none known to be done: the oldest go,
        CHECK(m.size() == 8 && m.first(0x1000, 0x1010, 9) == 0 && m.first(39 << 12, (39 << 12) + 1, 30) == 0);   // and until they are done nothing is known
        CHECK(m.first(39ull << 12, (39ull << 12) + 1, 31) == 39);
        m.give(0x1000, 0x1040, 41, 39);                                                  // what is done goes first
        CHECK(m.size() == 1 && m.first(0x1000, 0x1010, 39) == 41);
        m.give(0x1000, 0x1000, 42, 39), m.give(0x9000, 0x9001, 0, 39);
        CHECK(m.size() == 1);
    }
    // frames: 11 recordings each, one after the other, `len` us each; the write is in the wr-th, over the whole of it; the game reads at every moment of the frame, answers 3 us later
    int apart = 0, waited = 0;
    for (int wr = 0; wr < 11; wr++) {
        Marks m;
        const int len = 1200; int64_t start = 0; uint64_t seq = 0;
        for (int frame = 0; frame < 6; frame++, start += 11 * len, seq += 11) {
            for (int r = 0; r < 11; r++) if (r == wr || r % 3 == 0) m.give(r == wr ? 0x8000 : 0x20000 + 0x1000 * r, r == wr ? 0x9040 : 0x20040 + 0x1000 * r, seq + r + 1, seq);
            for (int64_t t = start; t < start + 11 * len; t += 37) {
                const uint64_t done = (uint64_t)(t / len), first = m.first(0x8000, 0x9040, done);
                const int64_t begins = start + wr * len, ends = begins + len;            // of this frame's write
                CHECK(first == (t < ends ? seq + wr + 1 : 0));
                const bool now = not_begun(first, done);
                CHECK(!now || (t + 3 < begins && begins - t > len));                     // whole, and the answer is there first
                CHECK(now || t >= begins || begins - t <= 3 * len);                      // a read a little before it waits as before
                apart += now, waited += !now && t < begins;
            }
        }
    }
    CHECK(apart > 3 * waited / 2 && waited);
    puts("ok");
    return 0;
}
"""


def main():
    ap = argparse.ArgumentParser(); ap.add_argument("--cxx", default="clang++"); a = ap.parse_args()
    with tempfile.TemporaryDirectory() as t:
        c, exe = Path(t) / "t.cpp", Path(t) / "t.exe"
        c.write_text(CODE, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT), "-o", str(exe), str(c)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        assert r.returncode == 0, r.stdout + r.stderr
    memory = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    def body(text, head):
        at = text.index(head); return text[at:text.index("\n}\n", at)]
    note = body(memory, "void wb_pages_note(")
    order = ["if (!value && !given) return;", "seq = vk_recording_next();", "return held_mark({guest_lo, guest_hi, value, part, seq});", "before_marks.give(guest_lo, guest_hi, seq, before_done);", "if (!value) return;", "wb_pages.set("]
    assert [note.index(x) for x in order] == sorted(note.index(x) for x in order)
    assert "wb_pages_note(m.lo, m.hi, m.value, m.part, m.seq);" in body(memory, "void memory_ahead_marks()")
    assert "size <= (1u << 20) ? mem_rec_value : 0, 0);" in body(memory, "void note_direct_write(")
    assert "uint64_t vk_recording_next() { return rec_seq + 1; }" in replay and "seq = ++rec_seq;" in replay
    read = body(replay, "void invalidate(uint64_t gpu, uint64_t size) {")
    asks = read.index("comes_before_write(host->gpu_guest(gpu), size)) late = true")
    assert read.index("bool late = pending && !reads_wait") < asks < read.index("} else if (pending && !late) {")
    assert "if (pending && !late && !reads_wait && !exact && comes_before_write(" in read   # (the switches that make every read wait keep doing so)
    rule = body(replay, "bool comes_before_write(uint64_t guest, uint64_t size) {")
    assert "ra_wanted()" in rule and "(!batch_on() || settings_start().batch_max == 1)" in rule   # (several recordings in one submit say nothing before the last)
    print("ok")


if __name__ == "__main__":
    main()
