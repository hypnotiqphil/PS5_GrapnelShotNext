"""The look at what was read ahead of the game's signal takes pools_mu once (no game).

RX_VK_RECORD_AHEAD: at the signal every early read is compared with the signal's own capture (vk_memory.cpp memory_ahead_look), with
pools_mu held. Where the bytes of a small buffer differ, only another pool behind a pointer in it counts, so the look asks which pool
a pointer lies in. gpu_pool_start answers that from the pool the thread found last, without the lock, nearly always; for a pointer
into another pool it took pools_mu again. On the PS5 std::mutex::lock throws then: the title ended after ten minutes of play
(27/12/2026).

The fixture is that look, the lookups and record_ahead.h as they are, with a lock that answers as the console's does, a capture made
by hand and three pools: a pointer that went on in its pool, one that changed to another pool, a word that is no pointer and a page
that no capture has, each after a lookup in every pool and after a new pool table.
python -I -B tests/test_ahead_pool_lock.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
FIXTURE = r"""
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>
#include "gpu/vk/record_ahead.h"

namespace mkwvk {
/// As the console's std::mutex: a holder that takes it again does not wait, it ends
struct ConsoleLock {
    int held = 0, locks = 0;
    void lock() {
        if (held++) std::printf("FAIL: the lock is taken again by its holder: on the PS5 the title ends here\n"), std::exit(1);
        locks++;
    }
    void unlock() { held--; }
};
struct Pool { uint64_t lo = 0, hi = 0; };
static const Pool* pool_of(uint64_t, uint64_t) { return nullptr; }
/* TYPES */
static std::vector<GuestPool> guest_pools;
static std::atomic<uint64_t> guest_pools_gen{1};
static ConsoleLock pools_mu;
static constexpr int kPageShift = 12;
static std::vector<uint8_t> memory(16 * 4096);   // (the guest's, from 0 on)
struct FakeHost {
    const uint8_t* guest_base() { return memory.data(); }
    uint64_t gpu_guest(uint64_t v) { return v; }
};
static FakeHost fake_host;
static FakeHost* host = &fake_host;
struct CapEntry { uint32_t gen, slot; };
struct CapBuf { void* map; };
static std::map<uint32_t, CapBuf> cap_bufs;
static uint32_t cur_cap_gen = 0, cur_take_gen = 0;
static std::map<uint64_t, CapEntry> cap_entries;
static std::map<uint64_t, uint32_t> page_gens;
static CapEntry cap_entry(uint64_t page) { return cap_entries.count(page) ? cap_entries[page] : CapEntry{0, 0}; }
static uint32_t page_gen(uint64_t page) { return page_gens.count(page) ? page_gens[page] : 0; }
static bool guarded_copy(void* dst, const void* src, size_t n) { return std::memcpy(dst, src, n), true; }
static struct { record_ahead::Reads reads; } held_mem;
/* LOOKUPS */
/* POINTER */
/* LOOK */
} // namespace mkwvk
using namespace mkwvk;
#define CHECK(x) ((x) ? (void)0 : (std::printf("FAIL line %d: %s\n", __LINE__, #x), std::exit(1)))

static constexpr uint64_t A = 0x1000000000ull, B = 0x1100000000ull, C = 0x1200000000ull, SIZE = 1 << 20;
static uint8_t capture[4096 * 4];
/// Two words read early at guest page 3, and as they are at the signal: what the look finds, after a lookup at `before` (0: with nothing remembered)
static record_ahead::Reads::Found look(uint64_t w0, uint64_t w1, uint64_t n0, uint64_t n1, uint64_t before, bool in_capture) {
    const uint64_t was[2] = {w0, w1}, now[2] = {n0, n1}, page = 3, at = page * 4096 + 64;
    held_mem.reads.clear();
    held_mem.reads.keep(at, was, sizeof was, record_ahead::Search, false, false);
    cap_bufs.clear(), cap_entries.clear(), page_gens.clear();
    cur_cap_gen = 7, cur_take_gen = 8;
    cap_bufs[7] = {capture};
    if (in_capture) cap_entries[page] = {7, 2}, std::memcpy(capture + 2 * 4096 + 64, now, sizeof now);
    else page_gens[page] = 8;   // (written since, not in the capture: guest memory is asked)
    std::memcpy(memory.data() + at, now, sizeof now);
    guest_pools_gen++;
    if (before) (void)gpu_pool_start(before);
    record_ahead::Reads::Found f;
    memory_ahead_look(f);
    CHECK(!pools_mu.held);
    return f;
}

int main() {
    for (const uint64_t lo : {A, B, C}) {
        GuestPool p{};
        p.lo = lo, p.hi = lo + SIZE;
        guest_pools.push_back(p);
    }
    GuestPool::link(guest_pools);
    int looks = 0;
    for (const bool in_capture : {true, false})
        for (const uint64_t before : {uint64_t(0), A, B, C}) {
            auto f = look(A + 16, 5, A + 4096, 5, before, in_capture);   // (on in its pool)
            CHECK(f.pools == 0 && f.exact == 0 && f.searches == 1 && f.diffs.empty());
            f = look(A + 16, B + 16, A + 16, C + 16, before, in_capture);   // (the second one's pool is another)
            CHECK(f.pools == 1 && f.exact == 0 && f.diffs.size() == 1 && f.diffs[0].guest == 3 * 4096 + 64);
            f = look(B + 16, 1, 0, 1, before, in_capture);   // (no pointer any more)
            CHECK(f.pools == 1);
            f = look(6, 1, 10, 1, before, in_capture);   // (none before, none now)
            CHECK(f.pools == 0 && f.searches == 1);
            looks += 4;
        }
    // (the same answers with the lock held and without)
    for (const uint64_t a : {A, A + SIZE - 4, B, B + SIZE, C + 8, C + SIZE + 64, A - 4}) {
        guest_pools_gen++;
        const uint64_t want = gpu_pool_start(a);
        guest_pools_gen++;
        std::lock_guard lk(pools_mu);
        CHECK(pool_start_held(a) == want);
    }
    std::printf("PASS: %d looks with the lock taken once each\n", looks);
    return 0;
}
"""


def fixture(source):
    code = FIXTURE.replace("/* TYPES */", block(source, "struct GuestPool {") + ";")
    code = code.replace("/* LOOKUPS */", between(source, "static bool game_pool_of(", "/// (longshot) How much of [gpu, gpu + n) from gpu on one import can hold"))
    code = code.replace("/* POINTER */", between(source, "/// (vk_bank.cpp pointer_table's idea of a pointer)", "} // namespace"))
    code = code.replace("/* LOOK */", block(source, "void memory_ahead_look("))
    if "pool_start_held(uint64_t" not in code:   # (before the fix: only the look itself can be tried)
        code = code.replace("CHECK(pool_start_held(a) == want);", "(void)want;")
    return code


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--source", default=str(ROOT / "gpu" / "vk" / "vk_memory.cpp"), help="another vk_memory.cpp to try")
    a = p.parse_args()
    source = Path(a.source).read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="ahead-pool-lock-") as tmp:
        cpp, exe = Path(tmp) / "fixture.cpp", Path(tmp) / "fixture"
        cpp.write_text(fixture(source), encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-I" + str(ROOT),
                        str(cpp), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], timeout=60, capture_output=True, text=True)
        print(r.stdout.strip())
        if r.returncode:
            raise SystemExit("memory_ahead_look does not get by with the lock it holds")


if __name__ == "__main__":
    main()
