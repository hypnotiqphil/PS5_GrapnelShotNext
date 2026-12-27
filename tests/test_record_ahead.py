"""(ps5, Grapnel Shot Next) RX_VK_RECORD_AHEAD, gpu/vk/record_ahead.h: a frame's work recorded before the game's signal for it. The rules one by one, then a model
of the game, the GPU's write-backs and the replay over some thousand made-up frames: whatever the recording read early is what it would have read at the signal,
or the look at the signal says so, and it says nothing else: not of bytes the stream lays its own updates over, whatever the GPU wrote there (on the PS5 the HUD's
matrix was told so in every frame, 26/12/2026). A page that was told is waited for from then on, and is then told only for what the game itself writes there.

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
#include <set>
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
            r.keep(kPage, was.data(), n, kind, false, false);
            r.compare(f, [&](const Reads::One&) { return now.data(); }, pool);
            return std::array<int64_t, 4>{f.compared, f.exact, f.searches, f.pools};
        };
        using A = std::array<int64_t, 4>;
        CHECK((look(a, Exact, 32) == A{1, 0, 0, 0}) && (look(same, Exact, 32) == A{1, 1, 0, 0}) && (look(same, Search, 32) == A{1, 0, 1, 0}));
        CHECK((look(other, Search, 32) == A{1, 0, 0, 1}) && (look(same, Search, kSearchMost + 8) == A{1, 1, 0, 0}));
    }
    {   // a look for the renderer's own use (the scene's camera): an older one is counted and is no difference, however long it is; read for something else too, it is one
        const auto told = [&](Kind first, Kind then) {
            Reads r;
            Reads::Found f;
            const Page was(560, 1), now(560, 2);
            r.keep(kPage, was.data(), 560, first, false, false), r.keep(kPage, was.data(), 560, then, false, false);
            r.compare(f, [&](const Reads::One&) { return now.data(); }, [](uint64_t) { return 0; });
            return std::array<int64_t, 3>{f.glances, f.exact, (int64_t)f.diffs.size()};
        };
        using B = std::array<int64_t, 3>;
        CHECK((told(Glance, Glance) == B{1, 0, 0}) && (told(Glance, Exact) == B{0, 1, 1}) && (told(Exact, Glance) == B{0, 1, 1}) && (told(Exact, Exact) == B{0, 1, 1}));
    }
    {   // the same bytes read again and again are kept once, others are not; what does not fit is counted
        Reads r;
        uint32_t v = 1;
        for (int i = 0; i < 100; i++) r.keep(kPage + 64, &v, 4, Search, false, true);
        CHECK(r.size() == 1 && r.kept() == 100);
        r.keep(kPage + 64, &v, 4, Exact, true, true);
        Reads::Found f;
        uint32_t now = 2;
        r.compare(f, [&](const Reads::One& o) { CHECK(o.kind == Exact && o.pending); return (const uint8_t*)&now; }, [](uint64_t) { return 0; });
        CHECK(r.size() == 1 && f.exact == 1 && f.diffs.size() == 1 && f.diffs[0].guest == kPage + 64 && f.diffs[0].n == 4 && !f.diffs[0].off);
        CHECK(f.diffs[0].was == 1 && f.diffs[0].now == 2 && f.diffs[0].pending);
        v = 3, r.keep(kPage + 64, &v, 4, Exact, false, false);
        CHECK(r.size() == 2);
        {   // a capture's copy stands at the signal: guest memory is not asked, unless the same bytes were read there too
            const auto told = [&](bool then) {
                Reads c;
                Reads::Found g;
                c.keep(kPage + 64, &v, 4, Exact, true, true);
                if (then) c.keep(kPage + 64, &v, 4, Search, false, false);
                c.look(true, [&](const Reads::One&) { return (const uint8_t*)&now; }, [](uint64_t) { return 0; }, [](const Reads::One&) { return false; });
                c.compare(g, [](const Reads::One&) { return (const uint8_t*)nullptr; }, [](uint64_t) { return 0; });
                return g.exact;
            };
            CHECK(told(false) == 0 && told(true) == 1);
        }
        Page big(kPage, 1);
        for (uint64_t i = 0; i < Reads::kMostBytes / kPage + 10; i++) r.keep(i * kPage, big.data(), kPage, Exact, false, false);
        CHECK(r.left_out() > 0 && r.left_out() < 20);
        r.clear();
        CHECK(!r.size() && !r.kept() && !r.left_out());
    }
    {   // where a read differs: the first four bytes that do, the last ones of it too
        uint8_t was[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10}, now[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        for (int i = 9; i >= 0; i--) {
            now[i] ^= 0x80;
            Reads r;
            Reads::Found f;
            r.keep(kPage, was, 10, Exact, false, false);
            r.look(true, [&](const Reads::One&) { return now; }, [](uint64_t) { return 0; }, [](const Reads::One&) { return false; });
            r.compare(f, [](const Reads::One&) { return (const uint8_t*)nullptr; }, [](uint64_t) { return 0; });
            uint32_t a = 0, c = 0;
            const uint32_t off = i / 4 * 4;
            std::memcpy(&a, was + off, std::min(4u, 10 - off)), std::memcpy(&c, now + off, std::min(4u, 10 - off));
            CHECK(f.exact == 1 && f.diffs.size() == 1 && f.diffs[0].off == off && f.diffs[0].was == a && f.diffs[0].now == c && !f.diffs[0].pending);
        }
    }
    {   // what lies over a read, against a byte by byte count
        std::mt19937 rng(5);
        for (int round = 0; round < 3000; round++) {
            Cover c;
            std::array<bool, 80> over{};
            for (int i = 0, n = rng() % 9; i < n; i++) {
                const uint64_t lo = rng() % 80, hi = std::min<uint64_t>(80, lo + rng() % 20);
                c.add(1000 + lo, 1000 + hi);
                for (uint64_t k = lo; k < hi; k++) over[k] = true;
            }
            if (rng() % 8 == 0) c.add(1010, 1005);   // (nothing)
            const uint64_t lo = rng() % 80, hi = lo + rng() % (81 - lo);
            uint64_t at = lo;
            c.outside(1000 + lo, 1000 + hi, [&](uint64_t a, uint64_t z) {
                CHECK(a < z && a >= 1000 + at && z <= 1000 + hi);
                for (; at < a - 1000; at++) CHECK(over[at]);
                for (; at < z - 1000; at++) CHECK(!over[at]);
            });
            for (; at < hi; at++) CHECK(over[at]);
            c.clear();
            int whole = 0;
            c.outside(5, 9, [&](uint64_t a, uint64_t z) { whole += a == 5 && z == 9; });
            CHECK(whole == 1);
        }
    }
    {   // the pages read too early: the GPU's write there is waited for, then all of its work, then no wait helps; the game's own change once is none
        Learned l;
        using D = std::vector<Reads::Diff>;
        const auto at = [](uint64_t page, bool gpu) { return D{{page * kPage + 8, 4, 0, 1, 2, gpu}, {page * kPage + 80, 4, 0, 1, 2, gpu}}; };
        CHECK(!l.size() && l.of(3) == Learned::No && l.add({}) && l.add(at(3, true)) && l.size() == 1 && l.waits() == 1 && l.of(3) == Learned::Write);
        CHECK(l.add(at(3, true)) && l.of(3) == Learned::All && l.waits() == 1 && !l.add(at(3, true)) && !l.add(at(3, false)) && l.of(3) == Learned::All);
        CHECK(!l.add(at(5, false)) && l.of(5) == Learned::Once && l.waits() == 1 && l.add(at(5, false)) && l.of(5) == Learned::All && l.waits() == 2 && !l.add(at(5, false)));
        CHECK(!l.add(at(7, false)) && l.add(at(7, true)) && l.of(7) == Learned::Write && l.waits() == 3 && l.of(4) == Learned::No);
        D two = at(9, true);
        for (const auto& d : at(10, false)) two.push_back(d);
        CHECK(!l.add(two) && l.of(9) == Learned::Write && l.of(10) == Learned::Once);
        for (uint64_t p = 100; l.size() < Learned::kMost; p++) CHECK(l.add(at(p, true)));
        CHECK(l.add(at(98, true)) && l.of(98) == Learned::Write && l.of(10) == Learned::No && l.size() == Learned::kMost);   // (in the place of one told once)
        CHECK(!l.add(at(99, true)) && l.of(99) == Learned::No && l.of(9) == Learned::Write);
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
    {   // the trust: rests, each twice as long up to a point; forgotten after a good stretch
        Trust t;
        const int64_t s = 1'000'000'000;
        CHECK(t.on(0));
        t.rest(10 * s);
        CHECK(!t.on(11 * s) && t.on(12 * s));
        t.rest(12 * s);
        CHECK(!t.on(15 * s) && t.on(16 * s));
        for (int i = 0; i < 10; i++) t.rest(20 * s);
        CHECK(!t.on(83 * s) && t.on(84 * s));
        int64_t now = 100 * s;
        for (const int64_t want : {10, 20, 40, 80, 160, 320, 320, 320}) {
            CHECK(t.wrong(now) == want * s && !t.on(now + want * s - 1) && t.on(now + want * s));
            now += 1000 * s;
        }
        for (int i = 0; i < Trust::kForgive - 1; i++) t.fine();
        CHECK(t.wrong(now) == 320 * s);   // (one frame short of it, and the count begins again)
        now += 1000 * s;
        for (int i = 0; i < Trust::kForgive - 1; i++) t.fine();
        t.rest(now);
        CHECK(!t.on(now + 63 * s) && t.on(now + 64 * s));
        now += 1000 * s;
        for (int i = 0; i < Trust::kForgive; i++) t.fine();
        t.rest(now);
        CHECK(!t.on(now + s) && t.on(now + 2 * s) && t.wrong(now) == 10 * s);
    }
    CHECK(kHeldFull + 3 < kMostHeld && kMostHeld < 48 - 12);
}

/// Guest memory of a few pages, the game that writes it, the GPU that writes the frame before's results into it, and the replay
struct Model {
    static constexpr int kPages = 40, kSmall = 30;   // (from kSmall on: a pool no capture has)
    std::mt19937 rng;
    std::vector<Page> mem = std::vector<Page>(kPages, Page(kPage, 0));
    std::vector<bool> mark = std::vector<bool>(kPages, false);   // (written by the game since a capture last looked)
    int64_t frames = 0, changed = 0, told = 0, unsure = 0, reads = 0, under = 0, gpus = 0;   // (gpus: reads told where the GPU alone had written since)
    const bool learns;   // (pages that were told are waited for from then on)
    Learned learned;
    int often[4];   // (the pages the GPU writes most of the time)
    explicit Model(uint32_t seed) : rng(seed), learns(seed % 2) {
        for (int& p : often) p = r(kPages);
    }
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
    struct Read { int page; uint32_t at, n; Kind kind; std::vector<uint8_t> early; bool live; std::vector<bool> over; };   // (over: the stream's own updates come there)
    static bool same(const Read& d, const uint8_t* b) {
        for (uint32_t i = 0; i < d.n; i++)
            if (!d.over[i] && b[i] != d.early[i]) return false;
        return true;
    }
    struct Op { bool write; Read read; uint32_t w_at = 0; int w_page = 0; std::vector<uint8_t> bytes; };

    void frame() {
        frames++;
        // the GPU writes the frame before's results into these, somewhere between now and the end of the game's wait
        std::map<int, std::vector<std::pair<uint32_t, uint8_t>>> gpu;
        std::set<int> known;   // (those of its pages the captures know of: the others are noted after them)
        for (int i = 0, n = r(5); i < n; i++) {
            const int page = r(4) ? often[r(4)] : r(kPages);
            auto& g = gpu[page];
            if (r(4)) known.insert(page);
            for (int k = 0; k < 40; k++) g.push_back({r(kPage), r(4) ? (uint8_t)0 : (uint8_t)rng()});
        }
        game(6, 0.3);
        // the submits: their captures (a page the GPU still writes is late)
        LatePages late;
        std::set<int> stale;   // (the late ones: copied before the GPU was done with them)
        Capture was;
        for (int s = 0; s < 3; s++) {
            const auto pages = scan();
            for (uint32_t p : pages)
                if (known.count(p)) late.add(p), stale.insert(p);
            for (auto& [p, b] : take(pages)) was[p] = b;
            game(1, 0.3);
        }
        for (int i = kSmall; i < kPages; i++) mark[i] = false;   // (the submit's own collection)
        for (uint32_t p : scan()) was[p] = mem[p], known.count(p) ? (late.add(p), (void)stale.insert(p)) : void();
        // recorded ahead: reads and writes, the GPU's results landing in between
        Reads kept;
        Writes writes;
        std::vector<Op> ops;
        const int n = 60, land = r(n);
        bool landed = false;
        const auto done = [&] {
            if (!landed)
                for (auto& [p, g] : gpu)
                    for (auto& [at, v] : g) mem[p][at] = v;
            landed = true;
        };
        std::set<int> waited;
        for (int i = 0; i < n; i++) {
            if (i == land) done();
            Op o;
            o.write = r(8) == 0;
            const int page = r(kPages);
            const uint32_t at = r(kPage / 8 - 8) * 8, len = 8 * (1 + r(8));
            if (o.write) {
                o.w_page = page, o.w_at = at, o.bytes.resize(len);
                for (auto& b : o.bytes) b = (uint8_t)rng();
                writes.keep(0, page * kPage + at, o.bytes.data(), len);
            } else {
                if (learned.of(page) >= Learned::Write) {   // (told before: the GPU is waited for, and a late copy taken again)
                    done(), waited.insert(page);
                    if (stale.erase(page)) was[page] = mem[page];
                }
                Read& d = o.read;
                d = {page, at, len, r(2) ? Exact : Search, std::vector<uint8_t>(len), !was.count(page), std::vector<bool>(len)};
                std::memcpy(d.early.data(), (d.live ? mem[page] : was[page]).data() + at, len);
                Cover over;
                if (r(3) == 0) {
                    d.kind = Exact;
                    for (int k = 0, m = 1 + r(3); k < m; k++) {
                        const uint32_t lo = r(len), hi = lo + r(len - lo + 1);
                        over.add(lo, hi);
                        for (uint32_t x = lo; x < hi; x++) d.over[x] = true;
                    }
                }
                over.outside(0, len, [&](uint64_t lo, uint64_t hi) {
                    kept.keep(page * kPage + at + lo, d.early.data() + lo, (uint32_t)(hi - lo), d.kind, gpu.count(page) != 0, !d.live);
                });
                if (d.live) writes.over(page * kPage + at, d.early.data(), len);
            }
            ops.push_back(std::move(o));
        }
        // the end of the game's wait: the last of the frame's data, mostly the same bytes again; the signal, its capture with the late pages
        done();
        game(8, r(3) ? 0.0 : 0.02);
        const auto scanned = scan();
        std::set<int> games(scanned.begin(), scanned.end());
        for (int i = kSmall; i < kPages; i++)
            if (mark[i]) games.insert(i);
        Capture now = take(late.with(scanned.data(), (int64_t)scanned.size()));
        std::set<int> lost;   // (written, but the capture could not copy them: guest memory is read there from now on)
        for (uint32_t p : scanned)
            if (r(60) == 0) now.erase(p), lost.insert(p);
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
            const Page& p = c != now.end() ? c->second : s != was.end() && !lost.count(d.page) ? s->second : mem[d.page];
            std::vector<uint8_t> b(p.begin() + d.at, p.begin() + d.at + d.n);
            if (d.live) own.over(d.page * kPage + d.at, b.data(), d.n);
            if (same(d, b.data())) {
                under += b != d.early;
                continue;
            }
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
            const int page = (int)(o.guest / kPage);
            const auto c = now.find(page);
            return c != now.end() ? c->second.data() + o.guest % kPage : lost.count(page) ? mem[page].data() + o.guest % kPage : nullptr;
        }, pool);
        CHECK(!kept.left_out() && !f.searches && (int64_t)f.diffs.size() == f.exact + f.pools);
        const bool said = f.exact + f.pools > 0;
        for (const Reads::Diff& d : f.diffs) {   // (a page waited for: only the game itself can have written there since)
            const int page = (int)(d.guest / kPage);
            CHECK(!waited.count(page) || games.count(page));
            gpus += !games.count(page);
        }
        if (learns) learned.add(f.diffs);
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
                if (c == now.end() && !d.live && !lost.count(d.page)) continue;   // (a capture's copy: the same one)
                const Page base = c != now.end() ? c->second : lost.count(d.page) ? mem[d.page] : at_signal[d.page];
                real |= !same(d, base.data() + d.at);
            }
            CHECK(real);
        }
    }
};

int main() {
    rules();
    int64_t frames = 0, changed = 0, told = 0, unsure = 0, reads = 0, under = 0, gpus[2] = {};
    for (uint32_t seed = 1; seed <= 40; seed++) {
        Model m(seed);
        for (int i = 0; i < 200; i++) m.frame();
        frames += m.frames, changed += m.changed, told += m.told, unsure += m.unsure, reads += m.reads, under += m.under, gpus[m.learns] += m.gpus;
    }
    std::printf("%lld frames, %lld reads; %lld frames with a read that would have been another at the signal, %lld told, %lld reads not sure; %lld reads "
                "differed only under the stream's own updates, none told; told for what the GPU alone had written: %lld reads, %lld where such pages are waited for from then on\n", (long long)frames, (long long)reads, (long long)changed,
                (long long)told, (long long)unsure, (long long)under, (long long)gpus[0], (long long)gpus[1]);
    CHECK(changed > frames / 50 && told > changed / 2 && changed < frames && under > 100 && gpus[0] > 200 && gpus[1] < gpus[0] / 2);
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
