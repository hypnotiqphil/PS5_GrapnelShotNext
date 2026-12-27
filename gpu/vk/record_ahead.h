// (ps5, Grapnel Shot Next) RX_VK_RECORD_AHEAD: a frame's work is recorded while the game still waits for the frame before it.
//
// The game hands a frame's work over in six submits, all of it behind a wait for one event of the CPU's. Then it waits until the GPU is done with the
// frame before, writes the last of the new frame's data (45 to 89 pages, 12 of them with other bytes than they had) and signals that event. The render thread
// started there: until then it stood in a wait for the late pages (5 to 9 ms a frame on the PS5), and afterwards the GPU ran dry before the first part came
// and between the parts (5 to 11 ms).
//
// Now the render thread goes past that wait when it has no job, and what it records is held: its command buffers are ended, their submits kept. At the signal
// they go, at once and in order. The GPU so starts nothing before the game allows it, and reads the game's memory when it always did. What is new is only what
// the recording itself does with that memory, up to 10 ms sooner:
//   - what it reads there (uniforms the renderer looks into, small buffers searched for pointers) is as the submits had it. Each read is kept and compared
//     with the memory at the signal (Reads), but for what the stream lays its own updates over (Cover). The GPU is still at the frame before meanwhile and may write what
//     was read: a page where that happened is waited for from then on (Learned). After a frame with one that no wait helps, the game's own doing, nothing is recorded
//     ahead for a while (Trust);
//   - what the stream writes there on the CPU (a report, a small clear) is kept, laid over what the recording reads later, and written at the signal (Writes);
//   - the marks of what the GPU will write, which the game's own reads wait for, are kept and given at the signal: a game's thread that waited for held work
//     would never come to make the signal that lets it go;
//   - a late page (written by the game while the frame before still writes it on the GPU) is not waited for. It is copied again with the signal's capture, on
//     the game's thread: the GPU is done with it by then, and the game has not gone on (LatePages).
// A game's thread that takes the renderer's lock to send work of its own has the held work go first (vk_replay.cpp ahead_lock).
//
// The rules alone, no Vulkan, no game: tests/test_record_ahead.py
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <vector>

namespace mkwvk::record_ahead {

constexpr uint64_t kPage = 4096;
constexpr int kMostHeld = 30;          // (parts held at most: of vk_replay.cpp's 48 recordings, with the frame before on the GPU)
constexpr int kHeldFull = kMostHeld - 4;   // (no more recorded from so many on: an op and the recording's end can make a part or two more)
constexpr int kSceneDraws = 200;       // (a frame of fewer draws is a menu, a film or a loading screen: nothing to win, recorded as before)
constexpr int kLookAtAll = 16;         // (one frame in so many has every read compared, not only those of pages known to have changed)
constexpr int64_t kRestNs = 2'000'000'000;      // (nothing recorded ahead for so long after a thread of the game's needed what was held, twice as long each time)
constexpr int64_t kWrongNs = 10'000'000'000;    // (the same after a frame with a read that differs)

/// The stream's writes on the CPU while its work is held, in order
class Writes {
public:
    bool empty() const { return list_.empty(); }
    size_t size() const { return list_.size(); }
    /// n bytes for guest memory at guest (gpu: the address they were written by), within one page
    void keep(uint64_t gpu, uint64_t guest, const void* src, uint32_t n) {
        const uint64_t page = guest / kPage;
        if (std::find(pages_.begin(), pages_.end(), page) == pages_.end()) pages_.push_back(page);
        list_.push_back({gpu, guest, n, (uint32_t)bytes_.size()});
        bytes_.insert(bytes_.end(), (const uint8_t*)src, (const uint8_t*)src + n);
    }
    /// dst holds guest memory's [guest, guest + n), within one page: the kept bytes over it
    void over(uint64_t guest, void* dst, uint32_t n) const {
        if (std::find(pages_.begin(), pages_.end(), guest / kPage) == pages_.end()) return;
        for (const One& w : list_) {
            const uint64_t lo = std::max(guest, w.guest), hi = std::min(guest + n, w.guest + w.n);
            if (lo < hi) std::memcpy((uint8_t*)dst + (lo - guest), bytes_.data() + w.at + (lo - w.guest), hi - lo);
        }
    }
    /// Each in order: f(gpu, bytes, n)
    template <class F> void each(F&& f) const {
        for (const One& w : list_) f(w.gpu, bytes_.data() + w.at, w.n);
    }
    void clear() { list_.clear(), bytes_.clear(), pages_.clear(); }

private:
    struct One { uint64_t gpu, guest; uint32_t n, at; };
    std::vector<One> list_;
    std::vector<uint8_t> bytes_;
    std::vector<uint64_t> pages_;   // (a dozen: most reads are elsewhere)
};

