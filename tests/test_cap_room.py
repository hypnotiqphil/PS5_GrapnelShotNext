"""Copies of a load's pages and the console's one memory (gpu/vk/cap_room.h), and the texture copies in blocks of their own.

On the way to Death Mountain (run of 27b4aad7 on the PS5, 26/12/2026) 796 MiB were free when the place began to load. The captures of
the pages the game wrote took 546 MiB in 1.2 s, and the next buffer, 128 MiB for a capture of that class, met the title's floor of
192 MiB, where the title ends itself. This runs the renderer's own cap_buf_size, cap_buf_get, cap_buf_retire and the retiring loop of
take_capture over a memory with those numbers: as it was (RX_VK_CAP_FREE_MB=0) the floor is met; with the rule a load's captures leave
the line free, the small ones are all made, and none goes before the chip is past its last use.

The texture shadow's 4 KB copies were lost to the host heap again when 4.1's code came in (eeab8114): the block store was defined and
not used. Checked here: vk_memory.cpp takes its copies from it, and the store keeps every page's bytes while blocks are emptied,
given back and packed.

python -I -B tests/test_cap_room.py [--cxx clang++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block

HEAD = r"""
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <unordered_map>
#include <vector>
#include "cap_room.h"
#include "shadow_store.h"
using namespace mkwvk;
using VkBuffer = unsigned;
using VmaAllocation = void*;
constexpr uint64_t MB = 1ull << 20;
static int64_t memory_free = 796 * (int64_t)MB, lowest = INT64_MAX;
static int64_t direct_free() { return memory_free; }
template <class... A> void logf(const char* f, A... a) { std::printf(f, a...), std::printf("\n"); }
struct { int capture_min_mb = 0; } settings_v;
static auto& settings_start() { return settings_v; }
static uint64_t cap_spare_max() { return 32 * MB; }   // (RX_VK_CAP_SPARE_MB=32, the console's)
static uint64_t linux_pressure_shortfall() { return 0; }
static bool env_on(const char*) { return false; }
static unsigned cap_usage() { return 1; }
static bool cap_ready_on() { return true; }
static void cap_pages_touch(const void*, uint64_t) {}
static void cap_note_made(bool, uint64_t, double) {}
static void cap_note_spare_taken() {}
static bool cap_arena_on() { return false; }
static void cap_arena_start() {}
static bool cap_arena_buffer(uint64_t, unsigned, VkBuffer&, VmaAllocation&, void**) { return false; }
static void cap_note_arena(bool) {}
static void cap_prewarm_class(uint64_t) {}
std::mutex cap_free_mu;
struct FreeBuf { VkBuffer buffer; VmaAllocation alloc; void* map; uint64_t size; };
std::vector<FreeBuf> cap_free;
uint64_t cap_free_bytes;
static unsigned made;
static bool create_buffer_cached(uint64_t size, unsigned, VkBuffer& b, VmaAllocation& a, void** m, bool) {
    memory_free -= (int64_t)size, lowest = std::min(lowest, memory_free);
    b = ++made, a = *m = &made;
    return true;
}
static void cap_buf_free(VkBuffer, VmaAllocation, void*, uint64_t size) { memory_free += (int64_t)size; }
struct CapBuf { uint64_t value; VkBuffer buffer; VmaAllocation alloc; uint64_t size; void* map; uint64_t last_use = 0; };
std::map<uint64_t, CapBuf> cap_bufs;
uint64_t cap_bytes = 0;
constexpr size_t kKeep = 24;
constexpr uint64_t kCapBytesMax = 768ull << 20;
"""

MAIN = r"""
/// The captures of a place's load: a frame's six, one of them of 60 to 120 MB in eight frames of ten, the chip two frames behind
struct Run { unsigned large = 0, large_made = 0, small_missing = 0, early_wrong = 0; };
static Run load() {
    Run r;
    std::mt19937 rng(26122026);
    std::deque<uint64_t> values;
    uint64_t gen = 0, value = 0;
    for (int frame = 0; frame < 25 * 3; frame++)
        for (int s = 0; s < 6; s++) {
            const bool load = s == 2 && frame % 10 < 8;
            const uint64_t need = load ? (60 + rng() % 60) * MB : 4096 * (1 + rng() % 1500);
            value++;
            const uint64_t completed = value > 12 ? value - 12 : 0;
            VkBuffer b = 0; VmaAllocation a = nullptr; void* m = nullptr; uint64_t size = 0;
            const bool got = cap_buf_get(need, b, a, m, size);
            assert(!got || size >= need);
            r.large += load, r.large_made += load && got, r.small_missing += !load && !got;
            std::map<uint64_t, CapBuf> before = cap_bufs;
            retire(completed);
            for (auto& [g, c] : before)
                if (!cap_bufs.count(g) && std::max(c.value, c.last_use) > completed) r.early_wrong++;
            if (!got) continue;
            CapBuf c{value, b, a, size, m};
            if (rng() % 4 == 0) c.last_use = value + 6;   // (read by the next frame too)
            cap_bufs.emplace(++gen, c), cap_bytes += size;
            uint64_t sum = 0;
            for (auto& [g, k] : cap_bufs) sum += k.size;
            assert(sum == cap_bytes);
        }
    return r;
}

