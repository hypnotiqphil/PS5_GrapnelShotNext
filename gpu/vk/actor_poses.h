// (ps5, Grapnel Shot Next, 2027-01-01) A frame's skinned draws, for the motion that the upscalers and frame generation take (vk_temporal.cpp): which
// model each one is of, which copy of it, where it stands, and which draw of the frame before it was. The rules are dlss_actor.h's; this is the
// bookkeeping alone, with no Vulkan in it: tests/test_actor_poses.py holds it against the way it was done before.
//
// With frame generation on, a PS5's render thread needed 15.7 to 18.6 ms a frame in Castle Town for 12.4 without (1/1/2027), and the game fell from 56
// frames a second to 47. Counted on a PC there: 525 skinned draws a frame, 249 of them into the scene's depth and the same characters again into another
// one that nobody asks about. Each took the bones its part uses out of its character's palette, 5.7 KB of them: 2.6 MB a frame, and each was copied four
// times over. The 249 have 48 palettes between them, 249 KB. So a draw into another depth is not looked at (temporal_note_skinned_draw), and a palette is
// read once a frame and shared by its character's 5 to 31 parts.
// Nor is a draw looked for among all those noted before it, and the lists and tables keep their room from frame to frame: once a frame every draw and
// every model went through tables made anew, some thousands of allocations. (And at the 512th draw of a frame all that was noted before it was
// thrown away: in this place nearly all characters had the camera's motion alone.)
#pragma once

#include "dlss_actor.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace mkwvk::actor_poses {

constexpr uint32_t kMost = 1024;       // (a frame's draws; those past it have the camera's motion alone)
constexpr uint32_t kMostPalettes = 512;
constexpr uint32_t kBones = 280;       // (a palette's at the most)
constexpr uint32_t kFull = UINT32_MAX;
constexpr int kNone = -1;

/// A list in a frame's vector, by a number: a table of a power of two places, at most half of them taken (a search ends), emptied by its stamp
template <uint32_t Places>
class Index {
public:
    void clear() {
        if (!++stamp) {   // (round once in 4 billion frames)
            for (Place& p : places) p.stamp = 0;
            stamp = 1;
        }
    }
    /// What is at `key`, kNone: nothing
    int find(uint64_t key) const {
        for (uint32_t at = home(key); places[at].stamp == stamp; at = (at + 1) & (Places - 1))
            if (places[at].key == key) return places[at].value;
        return kNone;
    }
    void set(uint64_t key, int value) {
        uint32_t at = home(key);
        while (places[at].stamp == stamp && places[at].key != key) at = (at + 1) & (Places - 1);
        places[at] = {key, stamp, value};
    }

private:
    struct Place {
        uint64_t key = 0;
        uint32_t stamp = 0;   // (the frame it is of: another's is an empty place)
        int value = kNone;
    };
    static uint32_t home(uint64_t key) { return (uint32_t)((key * 0x9e3779b97f4a7c15ull) >> 40) & (Places - 1); }
    std::vector<Place> places = std::vector<Place>(Places);
    uint32_t stamp = 1;
};

/// What is known of a draw
struct Draw {
    uint64_t key = 0;                          // (dlss_actor::key: the model, and in the low byte which copy of it in its frame)
    uint64_t target = 0;                       // (its depth target, any number that names it)
    uint32_t origin_at = 0, bones_at = 0;      // (its pose, in bytes into the frame's: its origin, and its palette's first bone)
    uint32_t nbones = 0;                       // (the bones its vertices use, the palette's first)
    int next = kNone, last = kNone;            // (the next draw of the same model; its last, kept by the first)
    bool read = false;                         // (its pose was read as it was drawn: its place is known)
    bool kept = false;                         // (its pose is in the frame's pose buffer: the next frame may pair with it)
    float place[3]{};                          // (where it stands: its origin and the mean of its bones' translations, as dlss_actor::place_of)
};

/// A character's bones, as the first of its draws read them
struct Palette {
    uint64_t address = 0;      // (where the game has them)
    uint32_t bones = 0, at = 0;
    uint32_t sums = 0;         // (its bones' translations added up, from there in Frame::sums)
    uint64_t stamp = 0;        // (what was there when they were read, as ub_stamp says)
};

/// A frame's draws, by model, and their palettes, by address
class Frame {
public:
    std::vector<Draw> draws;
    std::vector<Palette> palettes;
    uint32_t used = 0;     // (bytes of poses given out)
    uint64_t frame = 0;    // (when its poses were taken)

