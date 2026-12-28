// (ps5) A read by the game of what the GPU writes, while the GPU has not come to that write yet (RX_VK_READ_BEFORE).
//
// The game reads some of the GPU's results without waiting for them: on the console it takes what is there, the frame before's while the GPU is still on its way to this frame's. Here such a read waits
// for a write that was recorded already (invalidate, vk_replay.cpp), or the write could land after the game's answer to it (it reads a count and sets it to 0). As long as a frame was recorded only after
// the game's signal for it, those reads came first and found nothing to wait for: 0 of 3,000 in every log from the PS5 up to 25/12/2026. With RX_VK_RECORD_AHEAD the frame's marks are all there with the
// signal, and in places where the game gets to such a read within a few ms of it, the game stood still until the GPU had done the whole frame: 8 ms, in every frame recorded ahead, so that the next one
// was not. Gerudo Valley ran at 48.0 fps so on 27/12/2026, 56.2 and 56.5 in the two runs before.
//
// The recordings go to the GPU in order and each says when it is done. One that lies more than kApart behind the last done one has not begun: its write is still to come, the memory holds what was there
// before it, and the game's answer is there long before the GPU is. Such a read does not wait. Every other one does, as before.
//
// tests/test_read_before.py
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mkwvk::read_before {
/// What is done, the one the GPU is in, and one that may begin while that ends
constexpr uint64_t kApart = 2;
constexpr uint64_t kPage = 4096;

/// What the GPU was given to write, and in which recording, in their order (the caller's lock)
class Marks {
public:
    explicit Marks(size_t most = 1 << 14) : ring(most) {}
    /// [lo, hi) is written by the recording seq. done: the last one known to be done, whose marks may go
    void give(uint64_t lo, uint64_t hi, uint64_t seq, uint64_t done) {
        if (hi <= lo || !seq) return;
        for (size_t i = 0; i < 6 && i < n; i++)   // (a program's draws bind the same range again and again)
            if (const One& o = at(n - 1 - i); o.lo == lo && o.hi == hi && o.seq == seq) return;
        while (n && at(0).seq <= done) drop();
        if (n == ring.size()) lost = std::max(lost, at(0).seq), drop();
        ring[(head + n++) % ring.size()] = {lo, hi, seq};
    }
    /// The first recording after `done` that writes to a page of [lo, hi). 0: none that is known here
    uint64_t first(uint64_t lo, uint64_t hi, uint64_t done) const {
        if (hi <= lo || lost > done) return 0;
        const uint64_t a = lo / kPage, b = (hi - 1) / kPage;
        uint64_t s = 0;
        for (size_t i = 0; i < n; i++)
            if (const One& o = at(i); o.seq > done && o.lo / kPage <= b && (o.hi - 1) / kPage >= a && (!s || o.seq < s)) s = o.seq;
        return s;
    }
    size_t size() const { return n; }

private:
    struct One { uint64_t lo = 0, hi = 0, seq = 0; };
    const One& at(size_t i) const { return ring[(head + i) % ring.size()]; }
    void drop() { head = (head + 1) % ring.size(), n--; }
    std::vector<One> ring;
    size_t head = 0, n = 0;
    uint64_t lost = 0;   // (the newest recording of which a mark had to go before it was done: until it is, nothing is known)
};

/// Whether the GPU, done with `done`, cannot have come to `first` yet
inline bool not_begun(uint64_t first, uint64_t done) { return first > done + kApart; }
} // namespace mkwvk::read_before
