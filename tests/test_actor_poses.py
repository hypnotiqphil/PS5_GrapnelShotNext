"""The skinned draws' motion, for the upscalers and frame generation (gpu/vk/actor_poses.h, vk_temporal.cpp): cheaper, and the same.

tests/actor_poses_test.cpp runs the bookkeeping against the way it was done before over 12,000 made-up frames: each draw gets the same draw of the frame
before, and stands where it stood by its own copy of the bones. tests/actor_motion_test.cpp runs the two functions themselves over pretend graphics memory, the
chip three frames behind: at the addresses a draw is given stands that character's pose of this frame and of the one before. Then source checks: what every
draw reads without the lock is told of each change of the camera. No game, no GPU.

python -I -B tests/test_actor_poses.py --headers <Vulkan-Headers/include> [--cxx g++]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import between, block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

WORD = r'''
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
%s
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%%d %%s\n", __LINE__, #x); std::exit(1); } } while (0)
int main() {
    std::atomic<uint64_t> w{0};
    CHECK(!camera_taken(w, 0, 0) && !camera_taken(w, 7, 100));                     // (none yet)
    w = camera_word(7, 2560 * 1440);
    CHECK(camera_taken(w, 7, 2560 * 1440) && camera_taken(w, 7, 1280 * 720));      // (as large or smaller: the first wins)
    CHECK(!camera_taken(w, 7, 2560 * 1440 + 1) && !camera_taken(w, 8, 64));        // (a larger one, or the next frame: asked under the lock)
    w = camera_word((1ull << 32) + 3, 100);
    CHECK(camera_taken(w, (1ull << 32) + 3, 100) && !camera_taken(w, (1ull << 32) + 4, 100));
    return 0;
}
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default="g++")
    ap.add_argument("--headers", required=True)
    args = ap.parse_args()
    temporal = (VK / "vk_temporal.cpp").read_text(encoding="utf-8")
    inputs = (VK / "vk_fsr3_inputs.cpp").read_text(encoding="utf-8")
    header = (VK / "vk_temporal.h").read_text(encoding="utf-8")
    word = header[header.index("inline uint64_t camera_word("):]
    word = word[:word.index("\n}\n") + 3]
    with tempfile.TemporaryDirectory() as tmp:
        for name, text in (("poses", None), ("word", WORD % word)):
            src = ROOT / "tests" / "actor_poses_test.cpp"
            if text:
                src = Path(tmp) / (name + ".cpp")
                src.write_text(text, encoding="utf-8")
            exe = Path(tmp) / name
            subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(VK), str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
        cut = "\n".join([
            block(header, "struct SkinnedDraw {") + ";",
            "using ActorPush = dlss_actor::Push;",
            re.search(r"constexpr uint64_t kPoseBytes = [^\n]*", temporal).group(0),
            word,
            "struct State {\n    std::mutex mu;\n    std::atomic<uint64_t> cam_taken{0};\n    std::atomic<const Texture*> cam_depth{nullptr};\n    struct { VkImageView view = VK_NULL_HANDLE; } motion;\n    VkSampler point = VK_NULL_HANDLE;",
            between(temporal, "    // (actor motion: the skinned draws into the scene since the last upscale, and those the engine last drew with their poses",
                    "    uint64_t status_draws = 0,"),
            "};\nstatic State& st() { static State s; return s; }\nstatic uint32_t bones_used(const SkinnedDraw& k);",
            "static " + block(temporal, "bool actors_live()"),
            "static " + block(temporal, "int actor_motion(VkCommandBuffer cmd"),
            "static " + block(temporal, "void temporal_note_skinned_draw(const SkinnedDraw& k)"),
        ])
        (Path(tmp) / "cut.h").write_text(cut, encoding="utf-8")
        exe = Path(tmp) / "motion"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-g", "-fsanitize=address,undefined", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-I", str(VK), "-I", tmp,
                        "-isystem", args.headers, str(ROOT / "tests" / "actor_motion_test.cpp"), "-o", str(exe)], check=True)
        for env, unread in (({}, "0"), ({"RX_VK_DLSS_ACTOR_LIVE": "1"}, "0"), ({}, "0.1")):
            subprocess.run([str(exe), unread], check=True, env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0", **env})
    # (the camera and its word change together, or a draw would leave out a camera that is not there)
    assert len(re.findall(r"s\.cam\.valid = false", temporal)) == 0, "s.cam ends by cam_over alone"
    assert "void cam_over() { cam.valid = false, cam_taken.store(0, std::memory_order_relaxed); }" in temporal
    assert len(re.findall(r"s\.cam_over\(\)", temporal)) == 3
    assert re.search(r"if \(sharpen_only\) return;\n\s*s\.cam_depth\.store\(depth, [^\n]*\n\s*s\.cam_taken\.store\(camera_word\(now, \(uint64_t\)width \* height\)", temporal)
    assert re.findall(r"s\.cam\.valid = false;[^\n]*\n\s*(\S+)", inputs) == ["s.cam_taken.store(0,"]
    assert re.search(r"k\.valid = true;\n\s*s\.cam_taken\.store\(camera_word\(now, \(uint64_t\)width \* height\)", inputs)
    print("test_actor_poses: ok")


if __name__ == "__main__":
    main()