    void clear() {
        draws.clear(), palettes.clear(), sums.clear();
        models.clear(), addresses.clear();
        used = 0;
    }
    /// So many bytes of the frame's poses, a multiple of 16, of `room` in all: where they are, kFull: no longer there
    uint32_t give(uint32_t bytes, uint32_t room) {
        if ((uint64_t)used + bytes > room) return kFull;
        const uint32_t at = used;
        used += bytes;
        return at;
    }
    /// The first draw of a model (a key of it, whichever copy), kNone: none. The others by next
    int first(uint64_t key) const { return models.find(key >> 8); }
    /// One more draw of `model` (a key with any low byte). nullptr: there are too many
    Draw* add(uint64_t model, uint32_t nbones) {
        if (draws.size() >= kMost) return nullptr;
        const int i = (int)draws.size(), head = first(model);
        draws.emplace_back();
        Draw& d = draws.back();
        d.nbones = nbones, d.last = i;
        if (head == kNone) {
            d.key = model & ~0xffull;
            models.set(model >> 8, i);
        } else {
            Draw& h = draws[head];
            d.key = (model & ~0xffull) | std::min<uint64_t>((draws[h.last].key & 0xff) + 1, 255);
            draws[h.last].next = i, h.last = i;
        }
        return &d;
    }
    /// The palette at `address` as a draw before read it, if it had the bones this one needs and they stand there still (`stamp`: ub_stamp's, now). nullptr: to be read
    const Palette* palette(uint64_t address, uint32_t nbones, uint64_t stamp) const {
        const int i = addresses.find(address);
        if (i == kNone) return nullptr;
        const Palette& p = palettes[i];
        return stamp && p.stamp == stamp && p.bones >= nbones ? &p : nullptr;
    }
    /// A palette read: `m`, its bones, 3 x 4 row-major each; `at`, where they went; `stamp`, ub_stamp's before they were read. nullptr: there are too many
    const Palette* add_palette(uint64_t address, uint32_t bones, uint32_t at, const float* m, uint64_t stamp) {
        if (palettes.size() >= kMostPalettes || !bones) return nullptr;
        addresses.set(address, (int)palettes.size());
        palettes.push_back({address, bones, at, (uint32_t)sums.size(), stamp});
        const Palette& p = palettes.back();
        Sum s{};
        sums.resize(sums.size() + bones);
        for (uint32_t b = 0; b < bones; b++, m += 12) {
            if (std::isfinite(m[3]) && std::isfinite(m[7]) && std::isfinite(m[11])) s.x += m[3], s.y += m[7], s.z += m[11], s.n += 1.0f;
            sums[p.sums + b] = s;
        }
        return &p;
    }
    /// Where a draw stands that uses the first `nbones` of a palette's bones: dlss_actor::place_of, from the sums
    void place(const Palette& p, const float origin[3], uint32_t nbones, float out[3]) const {
        const Sum& s = sums[p.sums + std::clamp(nbones, 1u, p.bones) - 1];
        const float n = nbones && s.n > 0.0f ? 1.0f / s.n : 0.0f;
        out[0] = origin[0] + s.x * n, out[1] = origin[1] + s.y * n, out[2] = origin[2] + s.z * n;
    }

private:
    struct Sum { float x = 0, y = 0, z = 0, n = 0; };   // (of the bones up to one: those whose translation is a number, and how many they are)
    std::vector<Sum> sums;
    Index<2 * kMost> models;
    Index<2 * kMostPalettes> addresses;
};

/// Which draw of the frame before each of this frame's is
class Pairs {
public:
    std::vector<int> partner;   // (by this frame's draws: an index into the frame before's, kNone: the camera's motion alone)

    /// The draws into `target`. Those read as they were drawn pair by place, all copies of a model at once (dlss_actor::pair_by_place, never further
    /// apart than reach), where the frame before has copies read so; else the same n-th draw of the model, unless that one is already another's by place
    void find(const Frame& now, const Frame& then, uint64_t target, float reach) {
        partner.assign(now.draws.size(), kNone);
        if (then.draws.empty()) return;
        taken.assign(then.draws.size(), 0);
        for (int i = 0; i < (int)now.draws.size(); i++) {
            if (now.draws[i].key & 0xff) continue;   // (a model at its first draw)
            const int other = then.first(now.draws[i].key);
            if (other == kNone) continue;
            a.clear(), b.clear();
            for (int x = i; x != kNone; x = now.draws[x].next)
                if (now.draws[x].target == target && now.draws[x].read) a.push_back(x);
            for (int y = other; y != kNone; y = then.draws[y].next)
                if (then.draws[y].kept && then.draws[y].read) b.push_back(y);
            if (a.size() == 1 && b.size() == 1) {
                if (one_by_one(now.draws[a[0]], then.draws[b[0]], reach)) partner[a[0]] = b[0], taken[b[0]] = 1;
            } else if (!a.empty() && !b.empty()) {
                placed(now, a, pa), placed(then, b, pb);
                const std::vector<int>& pairs = dlss_actor::pair_by_place(pa, pb, reach, room);
                for (size_t n = 0; n < pairs.size(); n++)
                    if (pairs[n] >= 0) partner[a[n]] = b[pairs[n]], taken[b[pairs[n]]] = 1;
            }
            for (int x = i; x != kNone; x = now.draws[x].next) {
                const Draw& d = now.draws[x];
                if (d.target != target || (d.read && !b.empty())) continue;
                int same = kNone;
                for (int y = other; y != kNone; y = then.draws[y].next)
                    if (then.draws[y].kept && then.draws[y].key == d.key) same = y;
                if (same != kNone && !taken[same]) partner[x] = same;
            }
        }
    }

private:
    /// dlss_actor::pair_by_place for one copy in each frame, as nearly every model is
    static bool one_by_one(const Draw& x, const Draw& y, float reach) {
        double d = 0.0;
        for (int c = 0; c < 3; c++) {
            const double e = (double)x.place[c] - (double)y.place[c];
            d += e * e;
        }
        if (std::isfinite(d) && d <= (double)reach * (double)reach) return true;
        return (x.key & 0xff) == (y.key & 0xff) && std::sqrt(d) <= (double)reach;
    }
    static void placed(const Frame& f, const std::vector<int>& of, std::vector<dlss_actor::Placed>& out) {
        out.clear();
        for (int i : of) {
            const Draw& d = f.draws[i];
            out.push_back({{d.place[0], d.place[1], d.place[2]}, (int)(d.key & 0xff)});
        }
    }
    std::vector<char> taken;
    std::vector<int> a, b;
    std::vector<dlss_actor::Placed> pa, pb;
    dlss_actor::PairRoom room;
};

} // namespace mkwvk::actor_poses