/// What a read was for: Exact, any other byte is a difference; Search, a small buffer read for the pointers in it, to bind the pools they point into
/// (vk_bank.cpp pointer_table), or an indirect dispatch's counts, which the GPU puts right itself (vk_draw.cpp grid_patch): only another pool is one.
/// Glance, a look for the renderer's own use, where a value a frame older does no harm: the scene's camera, for an upscaler's history (vk_temporal.cpp). Counted, no
/// difference. (On the PS5, 27/12/2026, with MAKO: the game writes the camera later than usual in the frame a change of place begins with, so each one had nothing
/// recorded ahead for 10 to 320 s)
enum Kind : uint8_t { Search = 0, Exact = 1, Glance = 2 };
constexpr uint32_t kSearchMost = 0x100;   // (a longer read is Exact, whatever it says)

/// Two reads of the same small buffer: whether the pointers in them name the same pools. pool_of(v): where the pool holding that address begins, 0 for a word
/// that is no pointer
template <class Pool> bool same_pools(const uint8_t* was, const uint8_t* now, uint32_t n, Pool&& pool_of) {
    for (uint32_t i = 0; i + 8 <= n; i += 8) {
        uint64_t a, b;
        std::memcpy(&a, was + i, 8), std::memcpy(&b, now + i, 8);
        if (a != b && pool_of(a) != pool_of(b)) return false;
    }
    return true;
}

/// What the stream lays over a read of its own (its uniform updates: vk_replay.cpp ub_overlay). Whatever the GPU has written under it by then, nobody uses it. (On the
/// PS5, 26/12/2026: the HUD's matrix, updated for each of its draws. 32 reads a frame were "changed" by it, and nothing was recorded ahead any more)
class Cover {
public:
    void clear() { list_.clear(); }
    void add(uint64_t lo, uint64_t hi) {
        if (lo >= hi) return;
        size_t apart = 0;
        for (size_t i = 0; i < list_.size(); i++) {
            const Span s = list_[i];
            if (s.hi < lo || hi < s.lo) list_[apart++] = s;
            else lo = std::min(lo, s.lo), hi = std::max(hi, s.hi);
        }
        list_.resize(apart);
        list_.push_back({lo, hi});
    }
    /// f(lo, hi) for each piece of [lo, hi) with nothing over it, in order
    template <class F> void outside(uint64_t lo, uint64_t hi, F&& f) {
        std::sort(list_.begin(), list_.end(), [](const Span& a, const Span& b) { return a.lo < b.lo; });
        for (const Span& s : list_) {
            if (s.hi <= lo) continue;
            if (s.lo >= hi) break;
            if (lo < s.lo) f(lo, s.lo);
            lo = s.hi;
        }
        if (lo < hi) f(lo, hi);
    }

private:
    struct Span { uint64_t lo, hi; };
    std::vector<Span> list_;   // (apart from each other)
};

