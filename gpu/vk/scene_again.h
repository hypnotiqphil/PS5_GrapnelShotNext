// (Grapnel Shot Next, 2026-12-28) See-through things in the scene's own picture, when that picture is made anew and their pipeline is in no cache.
//
// A draw whose pipeline is still being compiled is left out when its targets hold an earlier frame's picture (vk_draw.cpp targets_persistent): the next frame draws it again, and a worker
// compiles meanwhile. Into targets made this very frame it is not left out: they may be drawn once and kept (a map, a baked light), and what is missing then is missing for good. So the
// thread that draws compiles the pipeline itself, and the game stands still. But the scene's own picture is made anew too, at every arrival in another place, and that one is drawn again in
// every frame. On 27/12/2026 the PS5 stood still for 4.0 s in the first picture of Zora's Fountain, for four pipelines that were in no cache, one after the other: 0.9, 1.3, 0.1 and 1.2 s. All
// four were a figure's materials in the way they are drawn while it fades (Link, with the camera close to him), with vertex layouts that the prepared lists do not name for those programs.
//
// So such a draw is left out there too, while a worker compiles, when it is laid over what others have drawn (blending on, a depth buffer: nothing is left undrawn beneath it) and its targets are
// of a kind (size, formats, samples) that the game draws in every frame: the kinds that passes are begun on are kept, with the number of frames in a row (kGap frames apart at most) that had
// one, and one that was there in kFrames of them counts as such for as long as the game runs. A picture drawn at a place's loading, once or for a few frames, never gets there, and one smaller
// than kPixels (a map, a cube's side) is not asked about. What the caches have is drawn at once, as before (about 1 ms).
// RX_VK_SCENE_AGAIN=0: as before; on by default on the PS5 alone, whose compiles take a second.
#pragma once
#include <atomic>
#include <cstdint>

namespace scene_again {

constexpr uint32_t kFrames = 120, kGap = 60;
constexpr uint32_t kPlaces = 256, kProbe = 16;   // (a power of two; how many places a kind may be put in)
constexpr uint32_t kEvery = ~0u;                 // (frames: the kind is one of every frame)
constexpr uint64_t kPixels = 640 * 360;

/// Whether targets may be the scene's: colour with a depth buffer, no smaller than a quarter of a small screen
inline bool scene_sized(uint32_t width, uint32_t height, int colours, bool depth) { return colours > 0 && depth && (uint64_t)width * height >= kPixels; }

/// The number of a kind of targets (never 0): their size, colour formats, samples and depth format
inline uint64_t kind_of(uint32_t width, uint32_t height, uint32_t samples, uint32_t depth_format, const uint32_t* formats, int n) {
    uint64_t h = 0xCBF29CE484222325ull;
    const auto add = [&h](uint64_t v) { h = (h ^ v) * 0x9E3779B97F4A7C15ull, h ^= h >> 29; };
    add((uint64_t)width << 32 | height), add((uint64_t)samples << 32 | depth_format), add((uint64_t)n);
    for (int i = 0; i < n; i++) add(formats[i]);
    return h ? h : 1;
}

/// Read and written by every recording thread without a lock: a frame counted twice or not at all when two begin a pass on the same new kind at once does no harm
class Kinds {
    struct Place {
        std::atomic<uint64_t> kind{0}, last{0};
        std::atomic<uint32_t> frames{0};
    };
    Place places[kPlaces];

public:
    /// A pass is begun on targets of this kind in this frame
    void drawn(uint64_t kind, uint64_t frame) {
        Place* spare = nullptr;
        for (uint32_t i = 0; i < kProbe; i++) {
            Place& p = places[(kind + i) & (kPlaces - 1)];
            const uint64_t k = p.kind.load(std::memory_order_relaxed), last = p.last.load(std::memory_order_relaxed);
            const uint32_t n = p.frames.load(std::memory_order_relaxed);
            if (k == kind) {
                if (last == frame) return;
                p.last.store(frame, std::memory_order_relaxed);
                if (n != kEvery) p.frames.store(frame - last > kGap ? 1 : n + 1 >= kFrames ? kEvery : n + 1, std::memory_order_relaxed);
                return;
            }
            // (a free place, else one whose kind has not come again)
            if (!spare && (!k || (n != kEvery && frame - last > kGap))) spare = &p;
        }
        if (!spare) return;   // (all taken: the kind is not known, and its draws wait as before)
        spare->kind.store(kind, std::memory_order_relaxed), spare->last.store(frame, std::memory_order_relaxed), spare->frames.store(1, std::memory_order_relaxed);
    }
    /// Whether the game draws targets of this kind in every frame
    bool every_frame(uint64_t kind) const {
        for (uint32_t i = 0; i < kProbe; i++) {
            const Place& p = places[(kind + i) & (kPlaces - 1)];
            if (p.kind.load(std::memory_order_relaxed) == kind) return p.frames.load(std::memory_order_relaxed) == kEvery;
        }
        return false;
    }
};

} // namespace scene_again
