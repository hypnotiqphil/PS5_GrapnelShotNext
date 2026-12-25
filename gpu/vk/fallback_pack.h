// (ps5, Grapnel Shot Next) RX_VK_FB_PACK: the game's indirect mesh draws, its foliage, in the mesh fallback's batches (fallback_overlap.h). The rules
// alone, no Vulkan: tests/test_fallback_pack.py. The idea is Longshot Oberon's (4.5.0, gpu/vk/fallback_pack.h, rimidalv333, GPL-3.0): the indirect
// draws, alone until then, side by side, their headers made by a compute shader that reads the game's count where it lies, and the records' buffer
// dealt out by what each program's draws came to lately. What is dealt, and by whom, is another here: Next's records lie line by line (one line of
// the area for each word of a record), and a program's lines are as far apart as its own record is wide, so two programs cannot take records from one
// place as Oberon's do. Each draw has a slice of its own, as the direct ones had: the area halved as often as its records allow.
//
// A direct draw's records are bounded by its workgroups. An indirect one's workgroups are counted on the GPU, so its slice is never under an eighth of
// the area (155,000 records of the widest program seen, 27 words; the most one draw of Kokiri's floor grass took on the PS5 was ~100,000), holds half
// as much again as the most its program's draws wanted of late (Learned, told by the GPU a few frames later), and what the batch leaves of the area goes to the
// slices closest to full. A draw that wants more all the same loses what does not fit, by the mesh stage's own check, as it always was past the whole
// area: nothing is written past a slice, and the next frames know better. The log says how often ("wanted more than their slice held").
//
// Alone, such a draw is a pass ended, a copy, four fills and a dispatch behind four or five full barriers, ~30 us of the PS5's GPU, ~40 a frame in Castle Town
// and in Kokiri Forest, most in runs of 3 to 6. A batch waits three times, however many it holds.
#pragma once
#include <algorithm>
#include <cstdint>
#include <unordered_map>

namespace mkwvk::fallback_pack {

constexpr uint32_t kMost = 24;        // the draws of a batch
constexpr uint32_t kHeader = 8;       // (words before a slice's records: MESH_FALLBACK_HEADER_WORDS)
constexpr uint32_t kMaxShift = 7;     // the smallest slice: a 128th of the area
constexpr uint32_t kUnits = 1u << kMaxShift;   // (the area, in slices of that size)
constexpr uint32_t kUnseenShift = 2;  // a program not heard of yet: a quarter of the area
constexpr uint32_t kLeastShift = 3;   // an indirect draw's slice, however little its program wanted until now: an eighth
constexpr uint32_t units(uint32_t shift) { return kUnits >> shift; }

/// The smallest slice that holds this many records of a program whose fit is this (the records the whole area holds: MeshFallbackFit);
/// the whole area when none does
inline uint32_t shift_for(uint32_t fit, uint64_t records) {
    uint32_t shift = kMaxShift;
    while (shift && (fit >> shift) < records) shift--;
    return shift;
}

/// What programs' indirect draws wanted of late: the most of the last kSpan to twice that many draws of each
class Learned {
public:
    static constexpr uint32_t kSpan = 32768;   // (of a program drawn twice a frame, some five minutes at 60 fps)
    void told(uint64_t program, uint32_t records) {
        One& o = by_[program];
        if (o.n >= kSpan) o.before = o.now, o.now = 0, o.n = 0;
        o.now = std::max(o.now, records), o.n++;
    }
    /// false: not heard of yet
    bool most(uint64_t program, uint32_t* records) const {
        const auto it = by_.find(program);
        if (it == by_.end()) return false;
        *records = std::max(it->second.now, it->second.before);
        return true;
    }
    size_t programs() const { return by_.size(); }

private:
    struct One {
        uint32_t now = 0, before = 0, n = 0;
    };
    std::unordered_map<uint64_t, One> by_;
};

/// The records an indirect draw's slice is asked to hold: half as much again as the most of late, and a few workgroups' more
inline uint64_t room_for(uint32_t most, uint32_t per_workgroup) { return (uint64_t)most + most / 2 + 16ull * per_workgroup; }

struct Slice {
    uint32_t fit = 1;       // (the program's records in the whole area)
    uint64_t records = 0;   // to hold: a direct draw's most, an indirect one's by room_for
    bool grows = false;     // (indirect: it may want more)
    uint32_t shift = 0;
    uint32_t offset = 0;    // where it begins, in words
};

/// A direct draw's slice: the smallest that holds the most records it can write; false: not even the whole area does
inline bool direct(Slice& s, uint32_t fit, uint64_t bound) {
    s = {fit, bound, false, shift_for(fit, bound), 0};
    return bound <= fit;
}
/// An indirect draw's slice, by what its program is known to want
inline void indirect(Slice& s, uint32_t fit, uint32_t per_workgroup, bool heard, uint32_t most) {
    s = {fit, 0, true, kUnseenShift, 0};
    if (heard) s.records = room_for(most, per_workgroup), s.shift = std::min(shift_for(fit, s.records), kLeastShift);
    else s.records = fit >> s.shift;
}

/// Whether a batch of n draws whose slices are `used` units has room for this one
inline bool room(uint32_t n, uint32_t used, const Slice& s) { return n < kMost && used + units(s.shift) <= kUnits; }

/// Every slice's place, largest first, so that they fill the area with no gap; what the area has left goes to the ones closest to full. area: its
/// words, without the headers. Together they fit (room)
inline void place(Slice* s, uint32_t n, uint32_t area) {
    uint32_t used = 0;
    for (uint32_t i = 0; i < n; i++) used += units(s[i].shift);
    while (true) {
        Slice* tight = nullptr;
        for (uint32_t i = 0; i < n; i++) {
            if (!s[i].grows || !s[i].shift || used + units(s[i].shift) > kUnits) continue;
            // (records / room, compared across: the larger share is the tighter)
            if (!tight || s[i].records * (uint64_t)(tight->fit >> tight->shift) > tight->records * (uint64_t)(s[i].fit >> s[i].shift)) tight = &s[i];
        }
        if (!tight) break;
        used += units(tight->shift), tight->shift--;
    }
    uint32_t at = 0;
    for (uint32_t shift = 0; shift <= kMaxShift; shift++)
        for (uint32_t i = 0; i < n; i++)
            if (s[i].shift == shift) s[i].offset = at, at += kHeader + (area >> shift);
}

} // namespace mkwvk::fallback_pack
