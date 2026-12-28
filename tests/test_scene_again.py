"""A pipeline in no cache does not hold the drawing thread up on arriving somewhere, and nothing that is drawn once is left out for it (gpu/vk/scene_again.h, vk_draw.cpp).

A draw whose pipeline is not ready is left out when its targets hold an earlier frame's picture. Into targets made this very frame the drawing thread waited, or compiled the pipeline itself: on
the PS5 4.0 s for four of them on arriving at Zora's Fountain (27/12/2026). Now a see-through draw is left out there too, when its targets are of a kind that the game draws in every frame.

1. The kinds (the real header): one is known after 120 frames with it, not before; a picture drawn for a few frames at each loading never is, however many loadings; a gap starts the count again
   until then and does nothing after; hundreds of kinds seen once do not drive the scene's out, nor keep a new one from being known, nor do as many of every frame as the game has (the first
   version had too few places for the 110 it counted: the scene's own found none); several threads at once. Which targets are asked about at all: colour and depth, 640x360 pixels and more.
2. The draw (the real code of draw(), quick_pipeline and quick_pipe.h, cut out, over a made-up driver whose compile takes a second): into a new picture of a known kind a pipeline from the caches is
   drawn with at once, one in no cache is left out and asked for once, its worker's build left in its turn; a solid draw's, one into a new picture of an unknown kind, a small one or one without
   depth, or by a program that writes memory, is made on the spot, as before, and with the switch off always; when the worker has it, it is drawn with.

python -I -B tests/test_scene_again.py [--cxx clang++] [--vulkan-headers <include>]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--vulkan-headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]

KINDS = r'''
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>
#include <vector>
#include "scene_again.h"
#define CHECK(ok) do { if (!(ok)) { std::fprintf(stderr, "failed line %d: %s\n", __LINE__, #ok); std::exit(1); } } while (0)
using namespace scene_again;
int main() {
    const uint32_t scene_f[] = {122}, map_f[] = {37}, two[] = {97, 97};
    const uint64_t scene = kind_of(2560, 1440, 1, 126, scene_f, 1), map = kind_of(1024, 1024, 1, 126, map_f, 1);
    CHECK(scene && map && scene != map && scene != kind_of(2560, 1440, 1, 0, scene_f, 1) && scene != kind_of(1440, 2560, 1, 126, scene_f, 1) && scene != kind_of(2560, 1440, 4, 126, scene_f, 1) &&
          kind_of(1, 1, 1, 0, two, 2) != kind_of(1, 1, 1, 0, two, 1));
    auto k = std::make_unique<Kinds>();
    uint64_t f = 1000;
    for (uint32_t i = 0; i < kFrames; i++, f++) {
        CHECK(!k->every_frame(scene));
        k->drawn(scene, f), k->drawn(scene, f), k->drawn(scene, f);   // (three passes on it in one frame are one frame)
    }
    CHECK(k->every_frame(scene));
    f += 100000;
    CHECK(k->every_frame(scene));   // (a long loading later as well)
    k->drawn(scene, f);
    CHECK(k->every_frame(scene));
    // a map drawn for ten frames at each of 300 loadings
    for (int load = 0; load < 300; load++, f += 5000)
        for (int i = 0; i < 10; i++) k->drawn(map, f + i);
    CHECK(!k->every_frame(map));
    // one drawn every sixth frame (a reflection's side) is one of every frame too
    const uint64_t side = kind_of(256, 256, 1, 126, scene_f, 1);
    for (uint32_t i = 0; i < kFrames; i++, f += 6) k->drawn(side, f);
    CHECK(k->every_frame(side));
    // hundreds of kinds seen once: the scene's stays, and a new size of it is known after its 120 frames
    for (uint32_t i = 0; i < 900; i++, f += 3) k->drawn(kind_of(100 + i, 50, 1, 0, map_f, 1), f);
    CHECK(k->every_frame(scene) && k->every_frame(side));
    int known = 0;
    for (uint32_t w = 0; w < 20; w++, f += 1000) {   // (sizes tried in the options, one after another)
        const uint64_t other = kind_of(1280 + 16 * w, 720 + 9 * w, 1, 126, scene_f, 1);
        for (uint32_t i = 0; i < kFrames; i++, f++) k->drawn(other, f);
        known += k->every_frame(other);
    }
    CHECK(known == 20 && k->every_frame(scene));
    // as many of every frame as the game has kinds in all, each of them known
    auto m = std::make_unique<Kinds>();
    for (uint64_t g = 1; g <= kFrames; g++)
        for (uint32_t i = 0; i < 110; i++) m->drawn(kind_of(640 + i, 360, 1, 126, scene_f, 1), g);
    int all = 0;
    for (uint32_t i = 0; i < 110; i++) all += m->every_frame(kind_of(640 + i, 360, 1, 126, scene_f, 1));
    CHECK(all == 110);
    CHECK(scene_sized(2560, 1440, 1, true) && scene_sized(640, 360, 2, true) && !scene_sized(256, 256, 1, true) && !scene_sized(2560, 1440, 1, false) && !scene_sized(12288, 12288, 0, true));
    // several threads (each frame's passes on some of them): known in the end, nothing else is
    auto t = std::make_unique<Kinds>();
    std::vector<std::thread> ts;
    for (int n = 0; n < 4; n++) ts.emplace_back([&, n] { for (uint64_t i = 1; i < 4000; i++) t->drawn(scene, i), t->drawn(kind_of(8, (uint32_t)(n * 4000 + i), 1, 0, map_f, 1), i); });
    for (auto& x : ts) x.join();
    CHECK(t->every_frame(scene) && !t->every_frame(map));
    std::puts("ok");
}
'''

DRAW = r'''
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vulkan/vulkan.h>
#include "quick_pipe.h"
#include "scene_again.h"
#define CHECK(ok) do { if (!(ok)) { std::fprintf(stderr, "failed line %d: %s\n", __LINE__, #ok); std::exit(1); } } while (0)
#define PROF_EXACT() (void)0
struct Program { uint64_t key; bool mesh = false; const void* fallback = nullptr; bool writes = false; };
struct NvnState { struct { uint32_t blend_en = 0; } color; };
struct Texture { uint64_t first_render_frame = 0; };
struct Targets { Texture* color[8]{}; Texture* depth = nullptr; int n = 0; uint32_t width = 0, height = 0; VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT; VkFormat color_format[8]{}, depth_format{}; };
struct { struct { bool pipelineCreationCacheControl = true; } vk13; int driver_id = 0; VkDevice device = nullptr; } dev;
static uint64_t frame = 1;
static uint64_t texture_frame_no() { return frame; }
static bool program_modules_dropped(const Program&) { return false; }
static bool writes_memory(const Program& p) { return p.writes; }
static bool env_value_off(const char* v) { return !*v || !strcmp(v, "0"); }
static std::string said;
static void logf(const char* f, ...) { said += f, said += "\n"; }
static double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
thread_local bool ask_start_first = false, quick_build = false, gate_busy = false;
static bool cached = false;
static int asked = 0, compiled_here = 0, hurried = 0, waited = 0;
static VkPipeline build_graphics(const Program&, const NvnState&, const Targets&, VkPrimitiveTopology, int = -1, bool* cold = nullptr) {
    if (cold) { asked++; if (cached) return (VkPipeline)(uintptr_t)0x10; *cold = true; return VK_NULL_HANDLE; }
    CHECK(quick_build);
    compiled_here++;
    return (VkPipeline)(uintptr_t)0x20;
}
static void vkDestroyPipelineX(VkDevice, VkPipeline, const void*) {}
#define vkDestroyPipeline vkDestroyPipelineX
static bool jobs_hurry(const std::atomic<bool>&) { hurried++; return true; }
static bool jobs_wait_for(const std::atomic<bool>& f, double) { return f.load(); }
static void wait_for(std::atomic<bool>&) { waited++; }
static double pipe_wait_budget_ms() { return 0; }
static int64_t st_waits, st_pending_skips; static double st_wait_ms;
PIPE_ENTRY
QUICK
PERSISTENT
AGAIN
struct Use { int left = 0; void skipped() { left++; } };
/// The real part of draw(): true: drawn, with the entry's pipeline
static bool solid = false;
static bool draw(PipeEntry* pe, const Program& p, const Targets& at, bool actor_turf = false, bool always_wait = false) {
    NvnState s; s.color.blend_en = solid ? 0 : 1; const VkPrimitiveTopology topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; Use use;
    const auto part = [&] {
DECIDE
        use.left = -1;
    };
    part();
    return use.left < 0;
}
static Targets targets(Texture& c, Texture& d, uint32_t w = 2560) {
    Targets t; t.color[0] = &c, t.depth = &d, t.n = 1, t.width = w, t.height = 1440, t.color_format[0] = VK_FORMAT_B10G11R11_UFLOAT_PACK32, t.depth_format = VK_FORMAT_D32_SFLOAT;
    return t;
}
int main(int argc, char** argv) {
    const bool on = argc > 1 && !strcmp(argv[1], "on");
    Program p{0x4e017b11a5b1c4a5ull}, w{0x77ull};
    w.writes = true;
    Texture oc, od;
    const Targets old_scene = targets(oc, od);
    oc.first_render_frame = od.first_render_frame = 1;
    for (; frame < 400; frame++) targets_counted(old_scene);
    // an arrival: the scene's picture is made anew
    frame = 5000;
    Texture c, d;
    c.first_render_frame = d.first_render_frame = frame;
    const Targets scene = targets(c, d);
    cached = true;
    { PipeEntry e; CHECK(draw(&e, p, scene) && asked == 1 && !compiled_here && e.pipeline.load()); }   // (in a cache: at once, either way)
    cached = false;
    PipeEntry e;
    const bool drawn = draw(&e, p, scene);
    if (!on) {
        CHECK(drawn && compiled_here == 1 && asked == 2 && !hurried);   // (as before: made on the spot)
        return std::puts("ok"), 0;
    }
    CHECK(!drawn && !compiled_here && asked == 2 && !hurried && st_pending_skips == 1 && !waited);
    CHECK(!draw(&e, p, scene) && asked == 2 && !hurried && !compiled_here && !waited);   // (another draw with it in the same frame: not asked again)
    frame++;
    CHECK(!draw(&e, p, scene) && asked == 2 && !compiled_here && !waited);                    // (the next frame: its targets hold a picture now)
    e.pipeline = (VkPipeline)(uintptr_t)0x30, e.ready = true;                                  // (the worker is done)
    CHECK(draw(&e, p, scene) && !compiled_here);
    // a picture of a kind that the game does not draw in every frame, a program that writes memory, the turf's: made on the spot, as before
    frame = 9000, c.first_render_frame = d.first_render_frame = frame;
    { PipeEntry x; CHECK(draw(&x, p, targets(c, d, 1920)) && compiled_here == 1); }
    { solid = true; PipeEntry x; CHECK(draw(&x, p, scene) && compiled_here == 2); solid = false, compiled_here = 1; }
    for (int i = 0; i < 2; i++) {   // (small, and one without depth: not asked about, however often they come)
        Targets t = targets(c, d, i ? 2560 : 100);
        if (i) t.depth = nullptr;
        const uint64_t was = frame;
        for (int f = 0; f < 400; f++, frame++) targets_counted(t);
        frame = was;
        PipeEntry x;
        CHECK(draw(&x, p, t) && compiled_here == 2);
        compiled_here = 1;
    }
    { PipeEntry x; CHECK(draw(&x, w, scene) && compiled_here == 2); }
    { PipeEntry x; CHECK(draw(&x, p, scene, true) && compiled_here == 3); }
    { PipeEntry x; draw(&x, p, scene, false, true); CHECK(waited == 1 && compiled_here == 3); }
    CHECK(said.find("is in no cache, for the scene's new picture") != std::string::npos);
    std::puts("ok");
}
'''


def main():
    a = argparse.ArgumentParser()
    a.add_argument("--cxx", default="clang++")
    a.add_argument("--vulkan-headers", default="")
    o = a.parse_args()
    text = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8").replace("\r\n", "\n")
    parts = {
        "PIPE_ENTRY": between(text, "struct PipeEntry {\n", "std::unordered_map<uint64_t, std::unique_ptr<PipeEntry>> pipelines;"),
        "QUICK": between(text, "/// (longshot) RX_VK_QUICK_MS, read once and logged: quick_pipe.h", "/// (longshot) RX_VK_PIPE_WAIT_MS, read once and logged") +
        between(text, "/// (longshot, ported from Mako, by sharkiix, 8292d363) A pipeline for a draw whose full build is not done", "// ---- samplers (by NVN sampler parameters) ----"),
        "PERSISTENT": between(text, "/// Whether the targets of a draw kept a picture from an earlier frame", "/// (Grapnel Shot Next, scene_again.h) The kinds of targets passes were begun on"),
        "AGAIN": between(text, "/// (Grapnel Shot Next, scene_again.h) The kinds of targets passes were begun on", "VkImageLayout depth_attachment_layout("),
        "DECIDE": between(text, "    if (!pe->ready.load(std::memory_order_acquire)) {\n        const bool may_skip =", "    if (use.on) use.pipeline_made("),
    }
    if "    if (same) return;\n    end_pass(cmd);\n    targets_counted(at);\n" not in between(text, "void begin_pass(VkCommandBuffer cmd, const Targets& at", "if (at.has_block_images) {"):
        sys.exit("FAIL: a pass's kind of targets is not counted where the pass is begun")
    code = DRAW
    for name, cut in parts.items():
        code = code.replace(name + "\n", cut + "\n", 1)
    inc = ["-I", str(ROOT / "gpu/vk")] + (["-I", o.vulkan_headers] if o.vulkan_headers else [])
    with tempfile.TemporaryDirectory() as d:
        for name, src, runs in (("kinds", KINDS, [[]]), ("draw", code, [["on"], ["off"]])):
            c, exe = Path(d) / (name + ".cpp"), Path(d) / name
            c.write_text(src, encoding="utf-8")
            r = subprocess.run([o.cxx, "-std=c++20", "-w", "-O1", "-pthread", *inc, "-o", str(exe), str(c)], capture_output=True, text=True)
            if r.returncode:
                sys.exit("FAIL: %s does not compile:\n%s" % (name, r.stderr[:3000]))
            for args in runs:
                r = subprocess.run([str(exe), *args], capture_output=True, text=True, env={"RX_VK_SCENE_AGAIN": "1" if args != ["off"] else "0"})
                if r.returncode or r.stdout.strip() != "ok":
                    sys.exit("FAIL (%s %s): %s" % (name, " ".join(args), r.stderr or r.stdout))
    print("test_scene_again: ok")


main()
