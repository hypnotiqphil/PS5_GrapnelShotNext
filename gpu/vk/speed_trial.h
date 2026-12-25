// (ps5, Grapnel Shot Next) RX_VK_TRIAL=<minutes>[,3[,<last day>]]: the PS5's two speed-ups of 25/12/2026 (barrier_lean.h, fallback_pack.h) measured in one sitting. For
// that long in the game's scenes each is switched off and on again in turn, a few seconds at a time, and the log has what a frame took in each
// window; after it both stay as their own switches say. Two sittings never show the same views, two seconds side by side nearly do.
// A recording is made one way whole: both switches are read at its start. The rules alone, no Vulkan: tests/test_speed_trial.py
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdio>

namespace mkwvk::speed_trial {

/// RX_VK_TRIAL=<minutes>[,<step>[,<last day>]]: for how long, whether the barriers' next step is tried too (3), and the last day it does anything
/// (20261227), so that a line left in the console's settings is no more than that afterwards. today: the same way
struct Asked {
    double minutes = 0;
    bool next = false;
};
inline Asked asked(const char* text, int today) {
    double minutes = 0;
    int step = 0, last = 0;
    if (!text || std::sscanf(text, "%lf,%d,%d", &minutes, &step, &last) < 1 || minutes <= 0 || (last && today > last)) return {};
    return {minutes, step == 3};
}

constexpr int kBarriersOld = 1, kFoliageOld = 2, kBarriersNext = 4;   // (a phase's bits: 0 is both new, 3 both old; 4: RX_VK_BARRIER_LEAN=3, with ",3")
/// A round's windows: each phase twice, the second half the first one's mirror, so what drifts through a round (the camera) falls on all alike
constexpr int kRound = 8, kOrder[kRound] = {0, 1, 2, 3, 3, 2, 1, 0};
constexpr int kLongRound = 12, kLongOrder[kLongRound] = {0, 1, 4, 6, 3, 2, 2, 3, 6, 4, 1, 0};
constexpr int64_t kWindowNs = 2'000'000'000, kSettleNs = 300'000'000;   // (the start of a window is not counted: the GPU is still at the last one's)
constexpr int kSceneDraws = 300;   // (a frame of fewer draws is a menu, a film or a loading screen: the trial's time stands still)

struct Window {
    int phase = 0;
    int64_t frames = 0, wall_ns = 0, gpu_ns = 0, cpu_ns = 0, draws = 0;   // (cpu: the render thread's jobs)
};

class Trial {
public:
    /// The phase recordings are made in now: 0 outside the trial
    int phase() const { return now_phase_.load(std::memory_order_relaxed); }
    /// The window a recording that begins now is counted in; -1: none
    int64_t window() const { return counted_ ? n_ : -1; }
    bool on() const { return left_ns_ > 0; }
    void begin(double minutes, bool next = false) { left_ns_ = (int64_t)(minutes * 60e9), next_ = next; }
    int order(int64_t window) const { return next_ ? kLongOrder[window % kLongRound] : kOrder[window % kRound]; }
    /// A recording's GPU time, some frames later
    void gpu(int64_t window, int64_t ns) {
        if (window >= 0 && window > n_ - kKept) at(window).gpu_ns += ns;
    }
    /// A present, with the draws of its frame and the render thread's time since the last one. A window that is over and has its GPU time comes out
    /// (done, true)
    bool present(int64_t now, int64_t draws, int64_t cpu_ns, int64_t* index, Window* done) {
        const int64_t took = last_ ? now - last_ : 0;
        last_ = now;
        if (!on()) return false;
        // (a menu, or a pause of the game's: not counted, and the window starts anew after it)
        if (draws < kSceneDraws || took <= 0 || took > 250'000'000) {
            began_ = 0, counted_ = false;
            return false;
        }
        left_ns_ -= took;
        if (began_ && counted_) {
            Window& w = at(n_);
            w.frames++, w.wall_ns += took, w.draws += draws, w.cpu_ns += cpu_ns;
        }
        if (!began_) began_ = now;
        bool out = false;
        if (now - began_ >= kWindowNs || !on()) {
            if (n_ >= kKept - 1 && at(n_ - (kKept - 1)).frames) out = true, *index = n_ - (kKept - 1), *done = at(n_ - (kKept - 1));
            n_++, began_ = now, at(n_) = Window{order(n_)};
            now_phase_.store(on() ? order(n_) : 0, std::memory_order_relaxed);
        }
        counted_ = on() && now - began_ >= kSettleNs;
        return out;
    }

private:
    static constexpr int64_t kKept = 4;   // (windows kept while their last recordings' GPU time comes in)
    Window& at(int64_t n) { return kept_[n % kKept]; }
    Window kept_[kKept];
    std::atomic<int> now_phase_{0};
    int64_t left_ns_ = 0, last_ = 0, began_ = 0, n_ = 0;
    bool counted_ = false, next_ = false;
};

inline Trial trial;

} // namespace mkwvk::speed_trial