static void copies() {
    size_t blocks = 0;
    ShadowSlabs s([](size_t n) { return std::malloc(n); }, [](void* p, size_t) { std::free(p); }, 200, 40);
    std::unordered_map<uint32_t, uint32_t> at;   // page -> slot
    std::mt19937 rng(7);
    auto word = [](uint32_t page) { return page * 2654435761u ^ 0x5bd1e995u; };
    auto put = [&](uint32_t page) {
        auto [it, fresh] = at.try_emplace(page, 0);
        if (fresh) it->second = s.take(page);
        assert(it->second != ShadowSlabs::kNone && s.owner(it->second) == page);
        uint32_t* w = (uint32_t*)s.at(it->second);
        for (int k = 0; k < 1024; k += 111) w[k] = word(page) + k;
    };
    auto check = [&] {
        for (auto& [page, slot] : at) {
            assert(s.owner(slot) == page);
            const uint32_t* w = (const uint32_t*)s.at(slot);
            for (int k = 0; k < 1024; k += 111) assert(w[k] == word(page) + k);
        }
    };
    for (int take = 0; take < 3000; take++) {
        const bool burst = take % 1000 == 100;   // (a load: 20,000 pages at once)
        for (int k = 0; k < (burst ? 20000 : 60); k++) put(burst ? 100000 + k : rng() % 600);
        if (take % 1000 == 160)
            for (auto it = at.begin(); it != at.end();) {
                if (it->first < 100000 || it->first % 997 == 0) { ++it; continue; }   // (a few of the load's stay)
                s.give(it->second), it = at.erase(it);
            }
        s.compact(128, [&](uint32_t page, uint32_t, uint32_t to) { at.at(page) = to; });
        if (burst || take % 250 == 0) check();
        blocks = std::max<size_t>(blocks, s.blocks());
    }
    check();
    std::printf("texture copies: %zu blocks at the most, %u at the end for %zu pages, %llu moved\n", blocks, s.blocks(), at.size(),
                (unsigned long long)s.moves());
    assert(blocks >= 20 && s.blocks() <= 4);
}

int main(int argc, char** argv) {
    if (argc > 1) return copies(), 0;
    const Run r = load();
    std::printf("free at the least %lld MiB; %u of %u large captures copied, %u small ones not, %u gone too soon; %u buffers\n",
                (long long)(lowest / (int64_t)MB), r.large_made, r.large, r.small_missing, r.early_wrong, made);
    assert(r.small_missing == 0 && r.early_wrong == 0);
    const char* e = getenv("RX_VK_CAP_FREE_MB");
    if (e && atoi(e) == 0) return lowest < 192 * (int64_t)MB ? 0 : 3;   // (as it was: the floor met)
    // (the line, and what a frame's small ones take under it: 24 of 8 MB at the most)
    assert(lowest >= (512 - 24 * 8) * (int64_t)MB && r.large_made > 0);
    // (with room there is no difference: every one is copied)
    memory_free = 4000 * (int64_t)MB, lowest = INT64_MAX, cap_bufs.clear(), cap_bytes = 0;
    const Run w = load();
    assert(w.large_made == w.large);
    return 0;
}
"""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    source = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    a = source.index("    // (captures past the last kKeep, or past the byte budget, retired")
    loops = source[a:source.index("    uint64_t g = 0;\n    cur_take_gen = 0;", a)]
    assert "goes_early" in loops
    notes = source[source.index("std::atomic<uint64_t> cap_no_room_n{0}"):source.index("void cap_buf_retire(")]
    program = (HEAD + block(source, "uint64_t cap_line(") + "\n" + notes + block(source, "void cap_buf_retire(") + "\n" +
               block(source, "uint64_t cap_buf_size(") + "\n" + block(source, "bool cap_buf_get(") +
               "\nstatic void retire(uint64_t completed) {\n" + loops + "}\n" + MAIN)
    # (the copies come from the store, and go back to it)
    assert "shadow_slabs().take(page)" in source and "shadow_page_make(slot, p)" in source and "shadow_compact();" in source
    assert "slot.b.reset(new uint8_t[4096])" not in source, "the texture copies are in the host heap again"
    with tempfile.TemporaryDirectory() as d:
        cpp, exe = Path(d) / "t.cpp", Path(d) / "t"
        cpp.write_text(program, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-g", "-Wno-format-security", "-I", str(ROOT / "gpu/vk"), str(cpp), "-o", str(exe), "-pthread"], check=True)
        env = {"HOOKSHOT_PS5_MEMORY_FLOOR_MB": "192", "PATH": "/usr/bin:/bin"}
        for name, more, arg in (("as it was", {"RX_VK_CAP_FREE_MB": "0"}, []), ("with the line", {}, []), ("the store", {}, ["copies"])):
            r = subprocess.run([str(exe), *arg], env={**env, **more}, capture_output=True, text=True)
            print(f"{name}: {r.stdout.strip()}{r.stderr[-400:]}")
            assert r.returncode == 0, (name, r.returncode)
    print("ok")


if __name__ == "__main__":
    main()
