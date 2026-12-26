"""(ps5, Grapnel Shot Next) RX_VK_RECORD_AHEAD, gpu/vk/record_ahead.h: a frame's work recorded before the game's signal for it. The rules one by one, then a model
of the game, the GPU's write-backs and the replay over some thousand made-up frames: whatever the recording read early is what it would have read at the signal,
or the look at the signal says so, and it says nothing else.

python -I -B tests/test_record_ahead.py [--cxx g++]"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
SOURCE = r'''
#include "record_ahead.h"
#include <array>
#include <cstdio>
#include <map>
#include <random>
#include <string>
using namespace mkwvk::record_ahead;
int fails;
#define CHECK(c) do { if (!(c) && fails++ < 20) std::printf("FAIL %d: %s\n", __LINE__, #c); } while (0)
using Page = std::vector<uint8_t>;

void rules() {
    {   // the writes: in order, laid over what is read, only where they are
        Writes w;
        uint8_t b[16];
        std::memset(b, 7, sizeof b);
        w.over(kPage, b, 16);
        CHECK(w.empty() && b[0] == 7);
        w.keep(0x9000001000, kPage + 4, "abcd", 4), w.keep(0x9000001002, kPage + 6, "XY", 2), w.keep(5 * kPage, 5 * kPage, "zz", 2);
        w.over(kPage, b, 16);
        CHECK(!std::memcmp(b, "\7\7\7\7abXY\7\7\7\7\7\7\7\7", 16));
        std::memset(b, 7, sizeof b), w.over(kPage + 7, b, 3);
        CHECK(!std::memcmp(b, "Y\7\7", 3));
        std::memset(b, 7, sizeof b), w.over(2 * kPage, b, 16), w.over(5 * kPage + 2, b, 14);
        CHECK(b[0] == 7);
        std::string order;
        w.each([&](uint64_t gpu, const uint8_t* p, uint32_t n) { order += std::to_string(gpu % 100000) + std::string((const char*)p, n); });
        CHECK(order == std::to_string(0x9000001000 % 100000) + "abcd" + std::to_string(0x9000001002 % 100000) + "XY" + std::to_string(5 * kPage) + "zz" && w.size() == 3);
        w.clear();
        std::memset(b, 7, sizeof b), w.over(kPage, b, 16);
        CHECK(w.empty() && b[4] == 7);
    }
    {   // the pointers of a small buffer: another one into the same pool is none
        const auto pool = [](uint64_t v) { return v >= 0x100000000ull && !(v & 3) ? v & ~0xffffffull : 0; };
        const uint64_t a[4] = {0x9001000000, 0x1234, 0, 5}, same[4] = {0x9001000040, 0x99, 1, 5}, other[4] = {0x9002000000, 0x1234, 0, 5}, gone[4] = {0, 0x1234, 0, 5};
        const auto is = [&](const uint64_t* b) { return same_pools((const uint8_t*)a, (const uint8_t*)b, 32, pool); };
        CHECK(is(a) && is(same) && !is(other) && !is(gone));
        const auto look = [&](const uint64_t* b, Kind kind, uint32_t n) {
            Reads r;
            Reads::Found f;
            Page was(n, 0), now(n, 0);
            std::memcpy(was.data(), a, 32), std::memcpy(now.data(), b, 32);
            r.keep(kPage, was.data(), n, kind, false);
            r.compare(f, [&](const Reads::One&) { return now.data(); }, pool);
            return std::array<int64_t, 4>{f.compared, f.exact, f.searches, f.pools};
        };
        using A = std::array<int64_t, 4>;
        CHECK((look(a, Exact, 32) == A{1, 0, 0, 0}) && (look(same, Exact, 32) == A{1, 1, 0, 0}) && (look(same, Search, 32) == A{1, 0, 1, 0}));
        CHECK((look(other, Search, 32) == A{1, 0, 0, 1}) && (look(same, Search, kSearchMost + 8) == A{1, 1, 0, 0}));
    }
    {   // the same bytes read again and again are kept once, others are not; what does not fit is counted
        Reads r;
        uint32_t v = 1;
        for (int i = 0; i < 100; i++) r.keep(kPage + 64, &v, 4, Search, false);
        CHECK(r.size() == 1 && r.kept() == 100);
        r.keep(kPage + 64, &v, 4, Exact, true);
        Reads::Found f;
        uint32_t now = 2;
        r.compare(f, [&](const Reads::One& o) { CHECK(o.kind == Exact && o.pending); return (const uint8_t*)&now; }, [](uint64_t) { return 0; });
        CHECK(r.size() == 1 && f.exact == 1 && f.first == kPage + 64 && f.first_n == 4);
        v = 3, r.keep(kPage + 64, &v, 4, Exact, false);
        CHECK(r.size() == 2);
        Page big(kPage, 1);
        for (uint64_t i = 0; i < Reads::kMostBytes / kPage + 10; i++) r.keep(i * kPage, big.data(), kPage, Exact, false);
        CHECK(r.left_out() > 0 && r.left_out() < 20);
        r.clear();
        CHECK(!r.size() && !r.kept() && !r.left_out());
    }
    {   // the late pages come with the signal's, once, in order, and are forgotten
        LatePages l;
        const uint32_t pages[] = {3, 5, 9};
        CHECK(l.empty());
        for (uint32_t p : {9, 4, 4, 1, 12, 9}) l.add(p);
        CHECK((l.with(pages, 3) == std::vector<uint32_t>{1, 3, 4, 5, 9, 12}) && l.empty() && (l.with(pages, 3) == std::vector<uint32_t>{3, 5, 9}));
        l.add(7);
        CHECK((l.with(nullptr, 0) == std::vector<uint32_t>{7}));
        for (uint32_t i = 0; i < 1000000; i++) l.add(i % 50);
        CHECK(l.with(pages, 3).size() == 50);
        for (uint32_t i = 0; i < 1000000; i++) l.add(i);
        CHECK(l.with(nullptr, 0).size() == LatePages::kMost && l.empty());
    }
    {   // the pause: at once outside a pass; inside one after so many draws, and never between a draw's settings
        Pause p;
        for (int i = 0; i < 1000; i++) CHECK(!p.now(false, i & 1, i & 2));
        CHECK(p.now(true, false, false) && p.now(true, false, true));
        for (int round = 0; round < 3; round++) {
            int draws = 0;
            for (int i = 0;; i++) {
                const bool work = i % 5 == 4, stop = p.now(true, true, work);
                CHECK(!stop || work);
                if (stop) break;
                draws += work;
            }
            CHECK(draws == Pause::kMostWork);
        }
        for (int i = 0; i < 20; i++) p.now(true, true, true);
        CHECK(p.now(true, false, false));   // (the pass has ended meanwhile)
    }
    {   // the trust
        Trust t;
        const int64_t s = 1'000'000'000;
        CHECK(t.on(0) && !t.lost());
        t.rest(10 * s);
        CHECK(!t.on(11 * s) && t.on(12 * s));
        t.rest(12 * s);
        CHECK(!t.on(15 * s) && t.on(16 * s));
        for (int i = 0; i < 10; i++) t.rest(20 * s);
        CHECK(!t.on(83 * s) && t.on(84 * s) && !t.lost());
        int64_t now = 100 * s;
        for (int i = 0; i < Trust::kMostWrong; i++) {
            const bool last = t.wrong(now);
            CHECK(last == (i == Trust::kMostWrong - 1) && !t.on(now + s));
            now += 10'000 * s;
            CHECK(t.on(now) == !last);
        }
        CHECK(t.lost());
    }
    CHECK(kHeldFull + 3 < kMostHeld && kMostHeld < 48 - 12);
}

/// Guest memory of a few pages, the game that writes it, the GPU that writes the frame before's results into it, and the replay
struct Model {
    static constexpr int kPages = 40, kSmall = 30;   // (from kSmall on: a pool no capture has)
    std::mt19937 rng;
    std::vector<Page> mem = std::vector<Page>(kPages, Page(kPage, 0));
    std::vector<bool> mark = std::vector<bool>(kPages, false);   // (written by the game since a capture last looked)
    int64_t frames = 0, changed = 0, told = 0, unsure = 0, reads = 0;
    explicit Model(uint32_t seed) : rng(seed) {}
    uint32_t r(uint32_t n) { return rng() % n; }
    void put(int page, uint32_t at, const uint8_t* b, uint32_t n) { std::memcpy(mem[page].data() + at, b, n); }
    /// The game writes some pages; how often other bytes than there were: real
    void game(int n, double real) {
        for (int i = 0; i < n; i++) {
            const int page = r(kPages);
            const uint32_t at = r(kPage / 8) * 8, len = 8 * (1 + r(8));
            mark[page] = true;
            for (uint32_t k = at; k < std::min<uint32_t>(at + len, kPage); k++)
                if (rng() / 4294967296.0 < real) mem[page][k] = (uint8_t)rng();
        }
    }
    std::vector<uint32_t> scan() {   // (a capture's look: what was written in the small pools, the marks taken)
        std::vector<uint32_t> p;
        for (int i = 0; i < kSmall; i++)
            if (mark[i]) p.push_back(i), mark[i] = false;
        return p;
    }
    using Capture = std::map<uint32_t, Page>;
    Capture take(const std::vector<uint32_t>& pages) {
        Capture c;
        for (uint32_t p : pages) c[p] = mem[p];
        return c;
    }
    struct Read { int page; uint32_t at, n; Kind kind; std::vector<uint8_t> early; bool live; };
    struct Op { bool write; Read read; uint32_t w_at = 0; int w_page = 0; std::vector<uint8_t> bytes; };

    void frame() {
        frames++;
        // the GPU writes the frame before's results into these, somewhere between now and the end of the game's wait
        std::map<int, std::vector<std::pair<uint32_t, uint8_t>>> gpu;
        for (int i = 0, n = r(5); i < n; i++) {
            auto& g = gpu[r(kPages)];
            for (int k = 0; k < 40; k++) g.push_back({r(kPage), r(4) ? (uint8_t)0 : (uint8_t)rng()});
        }
        game(6, 0.3);
        // the submits: their captures (a page the GPU still writes is late)
        LatePages late;
        Capture was;
        for (int s = 0; s < 3; s++) {
            const auto pages = scan();
            for (uint32_t p : pages)
                if (gpu.count(p)) late.add(p);
            for (auto& [p, b] : take(pages)) was[p] = b;
            game(1, 0.3);
        }
        for (int i = kSmall; i < kPages; i++) mark[i] = false;   // (the submit's own collection)
        for (uint32_t p : scan()) was[p] = mem[p], gpu.count(p) ? late.add(p) : void();
        // recorded ahead: reads and writes, the GPU's results landing in between
        Reads kept;
        Writes writes;
        std::vector<Op> ops;
        const int n = 60, land = r(n);
        for (int i = 0; i < n; i++) {
            if (i == land)
                for (auto& [p, g] : gpu)
                    for (auto& [at, v] : g) mem[p][at] = v;
            Op o;
            o.write = r(8) == 0;
            const int page = r(kPages);
            const uint32_t at = r(kPage / 8 - 8) * 8, len = 8 * (1 + r(8));
            if (o.write) {
                o.w_page = page, o.w_at = at, o.bytes.resize(len);
                for (auto& b : o.bytes) b = (uint8_t)rng();
                writes.keep(0, page * kPage + at, o.bytes.data(), len);
            } else {
                Read& d = o.read;
                d = {page, at, len, r(2) ? Exact : Search, std::vector<uint8_t>(len), !was.count(page)};
                std::memcpy(d.early.data(), (d.live ? mem[page] : was[page]).data() + at, len);
                kept.keep(page * kPage + at, d.early.data(), len, d.kind, gpu.count(page) != 0);
                if (d.live) writes.over(page * kPage + at, d.early.data(), len);
            }
            ops.push_back(std::move(o));
        }
        // the end of the game's wait: the last of the frame's data, mostly the same bytes again; the signal, its capture with the late pages
        game(8, r(3) ? 0.0 : 0.02);
        const auto scanned = scan();
        const Capture now = take(late.with(scanned.data(), (int64_t)scanned.size()));
        CHECK(late.empty());
        // what the recording would have read there: the newest capture's page, else guest memory; its own writes over what was no capture's
        Writes own;
        bool differs = false, unsafe = false;
        for (const Op& o : ops) {
            if (o.write) {
                own.keep(0, o.w_page * kPage + o.w_at, o.bytes.data(), (uint32_t)o.bytes.size());
                continue;
            }
            const Read& d = o.read;
            reads++;
            const auto c = now.find(d.page);
            const auto s = was.find(d.page);
            const Page& p = c != now.end() ? c->second : s != was.end() ? s->second : mem[d.page];
            std::vector<uint8_t> b(p.begin() + d.at, p.begin() + d.at + d.n);
            if (d.live) own.over(d.page * kPage + d.at, b.data(), d.n);
            if (b == d.early) continue;
            differs = true;
            unsafe |= c == now.end() && d.page >= kSmall && !gpu.count(d.page);   // (a pool no capture has: only every so many frames looked at)
        }
        const std::vector<Page> at_signal = mem;
        const std::vector<bool> marks = mark;
        game(5, 1.0);   // (the game has gone on by the time the render thread is there)
        // let go: the look, the writes, the marks; then the signal's capture is there
        const auto pool = [](uint64_t v) { return v; };   // (every word a pool of its own: any other byte is a difference)
        const bool all = r(2);
        kept.look(all, [&](const Reads::One& o) { return mem[o.guest / kPage].data() + o.guest % kPage; }, pool,
                  [&](const Reads::One& o) { return (bool)mark[o.guest / kPage]; });
        writes.each([&](uint64_t, const uint8_t*, uint32_t) {});
        Reads::Found f;
        kept.compare(f, [&](const Reads::One& o) -> const uint8_t* {
            const auto c = now.find((uint32_t)(o.guest / kPage));
            return c == now.end() ? nullptr : c->second.data() + o.guest % kPage;
        }, pool);
        CHECK(!kept.left_out() && !f.searches);
        const bool said = f.exact + f.pools > 0;
        changed += differs, told += said, unsure += f.unsure;
        // whatever differs is told, unless the game has written there again by then, or no capture and no look has the page
        if (differs && !said && !f.unsure) CHECK(unsafe && !all);
        // and nothing else is: a read is told only where the bytes at the signal were others than those read
        if (said) {
            bool real = false;
            for (const Op& o : ops) {
                if (o.write) continue;
                const Read& d = o.read;
                const auto c = now.find(d.page);
                Page base = c != now.end() ? c->second : at_signal[d.page];
                std::vector<uint8_t> early(d.n);
                std::memcpy(early.data(), d.early.data(), d.n);
                real |= std::memcmp(base.data() + d.at, early.data(), d.n) != 0;
            }
            CHECK(real);
        }
    }
};

int main() {
    rules();
    int64_t frames = 0, changed = 0, told = 0, unsure = 0, reads = 0;
    for (uint32_t seed = 1; seed <= 200; seed++) {
        Model m(seed);
        for (int i = 0; i < 40; i++) m.frame();
        frames += m.frames, changed += m.changed, told += m.told, unsure += m.unsure, reads += m.reads;
    }
    std::printf("%lld frames, %lld reads; %lld frames with a read that would have been another at the signal, %lld told, %lld reads not sure\n", (long long)frames,
                (long long)reads, (long long)changed, (long long)told, (long long)unsure);
    CHECK(changed > frames / 50 && told > changed / 2 && changed < frames);
    return fails != 0;
}
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default="g++")
    a = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix="record-ahead-") as tmp:
        cpp, exe = Path(tmp) / "t.cpp", Path(tmp) / "t"
        cpp.write_text(SOURCE, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                        "-I", str(ROOT / "gpu/vk"), str(cpp), "-o", str(exe)], check=True, timeout=120)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    print(r.stdout, end="")
    if r.returncode:
        print(r.stderr[-3000:], end="")
        raise SystemExit(1)


if __name__ == "__main__":
    main()
