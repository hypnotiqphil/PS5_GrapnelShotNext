"""The slices of the mesh fallback's batches with the game's indirect draws in them (gpu/vk/fallback_pack.h, RX_VK_FB_PACK; no game, no GPU), and the
pieces of the renderer and of shaders/meshfb_head.comp that must agree with them.

The rules are compiled as they are and fed frames like the game's: runs of indirect draws whose programs want more or less from frame to frame, with
jumps as a camera cut makes them, between direct ones; what the GPU counted is told three frames later, as on the console. A model of the mesh stage's
allocator takes a slice's records and lays their lines out (emit_spirv_mesh.cpp). It checks that:
- no two slices of a batch meet, none reaches past the area's end and its spare bytes, each begins on 16 bytes, and no line of a record leaves its slice;
- a direct draw's records always fit; an indirect draw has an eighth of the area at the least, half as much again as its program's most of late, and
  what a batch leaves of the area is given away as far as it goes;
- no draw of the sizes the PS5 told of (up to 100,000 records; 140,000 here) loses a record, whatever it jumps from;
- the most a program wanted is kept for kSpan draws and forgotten after twice as many.
Then broken copies of the rules must fail.

python -I -B tests/test_fallback_pack.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

FIXTURE = r'''
#include "fallback_pack.h"
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <vector>
namespace fp = mkwvk::fallback_pack;
#define CHECK(c, ...) do { if (!(c)) { std::printf("line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); std::exit(1); } } while (0)
constexpr uint32_t kArea = 32u << 20, kSpare = 4096 / 4;   // (emit_spirv.h MESH_FALLBACK_RECORD_WORDS, and fallback_buffers_of's records_alloc)
struct Program { uint64_t key; uint32_t words, per; double wants; };
struct Draw { const Program* p; bool indirect; uint32_t records; fp::Slice s; };
struct Told { int frame; uint64_t program; uint32_t records; };
int64_t batches, drawn, indirects, together;

void check_batch(std::vector<Draw>& b, const fp::Learned& heard) {
    if (b.empty()) return;
    const uint32_t n = (uint32_t)b.size();
    CHECK(n <= fp::kMost, "%u draws in a batch", n);
    std::vector<fp::Slice> s;
    for (Draw& d : b) s.push_back(d.s);
    fp::place(s.data(), n, kArea);
    uint32_t used = 0;
    for (uint32_t i = 0; i < n; i++) used += fp::units(s[i].shift);
    CHECK(used <= fp::kUnits, "%u of %u units in use", used, fp::kUnits);
    for (uint32_t i = 0; i < n; i++) {
        const Draw& d = b[i];
        const uint32_t room = s[i].fit >> s[i].shift, begin = s[i].offset, end = begin + fp::kHeader + (kArea >> s[i].shift);
        CHECK(begin % 4 == 0, "slice %u begins at word %u", i, begin);
        CHECK(end <= kArea + kSpare, "slice %u ends at word %u", i, end);
        CHECK(s[i].shift <= d.s.shift, "slice %u was made smaller", i);
        for (uint32_t j = 0; j < i; j++) {
            const uint32_t b2 = s[j].offset, e2 = b2 + fp::kHeader + (kArea >> s[j].shift);
            CHECK(end <= b2 || e2 <= begin, "slices %u and %u meet: %u to %u, %u to %u", i, j, begin, end, b2, e2);
        }
        // (the mesh stage: a triangle's corners at a time, stored where they fit; line l of record r at header + l * room + r)
        const uint32_t stored = std::min(d.records, room / 3 * 3);
        if (stored) CHECK(begin + fp::kHeader + (d.p->words - 1) * room + stored - 1 < end, "slice %u: a line past its end", i);
        CHECK(stored == d.records, "%s draw of %u records (%u words) lost %u of them: room for %u", d.indirect ? "an indirect" : "a direct", d.records,
              d.p->words, d.records - stored, room);
        uint32_t most = 0;
        if (d.indirect) {
            CHECK(s[i].shift <= fp::kLeastShift, "an indirect draw with a slice of a %uth", 1u << s[i].shift);
            const bool know = heard.most(d.p->key, &most);
            CHECK(know || s[i].shift <= fp::kUnseenShift, "a program not heard of with a slice of a %uth", 1u << s[i].shift);
            CHECK((uint64_t)room * 2 >= std::min<uint64_t>(3ull * most, 2ull * s[i].fit), "room for %u where %u were wanted of late", room, most);
            CHECK(!s[i].shift || used + fp::units(s[i].shift) > fp::kUnits, "a slice of a %uth that could be twice as large: %u units in use", 1u << s[i].shift, used);
        } else CHECK(s[i].shift == d.s.shift, "a direct draw's slice grew");
    }
    batches++, drawn += n;
    for (const Draw& d : b) indirects += d.indirect, together += d.indirect && n > 1;
    b.clear();
}

int main(int argc, char** argv) {
    const int seeds = argc > 1 ? atoi(argv[1]) : 200;
    for (int seed = 0; seed < seeds; seed++) {
        std::mt19937 rng((unsigned)seed);
        const auto pick = [&](uint32_t lo, uint32_t hi) { return std::uniform_int_distribution<uint32_t>(lo, hi)(rng); };
        const uint32_t per[] = {32, 126, 288, 378, 384, 480};
        std::vector<Program> ind, dir;
        for (uint64_t i = 0; i < 14; i++) ind.push_back({i + 1, pick(5, 29), per[pick(0, 5)], (double)pick(0, 60000)});
        for (uint64_t i = 0; i < 4; i++) dir.push_back({i + 100, pick(5, 29), per[pick(0, 5)], 0});
        fp::Learned heard;
        std::deque<Told> told;
        std::vector<Draw> b;
        for (int frame = 0; frame < 120; frame++) {
            while (!told.empty() && told.front().frame <= frame) heard.told(told.front().program, told.front().records), told.pop_front();
            for (Program& p : ind) {
                p.wants = std::clamp(p.wants * (0.9 + 0.2 * pick(0, 100) / 100.0) + pick(0, 40), 0.0, 100000.0);
                if (pick(0, 60) == 0) p.wants = pick(0, 1) ? 0 : pick(0, 140000);   // (a cut)
            }
            for (int pass = 0; pass < 5; pass++) {
                uint32_t used = 0;
                const uint32_t draws = pick(1, 18);
                for (uint32_t i = 0; i < draws; i++) {
                    Draw d{};
                    d.indirect = pick(0, 9) < 7;
                    d.p = d.indirect ? &ind[pick(0, (uint32_t)ind.size() - 1)] : &dir[pick(0, (uint32_t)dir.size() - 1)];
                    const uint32_t fit = kArea / d.p->words;
                    if (d.indirect) {
                        uint32_t most = 0;
                        const bool know = heard.most(d.p->key, &most);
                        fp::indirect(d.s, fit, d.p->per, know, most);
                        d.records = (uint32_t)d.p->wants / 3 * 3;
                    } else {
                        const uint32_t groups = pick(0, 40);
                        d.records = pick(0, groups) * d.p->per;   // (what it writes: its bound at the most)
                        if (!fp::direct(d.s, fit, (uint64_t)groups * d.p->per)) continue;
                    }
                    if (!fp::room((uint32_t)b.size(), used, d.s)) {
                        CHECK(!b.empty(), "an empty batch has no room");
                        check_batch(b, heard), used = 0;
                    }
                    used += fp::units(d.s.shift);
                    b.push_back(d);
                    if (d.indirect) told.push_back({frame + 3, d.p->key, d.records});
                }
                check_batch(b, heard);
            }
        }
    }
    // (nothing wanted, everything wanted, and more than there is)
    for (uint32_t words = 1; words <= 64; words++) {
        const uint32_t fit = kArea / words;
        fp::Slice s;
        CHECK(fp::direct(s, fit, fit) && s.shift == 0 && !fp::direct(s, fit, (uint64_t)fit + 1), "the whole area and one more, %u words", words);
        for (uint32_t shift = 0; shift <= fp::kMaxShift; shift++) {
            CHECK(fp::direct(s, fit, fit >> shift) && s.shift == shift, "%u words, a %uth: shift %u", words, 1u << shift, s.shift);
            if (shift) CHECK(fp::direct(s, fit, (uint64_t)(fit >> shift) + 1) && s.shift == shift - 1, "%u words, a %uth and one: shift %u", words, 1u << shift, s.shift);
        }
        fp::indirect(s, fit, 288, true, 0xffffffffu);
        CHECK(s.shift == 0, "more than there is: shift %u", s.shift);
    }
    fp::Learned l;
    uint32_t most = 0;
    CHECK(!l.most(7, &most), "heard of a program nobody told of");
    for (uint32_t i = 0; i < fp::Learned::kSpan / 2; i++) l.told(7, 5);
    l.told(7, 1000);
    for (uint32_t i = 1; i <= 2 * fp::Learned::kSpan; i++) {
        CHECK(l.most(7, &most), "forgot a program");
        if (i <= fp::Learned::kSpan) CHECK(most == 1000, "forgot 1000 after %u draws: %u", i, most);
        l.told(7, 5);
    }
    CHECK(l.most(7, &most) && most == 5, "still %u after %u draws of 5", most, 2 * fp::Learned::kSpan);
    std::printf("%lld draws in %lld batches, %lld of %lld indirect ones with others\n", (long long)drawn, (long long)batches, (long long)together, (long long)indirects);
}
'''

BROKEN = [   # (what, the text, what it becomes)
    ("a slice too small for its records", "while (shift && (fit >> shift) < records) shift--;", "while (shift && (fit >> shift) * 2 < records) shift--;"),
    ("no eighth at the least", "s.shift = std::min(shift_for(fit, s.records), kLeastShift);", "s.shift = shift_for(fit, s.records);"),
    ("a batch fuller than the area", "return n < kMost && used + units(s.shift) <= kUnits;", "return n < kMost && used < kUnits;"),
    ("a slice grown past the area's end", "used + units(s[i].shift) > kUnits) continue;", "used >= kUnits) continue;"),
    ("the slices' headers forgotten", "at += kHeader + (area >> shift);", "at += area >> shift;"),
    ("a direct draw past its slice's share", "if (!s[i].grows || !s[i].shift ||", "if (!s[i].shift ||"),
    ("what is left not given away", "if (!tight) break;", "break;"),
    ("the most of late forgotten at once", "o.before = o.now, o.now = 0, o.n = 0;", "o.before = 0, o.now = 0, o.n = 0;"),
]


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit("FAIL: %s no longer has: %s" % (where, needle))


def order(where, text, *needles):
    at = 0
    for needle in needles:
        found = text.find(needle, at)
        if found < 0:
            raise SystemExit("FAIL: %s: %r is not there, or not after what must come before it" % (where, needle))
        at = found + len(needle)


def body(src, signature):
    at = src.index(signature)
    return src[at:src.index("\n}\n", at)]


def check_source():
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    comp = (VK / "shaders" / "meshfb_head.comp").read_text(encoding="utf-8")
    spirv = (VK / "eden/shader_recompiler/backend/spirv/emit_spirv.h").read_text(encoding="utf-8")
    code = re.sub(r"//[^\n]*", "", comp)
    # (the shader reads the rows and the push constants the renderer writes, and its words are the translator's)
    need("shaders/meshfb_head.comp", re.sub(r"\s+", " ", code), ["struct Row { uvec2 head; uvec2 args; };", "Table table; uvec2 told; uint count; uint step; } pc;"])
    need("vk_draw.cpp", draw, ["struct PackRow {\n    uint64_t head = 0, args = 0;\n};", "struct { uint64_t rows, told; uint32_t count, step; } push{"])
    width = int(re.search(r"local_size_x = (\d+)", code)[1])
    if width < int(re.search(r"constexpr uint32_t kMost = (\d+);", (VK / "fallback_pack.h").read_text(encoding="utf-8"))[1]):
        raise SystemExit("FAIL: a batch has more draws than shaders/meshfb_head.comp has invocations")
    need("emit_spirv.h", spirv, ["MESH_FALLBACK_DRAW_WORD = 0;", "MESH_FALLBACK_ALLOC_WORD = 4;", "MESH_FALLBACK_DISPATCH_WORD = 5;", "MESH_FALLBACK_HEADER_WORDS = 8;",
                                 "MESH_FALLBACK_RECORD_WORDS = 32u << 20;"])
    if re.search(r"MESH_FALLBACK_CAPACITY = (\w+);", spirv)[1].rstrip("u") not in ("65535", "0xFFFF") or "kCapacity = 65535u;" not in code:
        raise SystemExit("FAIL: the most workgroups a dispatch takes differ between emit_spirv.h and shaders/meshfb_head.comp")
    # (a batch: the draws before it done, the headers made, the stages, then the draws' arguments and the telling, which waits for the mesh stages)
    order("fallback_batch_flush", body(draw, "void fallback_batch_flush(VkCommandBuffer cmd) {"), "full_barrier(cmd);", "fallback_pack_heads(cmd, run, comps)",
          "full_barrier(cmd);", "stage(comps[i], false);", "full_barrier(cmd);", "stage(comps[i], true);", "full_barrier(cmd);", "fallback_pack_shader(cmd, tells,",
          "descriptors_disturbed();", "draw(cmd, e.s, e.d);")
    # (a draw alone converts its own arguments, which draw() left to it; one with a count buffer goes in no batch)
    need("fallback_record", body(draw, "bool fallback_record(VkCommandBuffer cmd, Program& p, const DrawArgs& d) {"),
         ["if (fallback_pack_on && d.indirect) mesh_indirect_convert(cmd, d);"])
    need("vk_draw.cpp", draw, ["    if (fallback_pack_on && d.mesh && d.indirect) {"])
    need("fallback_pack_slice", body(draw, "bool fallback_pack_slice(const FallbackPack& k, const Program& p, const DrawArgs& d, fallback_pack::Slice& o, uint64_t& args) {"),
         ["if (d.count_addr || !fallback_compute_batchable(p) || (d.indirect && p.fallback_task)) return false;"])
    need("fallback_batch_goes_on", body(replay, "bool fallback_batch_goes_on(uint32_t op, const uint8_t* a, uint32_t avail) {"),
         ["return !d.count_addr && fallback_batch_room(d.indirect);"])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--seeds", default="200")
    a = p.parse_args()
    check_source()
    rules = (VK / "fallback_pack.h").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="fallback-pack-") as tmp:
        def build(name, header, *more):
            folder = Path(tmp) / name
            folder.mkdir()
            (folder / "fallback_pack.h").write_text(header, encoding="utf-8")
            (folder / "test.cpp").write_text(FIXTURE, encoding="utf-8")
            r = subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers", *more, "-I" + str(folder),
                                str(folder / "test.cpp"), "-o", str(folder / "test")], capture_output=True, text=True, timeout=150)
            if r.returncode:
                raise SystemExit("FAIL: %s did not build\n%s" % (name, r.stderr[-4000:]))
            return folder / "test"

        def run(exe, seeds):
            return subprocess.run([str(exe), seeds], capture_output=True, text=True, timeout=150)

        for what, old, _ in BROKEN:
            if rules.count(old) != 1:
                raise SystemExit("FAIL: broken copy %r: its text is there %d times" % (what, rules.count(old)))
        with ThreadPoolExecutor(4) as pool:
            now = pool.submit(build, "current", rules, "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined")
            broken = [pool.submit(build, "broken%d" % i, rules.replace(old, new), "-Wno-unused") for i, (_, old, new) in enumerate(BROKEN)]
            r = run(now.result(), a.seeds)
            print((r.stdout or r.stderr[-1500:]).strip())
            if r.returncode:
                raise SystemExit("FAIL: the rules as they are")
            for (what, _, _), r in zip(BROKEN, pool.map(lambda b: run(b.result(), a.seeds), broken)):
                if r.returncode == 0:
                    raise SystemExit("FAIL: broken copy %r passed" % what)
    print("PASS: every slice in its place, no record lost, %d broken copies caught" % len(BROKEN))


if __name__ == "__main__":
    main()