/// The replay's reads of guest memory while its work is held
class Reads {
public:
    static constexpr size_t kMostBytes = 4u << 20;
    struct One { uint64_t guest; uint32_t n, at; Kind kind; bool pending, captured, other; uint32_t off, now; };   // (other: it differs, from off on, where memory has now)
    /// A read that would have been another at the signal: from byte off on; the four bytes there as they were read, and as they are
    struct Diff { uint64_t guest; uint32_t n, off, was, now; bool pending; };
    struct Found { int64_t compared = 0, exact = 0, searches = 0, pools = 0, unsure = 0, glances = 0; std::vector<Diff> diffs; };   // (exact, pools: real differences)
    /// [guest, guest + n) read, within one page. pending: the GPU may still write that page for the frame before. captured: from a capture's copy, which stands at the
    /// signal too, whatever the GPU has written to the page itself, unless the signal's own capture has the page
    void keep(uint64_t guest, const void* src, uint32_t n, Kind kind, bool pending, bool captured) {
        kept_++;
        uint32_t& slot = seen_[(guest / 4 * 0x9E3779B1u & 0xFFFFFFFFu) >> 22];   // (the same uniforms, read for draw after draw: once)
        if (slot < list_.size()) {
            One& o = list_[slot];
            if (o.guest == guest && o.n == n && !std::memcmp(bytes_.data() + o.at, src, n)) {
                o.kind = o.kind == Glance ? kind : kind == Glance ? o.kind : std::max(o.kind, kind);   // (the strictest of what it was for)
                o.pending |= pending, o.captured &= captured;
                return;
            }
        }
        if (bytes_.size() + n > kMostBytes) {
            left_out_++;
            return;
        }
        slot = (uint32_t)list_.size();
        list_.push_back({guest, n, (uint32_t)bytes_.size(), kind, pending, captured, false, 0, 0});
        bytes_.insert(bytes_.end(), (const uint8_t*)src, (const uint8_t*)src + n);
    }
    /// At the signal, before the GPU has any of the held work: which of them guest memory answers otherwise now (now(read): its bytes, null: not asked).
    /// The pages the GPU may have written since, and all: every one. written(read): the game has written there since the last capture looked, the signal's: it has
    /// gone on, and guest memory says nothing about what was there at the signal
    template <class Now, class Pool, class Written> void look(bool all, Now&& now, Pool&& pool_of, Written&& written) {
        for (One& o : list_) {
            if (o.captured || (!all && !o.pending)) continue;
            const uint8_t* const b = now(o);
            if (!b) continue;
            looked_++;
            if (differs(o, b, pool_of) != Real) continue;
            if (written(o)) unsure_++;
            else o.other = true, first_other(o, b);
        }
    }
    /// Then, against the signal's own capture (taken(read): its bytes, null: a page it does not have, not written since the submits). Where it has the page
    /// it decides: the game may have gone on to the next frame's data there since
    template <class Taken, class Pool> void compare(Found& f, Taken&& taken, Pool&& pool_of) const {
        f.compared += looked_, f.unsure += unsure_;
        for (One o : list_) {
            if (const uint8_t* const b = taken(o)) {
                const Verdict v = differs(o, b, pool_of);
                f.compared++, f.searches += v == SamePools, o.other = v == Real;
                if (o.other) first_other(o, b);
            }
            if (!o.other) continue;
            if (o.kind == Glance) {
                f.glances++;
                continue;
            }
            (o.kind == Search && o.n <= kSearchMost ? f.pools : f.exact)++;
            f.diffs.push_back({o.guest, o.n, o.off, word(bytes_.data() + o.at, o.off, o.n), o.now, o.pending});
        }
    }
    size_t size() const { return list_.size(); }
    int64_t kept() const { return kept_; }
    int64_t left_out() const { return left_out_; }
    void clear() {
        list_.clear(), bytes_.clear(), kept_ = left_out_ = looked_ = unsure_ = 0;
        std::fill(std::begin(seen_), std::end(seen_), ~0u);
    }
    Reads() { clear(); }

private:
    enum Verdict { Same, SamePools, Real };
    template <class Pool> Verdict differs(const One& o, const uint8_t* b, Pool&& pool_of) const {
        const uint8_t* const a = bytes_.data() + o.at;
        if (!std::memcmp(a, b, o.n)) return Same;
        return o.kind == Search && o.n <= kSearchMost && same_pools(a, b, o.n, pool_of) ? SamePools : Real;
    }
    static uint32_t word(const uint8_t* b, uint32_t off, uint32_t n) {
        uint32_t v = 0;
        std::memcpy(&v, b + off, std::min(4u, n - off));
        return v;
    }
    void first_other(One& o, const uint8_t* b) const {
        const uint8_t* const a = bytes_.data() + o.at;
        for (o.off = 0; o.off + 4 < o.n && !std::memcmp(a + o.off, b + o.off, 4);) o.off += 4;
        o.now = word(b, o.off, o.n);
    }
    std::vector<One> list_;
    std::vector<uint8_t> bytes_;
    uint32_t seen_[1024];
    int64_t kept_ = 0, left_out_ = 0, looked_ = 0, unsure_ = 0;
};

