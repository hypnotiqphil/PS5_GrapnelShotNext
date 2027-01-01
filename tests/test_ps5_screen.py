"""The console's display (host/posix/ps5_screen.c, screen_even.h; no game, no console): each picture stands for as many refreshes as the
game's frame rate cap has to a frame. The rule alone against a made-up display of 119.88 Hz in made-up time: at 60 every picture for two
refreshes, whatever the frames' work goes up and down by, the display's own clock, how late it says what it shows and how close before a
refresh a picture may still come; nothing taken from the frame rate in a full place; 30, 40, 45, 120, no cap, a display of 59.94 Hz; with
frame generation all its pictures and the game's own frame rate, each picture for its share of the frame's refreshes. Then the
file with its thread in real time against stand-ins for VideoOut: that every flip is made once and in order, also when the waits for a
refresh fail, when nothing is shown for a second, when the output's refresh changes. And that the console's build has it."""
import argparse
import os
import re
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WRAPS = ["sceVideoOutSubmitFlip", "sceVideoOutIsOutputSupported"]


def build_has_it():
    link = (ROOT / "builder/crates/build-compile/src/ps5.rs").read_text(encoding="utf-8")
    names = re.search(r"pub const POSIX_SOURCES: \[&str; (\d+)\] = \[(.*?)\];", link, re.S)
    listed = re.findall(r'"([\w.]+)"', names[2])
    assert int(names[1]) == len(listed) and "ps5_screen.c" in listed, "the console's build does not compile ps5_screen.c"
    wraps = re.search(r"const SCREEN_WRAPS: \[&str; 2\] = \[(.*?)\];", link, re.S)
    assert re.findall(r'"(\w+)"', wraps[1]) == WRAPS
    assert "args.extend(SCREEN_WRAPS.iter()" in link, "the two calls are not wrapped at the link"
    source = (ROOT / "host/posix/ps5_screen.c").read_text(encoding="utf-8")
    for n in WRAPS:
        assert f"__wrap_{n}(" in source and f"__real_{n}(" in source
    vi = (ROOT / "host/nn_vi.c").read_text(encoding="utf-8")
    assert "const int64_t period = hos_ps5_screen_period(present_period(" in vi, "the game's frames do not follow the display"
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    held = replay[replay.index("int64_t pace_cap_period() {"):]
    assert held.index("if (hos_ps5_screen_holds()) return 0;") < held.index("frame_rate_cap_now()"), "two would hold the pictures"
    framegen = (ROOT / "gpu/vk/vk_framegen.cpp").read_text(encoding="utf-8")
    queue = framegen[framegen.index("void framegen_queue(uint64_t value) {"):]
    assert queue.index("hos_ps5_screen_made(") < queue.index("fg.jobs.push_back("), "frame generation's pictures would each be held for the whole frame"
    shown = framegen[framegen.index("for (int k = 0; k < s.shown; k++) {"):framegen.index("if (held == 2) taken[0] = taken[1];")]
    assert "if (s.line && s.refresh && k + 1 == s.shown) hos_ps5_screen_behind(t - j.set->due[f]);" in shown, "a row of made pictures before the display would stay"


def build(tmp, name, source, flags):
    exe = str(Path(tmp) / name)
    made = subprocess.run(["gcc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", *flags, str(ROOT / "tests" / source), "-pthread",
                           "-o", exe], capture_output=True, text=True)
    if made.returncode and "san" in name and "cannot find" in made.stderr:
        print(f"({name}: no such sanitizer here: left out)")
        return None
    assert made.returncode == 0, made.stderr
    return exe


def main():
    argparse.ArgumentParser(description=__doc__).parse_args()
    build_has_it()
    kinds = [("plain", []), ("tsan", ["-g", "-fsanitize=thread"]), ("asan", ["-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"])]
    even, display = "HOOKSHOT_PS5_SCREEN_EVEN", "HOOKSHOT_PS5_DISPLAY"
    cases = [("even", {}), ("before", {even: "0"}), ("caps", {}), ("made", {}), ("other", {}), ("dark", {}), ("fails", {}), ("spins", {}),
             ("turns", {even: "012"}), ("asked", {}), ("asked", {display: "3840x2160@60"}), ("asked", {display: "3840x2160@120"})]
    with tempfile.TemporaryDirectory(prefix="ps5-screen-") as tmp:
        rule = build(tmp, "rule", "ps5_screen_test.c", ["-fsanitize=undefined", "-fno-sanitize-recover=all"])
        r = subprocess.run([rule], capture_output=True, text=True, timeout=120)
        assert r.returncode == 0, r.stdout + r.stderr
        for want in ("60 on 119.88 Hz  ", "a full place, 20", "30 on 119.88", "60 and twice the", "30 and twice the"):
            print("\n".join(line[:130] for line in r.stdout.splitlines() if line.startswith(want)))
        jobs = []
        for name, flags in kinds:
            exe = build(tmp, name, "ps5_screen_threads_test.c", flags)
            jobs += [(name, exe, case, env) for case, env in cases] if exe else []

        def run(job):
            name, exe, case, env = job
            clean = {k: v for k, v in os.environ.items() if k not in (even, display)}
            # (the slow builds: only that nothing is lost, their times are not the game's)
            return job, subprocess.run([exe, case, *([] if name == "plain" else ["quick"])], env={**clean, **env}, capture_output=True, text=True,
                                       timeout=120)

        # (mostly asleep: side by side, the plain ones first and alone, whose times are looked at)
        for part, width in (([j for j in jobs if j[0] == "plain"], 4), ([j for j in jobs if j[0] != "plain"], 8)):
            with ThreadPoolExecutor(width) as pool:
                for (name, _, case, env), r in pool.map(run, part):
                    assert r.returncode == 0, f"{name} {case} {env}: {r.stdout}{r.stderr}"
                    print(f"{name} {r.stdout.strip().splitlines()[-1]}")
    print("ok")


if __name__ == "__main__":
    main()
