// Where the retired imports lie, as one sorted list of ranges without overlaps (vk_memory.cpp retired_kept).
//
// An import taken in by a larger one leaves the table, and with RX_VK_KEEP_RETIRED (on the PS5 always) the driver keeps it to the end. The host asks before it gives
// memory of the game's back whether the GPU may still reach it (memory_guest_imported), and so does every small texture: both walked all the retired ones, a map node
// each. With imports of 1 MB on the PS5 (27/12/2026, import_chunk) there are over a thousand after five minutes. Nearly always none of them is near the range asked
// about, and that is what this list says at once. Ranges are only added: what it does not touch no retired import does, and where it touches one the walk decides.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace kept_ranges {

class Kept {
public:
    /// [lo, hi) as well; ranges it overlaps or meets become one with it
    void add(uint64_t lo, uint64_t hi) {
        if (hi <= lo) return;
        const auto first = std::lower_bound(v_.begin(), v_.end(), lo, [](const Range& r, uint64_t x) { return r.second < x; });
        auto last = first;
        for (; last != v_.end() && last->first <= hi; ++last) lo = std::min(lo, last->first), hi = std::max(hi, last->second);
        if (first == last) v_.insert(first, {lo, hi});
        else *first = {lo, hi}, v_.erase(first + 1, last);
    }
    /// whether a range added has a byte of [lo, hi)
    bool touches(uint64_t lo, uint64_t hi) const {
        const auto at = std::upper_bound(v_.begin(), v_.end(), lo, [](uint64_t x, const Range& r) { return x < r.second; });
        return lo < hi && at != v_.end() && at->first < hi;
    }
    size_t size() const { return v_.size(); }

private:
    using Range = std::pair<uint64_t, uint64_t>;
    std::vector<Range> v_;
};

}  // namespace kept_ranges