/// The pages an early read of which would have been another at the signal. Where the GPU was known to be writing (Write), a read waits from then on until it is done with
/// that, as the late pages' reads always did. Else it was the game's own doing, once (Once: at a change of place, say); a second time it is taken for a write of the
/// GPU's nobody noted, and a read waits for all the GPU has been given (All)
class Learned {
public:
    enum Wait : uint8_t { No, Once, Write, All };
    static constexpr size_t kMost = 64;
    size_t size() const { return list_.size(); }
    size_t waits() const { return waits_; }   // (pages waited for)
    Wait of(uint64_t page) const {
        for (const One& e : list_)
            if (e.page == page) return e.wait;
        return No;
    }
    /// What the look at a frame's reads found. false: one of them is not cured by a wait from now on
    bool add(const std::vector<Reads::Diff>& diffs) {
        if (diffs.empty()) return true;
        frame_++;
        bool helps = true;
        for (const Reads::Diff& d : diffs) helps &= one(d.guest / kPage, d.pending);
        waits_ = std::count_if(list_.begin(), list_.end(), [](const One& e) { return e.wait >= Write; });
        return helps;
    }

private:
    struct One { uint64_t page; Wait wait; bool helps; int64_t frame; };
    bool one(uint64_t page, bool pending) {
        One* free = nullptr;
        for (One& e : list_) {
            if (e.wait == Once && !free) free = &e;
            if (e.page != page) continue;
            if (e.frame == frame_) return e.helps;   // (another read of the same page)
            e.frame = frame_, e.helps = e.wait != All;
            e.wait = e.wait == Once && pending ? Write : All;
            return e.helps;
        }
        const One e{page, pending ? Write : Once, pending, frame_};
        if (list_.size() < kMost) list_.push_back(e);
        else if (free) *free = e;
        else return false;
        return e.helps;
    }
    std::vector<One> list_;   // (a few)
    size_t waits_ = 0;
    int64_t frame_ = 0;
};

/// (the game's thread) The pages its captures found late since the last signal: the signal's capture takes them again
class LatePages {
public:
    static constexpr size_t kMost = 1u << 16;   // (no signal for long, a load: the doubles go, and 256 MB of pages are enough)
    void add(uint32_t page) {
        if (late_.size() >= kMost && !full_) once(), full_ = late_.size() > kMost / 2;
        if (late_.size() < kMost) late_.push_back(page);
    }
    bool empty() const { return late_.empty(); }
    /// pages[0..n), in order, and the late ones among them, each once; the late ones are forgotten
    const std::vector<uint32_t>& with(const uint32_t* pages, int64_t n) {
        once();
        both_.clear();
        std::set_union(pages, pages + n, late_.begin(), late_.end(), std::back_inserter(both_));
        late_.clear(), full_ = false;
        return both_;
    }

private:
    void once() {
        std::sort(late_.begin(), late_.end());
        late_.erase(std::unique(late_.begin(), late_.end()), late_.end());
    }
    std::vector<uint32_t> late_, both_;
    bool full_ = false;
};

/// Where the recording stops for a job: at the next op outside a render pass, or after kMostWork more draws of one (a pass cut in two is stored and loaded
/// once more). The signal may be that job, with the GPU idle until it is done
class Pause {
public:
    static constexpr int kMostWork = 48;
    bool now(bool job, bool pass_open, bool work) {
        if (job && pass_open && work && work_++ < kMostWork) return false;
        if (job && pass_open && !work) return false;
        work_ = 0;
        return job;
    }

private:
    int work_ = 0;
};

/// Whether work is recorded ahead at all, any thread's to ask
class Trust {
public:
    static constexpr int kMostDoubled = 5, kForgive = 3600;
    bool on(int64_t now) const { return now >= from_.load(std::memory_order_relaxed); }
    /// Held work had to go without its signal, for a thread of the game's
    void rest(int64_t now) { fine_ = 0, until(now + (kRestNs << std::min(rests_.fetch_add(1, std::memory_order_relaxed), kMostDoubled))); }
    /// A frame with a read that differs, and no wait that helps: for how long nothing is recorded ahead now. Each time twice as long, five minutes at most
    int64_t wrong(int64_t now) {
        const int64_t ns = kWrongNs << std::min(wrong_.fetch_add(1, std::memory_order_relaxed), kMostDoubled);
        fine_ = 0, until(now + ns);
        return ns;
    }
    /// A frame let go by its signal, its reads as they should be. So many in a row, and what was before is forgotten
    void fine() {
        if (++fine_ >= kForgive) fine_ = 0, wrong_ = 0, rests_ = 0;
    }

private:
    void until(int64_t t) {
        int64_t was = from_.load(std::memory_order_relaxed);
        while (was < t && !from_.compare_exchange_weak(was, t, std::memory_order_relaxed)) {}
    }
    std::atomic<int> wrong_{0}, rests_{0}, fine_{0};
    std::atomic<int64_t> from_{0};
};

} // namespace mkwvk::record_ahead
