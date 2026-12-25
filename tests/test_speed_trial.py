"""(ps5, Grapnel Shot Next) RX_VK_TRIAL, gpu/vk/speed_trial.h: two speed-ups switched off and on in turn while the game is played. A made-up
play-through (a GPU time that drifts and depends on the phase, reported some frames late, with menus and a loading pause in it): every phase gets
its share, the differences between them come out right, and after its minutes it is over and both are new.

python -I -B tests/test_speed_trial.py [--cxx g++]"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
SOURCE = r'''
#include "speed_trial.h"
#include <cmath>
#include <cstdio>
#include <deque>
using namespace mkwvk::speed_trial;
int fails;
#define CHECK(c) do { if (!(c)) std::printf("FAIL %d: %s\n", __LINE__, #c), fails++; } while (0)
int main(int argc, char**) {   // (an argument: the long round, with RX_VK_BARRIER_LEAN=3 in it)
    {
        const auto is = [](const char* text, double minutes, bool next) { const Asked a = asked(text, 20261226); return a.minutes == minutes && a.next == next; };
        CHECK(is(nullptr, 0, false) && is("", 0, false) && is("0", 0, false) && is("-3", 0, false) && is("no", 0, false));
        CHECK(is("4", 4, false) && is("2.5", 2.5, false) && is("4,3", 4, true) && is("4,2", 4, false));
        CHECK(is("4,3,20261226", 4, true) && is("4,3,20261227", 4, true) && is("4,3,20261225", 0, false) && is("4,0,20270101", 4, false));
    }
    Trial t;
    int64_t now = 1'000'000'000, i = 0;
    Window w;
    CHECK(!t.on() && t.phase() == 0 && t.window() == -1 && !t.present(now, 2000, 0, &i, &w));
    t.begin(argc > 1 ? 6 : 4, argc > 1);
    const int phases = argc > 1 ? 7 : 4;
    struct Late { int64_t window, ns; };
    std::deque<Late> late;
    double gpu[7]{}, frames[7]{}, wall[7]{}, cpu[7]{};
    int64_t windows = 0, last = -1, spent = 0, menus = 0;
    for (int64_t f = 0; t.on() && f < 100000; f++) {
        const bool menu = f % 3000 > 2700, load = f % 5000 == 4000;
        const int64_t step = load ? 900'000'000 : menu ? 16'666'667 : 25'000'000;
        const int phase = t.phase();
        CHECK(phase >= 0 && phase < phases && phase != 5);
        // (a frame's recordings, made in the phase of now; each new way saves: 1.0 ms the barriers, 0.3 more their next step, 0.5 ms the foliage)
        const double ms = 15.0 + 1.5 * std::sin(f / 700.0) + (phase & kBarriersOld ? 1.0 : phase & kBarriersNext ? -0.3 : 0.0) + (phase & kFoliageOld ? 0.5 : 0.0);
        for (int r = 0; r < 6; r++) late.push_back({t.window(), (int64_t)(ms * 1e6 / 6)});
        while (late.size() > 24) t.gpu(late.front().window, late.front().ns), late.pop_front();
        now += step;
        if (!menu && !load) spent += step;
        menus += menu;
        if (t.present(now, menu ? 12 : 2200, 9'000'000 + phase * 100'000, &i, &w)) {
            CHECK(i > last);
            last = i, windows++;
            gpu[w.phase] += w.gpu_ns / 1e6, frames[w.phase] += w.frames, wall[w.phase] += w.wall_ns / 1e6, cpu[w.phase] += w.cpu_ns / 1e6;
            // (a window a menu interrupts goes on after it)
            CHECK(w.phase == (argc > 1 ? kLongOrder[i % kLongRound] : kOrder[i % kRound]) && w.frames <= 160 && w.draws == 2200 * w.frames);
        }
    }
    CHECK(!t.on() && t.phase() == 0 && t.window() == -1 && menus > 100);
    CHECK(std::abs(spent / 60e9 - (argc > 1 ? 6.0 : 4.0)) < 0.02 && windows > 90);
    for (int p = 0; p < phases; p++)
        if (p != 5) gpu[p] /= frames[p], wall[p] /= frames[p], cpu[p] /= frames[p];
    std::printf("%lld windows; GPU ms a frame by phase %.3f %.3f %.3f %.3f %.3f %.3f\n", (long long)windows, gpu[0], gpu[1], gpu[2], gpu[3], gpu[4], gpu[6]);
    if (argc > 1) CHECK(std::abs(gpu[4] - gpu[0] + 0.3) < 0.12 && std::abs(gpu[6] - gpu[0] - 0.2) < 0.12);
    CHECK(std::abs(cpu[0] - 9.0) < 0.02 && std::abs(cpu[3] - 9.3) < 0.02);
    CHECK(std::abs(gpu[1] - gpu[0] - 1.0) < 0.12 && std::abs(gpu[2] - gpu[0] - 0.5) < 0.12 && std::abs(gpu[3] - gpu[0] - 1.5) < 0.12);
    CHECK(std::abs(wall[0] - 25.0) < 0.01);
    return fails != 0;
}
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default="g++")
    a = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix="speed-trial-") as tmp:
        cpp, exe = Path(tmp) / "t.cpp", Path(tmp) / "t"
        cpp.write_text(SOURCE, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                        "-I", str(ROOT / "gpu/vk"), str(cpp), "-o", str(exe)], check=True, timeout=120)
        for more in ([], ["long"]):
            r = subprocess.run([str(exe), *more], capture_output=True, text=True, timeout=60)
            print(r.stdout[-3000:] + r.stderr[-3000:], end="")
            if r.returncode:
                raise SystemExit("speed_trial: FAILED")
    print("speed_trial: ok")


if __name__ == "__main__":
    main()
