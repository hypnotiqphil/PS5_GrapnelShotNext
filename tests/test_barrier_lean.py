"""(ps5, Grapnel Shot Next) RX_VK_BARRIER_LEAN: what the renderer's barriers ask of the console's driver (gpu/vk/barrier_lean.h, vk_work.h).
No game, no GPU: the renderer's own code (vk_work.h's notes and macros, vk_texture.cpp's barriers) records random work into a small model of the
console: the driver's rules for a memory barrier (PS5_Mesa 0f86253f, radv_cmd_buffer.c radv_stage_flush, radv_src_access_flush,
radv_dst_access_flush) and the caches they flush (shaders' vector and scalar caches, colour and depth, L2 written back and dropped).

Every read of every command must see what a machine without caches would show, in each mode, and so must the CPU after each submission. An
update's bytes go to memory past L2, as the driver's WRITE_DATA (MEM_GRBM) may. The checks have teeth: copies of the code without one of its
rules must each show something old. And the point of it: L2 is dropped far less often.

python -I -B tests/test_barrier_lean.py --headers <Vulkan-Headers/include> [--cxx g++]
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
VK = Path(__file__).resolve().parents[1] / "gpu" / "vk"
COMMANDS = ("vkCmdPipelineBarrier2", "vkCmdBeginRendering", "vkCmdEndRendering", "vkCmdDraw", "vkCmdDispatch", "vkCmdCopyBuffer",
            "vkCmdCopyBufferToImage", "vkCmdFillBuffer", "vkCmdUpdateBuffer")

FIXTURE = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <utility>
#include <vector>
#include "barrier_lean.h"
#include "speed_trial.h"
namespace mkwvk {
bool env_on(const char*) { return false; }
void logf(const char*, ...) {}
struct GprofSpan { GprofSpan(VkCommandBuffer, const char*) {} };
struct { VkDriverId driver_id = VK_DRIVER_ID_MESA_RADV; } dev;
struct Host { int (*ab_value)(const char*, int); };
Host* host = nullptr;
}

// ---- the console: its caches, by address
constexpr int kAddr = 64, kLine = 4;   // (a read brings its whole line in; what is written, and written back, is each word's own)
struct Cache {
    bool has[kAddr]{}, dirty[kAddr]{};
    uint32_t v[kAddr]{};
    void drop() { std::fill_n(has, kAddr, false), std::fill_n(dirty, kAddr, false); }
};
uint32_t mem[kAddr], truth[kAddr], next_value = 1;
Cache l2, vec, scalar, targets;
long reads, stale, l2_drops, waits;
void l2_write(int a, uint32_t v) { l2.has[a] = l2.dirty[a] = true, l2.v[a] = v; }
uint32_t l2_read(int a) {
    for (int w = a / kLine * kLine; !l2.has[a] && w < (a / kLine + 1) * kLine; w++)
        if (w != a && !l2.has[w]) l2.has[w] = true, l2.dirty[w] = false, l2.v[w] = mem[w];
    if (!l2.has[a]) l2.has[a] = true, l2.dirty[a] = false, l2.v[a] = mem[a];
    return l2.v[a];
}
uint32_t through(Cache& c, int a) {
    if (!c.has[a])
        for (int w = a / kLine * kLine; w < (a / kLine + 1) * kLine; w++)
            if (!c.has[w]) c.has[w] = true, c.dirty[w] = false, c.v[w] = l2_read(w);
    return c.v[a];
}
void l2_flush() {   // (written back, dropped)
    for (int a = 0; a < kAddr; a++)
        if (l2.dirty[a]) mem[a] = l2.v[a];
    l2.drop(), l2_drops++;
}
void targets_flush() {
    for (int a = 0; a < kAddr; a++)
        if (targets.dirty[a]) l2_write(a, targets.v[a]);
    targets.drop();
}
void see(uint32_t got, int a) { reads++, stale += got != truth[a]; }

// ---- the command being recorded: what it reads and writes, and by which way
struct Work { std::vector<int> read_vec, read_scalar, read_cp, read_targets, write_shader, write_targets; } work_now;
void shaders() {
    for (int a : work_now.read_vec) see(through(vec, a), a);
    for (int a : work_now.read_scalar) see(through(scalar, a), a);
    for (int a : work_now.read_cp) see(l2_read(a), a);   // (indirect arguments: the command processor's reads go through L2 since GFX9)
    for (int a : work_now.write_shader) truth[a] = next_value, l2_write(a, next_value), vec.has[a] = true, vec.v[a] = next_value++;
}
void to_targets() {
    for (int a : work_now.read_targets) see(through(targets, a), a);
    for (int a : work_now.write_targets) truth[a] = next_value, targets.has[a] = targets.dirty[a] = true, targets.v[a] = next_value++;
}
// ---- the driver's rules (radv_cmd_buffer.c), for a barrier over all memory; can_skip_buffer_l2_flushes, nothing noncoherent drawn to
VkAccessFlags2 reads_of(VkPipelineStageFlags2 s) {
    VkAccessFlags2 r = 0;
    const bool all = s & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    if (all || (s & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT)) r |= VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT;
    if (all || (s & (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT)))
        r |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    if (all || (s & VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT)) r |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
    if (all || (s & VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT)) r |= VK_ACCESS_2_TRANSFER_READ_BIT;
    if (all) r |= VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT;
    return r;
}
void barrier(const VkMemoryBarrier2& b) {
    VkAccessFlags2 src = b.srcAccessMask, dst = b.dstAccessMask;
    if (src & VK_ACCESS_2_MEMORY_WRITE_BIT)
        src |= VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
               VK_ACCESS_2_TRANSFER_WRITE_BIT;
    if (dst & VK_ACCESS_2_MEMORY_READ_BIT) dst |= reads_of(b.dstStageMask);
    if (dst & VK_ACCESS_2_SHADER_READ_BIT) dst |= VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    if (b.srcStageMask & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) waits++;
    const VkAccessFlags2 colour = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, depth = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    // (the model's one targets cache: colour and depth must both be asked for)
    const bool cb = (src & (colour | VK_ACCESS_2_TRANSFER_WRITE_BIT)) || (dst & VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT);
    const bool db = (src & (depth | VK_ACCESS_2_TRANSFER_WRITE_BIT)) || (dst & VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
    if (cb && db) targets_flush();
    if (dst & (VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT)) scalar.drop();
    if (dst & (VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT |
               VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT)) vec.drop();
    if (src & (VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | colour | depth | VK_ACCESS_2_TRANSFER_WRITE_BIT)) l2_flush();
}
bool copy_by_draws;   // (an image's copy may be made by draws into colour)
namespace mkwvk::rec {
void rx_vkCmdPipelineBarrier2(VkCommandBuffer, const VkDependencyInfo* d) {
    for (uint32_t i = 0; i < d->memoryBarrierCount; i++) barrier(d->pMemoryBarriers[i]);
}
void rx_vkCmdBeginRendering(VkCommandBuffer, const VkRenderingInfo*) {}
void rx_vkCmdEndRendering(VkCommandBuffer) {}
void rx_vkCmdDraw(VkCommandBuffer, uint32_t, uint32_t, uint32_t, uint32_t) { shaders(), to_targets(); }
void rx_vkCmdDispatch(VkCommandBuffer, uint32_t, uint32_t, uint32_t) { shaders(); }
void rx_vkCmdCopyBuffer(VkCommandBuffer, VkBuffer, VkBuffer, uint32_t, const VkBufferCopy*) { shaders(); }
void rx_vkCmdCopyBufferToImage(VkCommandBuffer, VkBuffer, VkImage, VkImageLayout, uint32_t, const VkBufferImageCopy*) {
    if (copy_by_draws) work_now.write_targets = std::move(work_now.write_shader), work_now.write_shader.clear();
    shaders(), to_targets();
}
void rx_vkCmdFillBuffer(VkCommandBuffer, VkBuffer, VkDeviceSize, VkDeviceSize, uint32_t) { shaders(); }
void rx_vkCmdUpdateBuffer(VkCommandBuffer, VkBuffer, VkDeviceSize, VkDeviceSize, const void*) {   // (memory itself, past L2)
    for (int a : work_now.write_shader) truth[a] = mem[a] = next_value++;
}
}
namespace mkwvk {
@@WORK@@
bool gprof_glue_on() { return false; }
GprofGlue::GprofGlue(VkCommandBuffer c, const char* l) : cmd(c), label(l) {}
GprofGlue::~GprofGlue() {}
}
@@MACROS@@
namespace mkwvk {
@@DECLARED@@
@@BARRIERS@@
}
using namespace mkwvk;

std::mt19937 rng;
int upto(int n) { return (int)(rng() % (uint32_t)n); }
struct Since { bool written[kAddr]{}, read[kAddr]{}, target[kAddr]{}; } since;   // (since the last barrier of the command stream)
/// n addresses a command may read (or write) now with no barrier: none written (or read) since the last
std::vector<int> pick(int n, bool write, bool as_target = false) {
    std::vector<int> v;
    for (int i = 0; i < n; i++) {
        const int a = upto(kAddr);
        if (since.written[a] || (write && since.read[a])) continue;
        (write ? since.written : since.read)[a] = true;
        if (as_target) since.target[a] = true;
        v.push_back(a);
    }
    return v;
}
void ordered() { since = {}; }
void work(bool reads_only = false) {
    work_now = {};
    work_now.read_vec = pick(upto(4), false), work_now.read_scalar = pick(upto(3), false), work_now.read_cp = pick(upto(2), false);
    if (!reads_only) work_now.write_shader = pick(upto(4), true);
}
void one_run(int commands) {
    std::memset(mem, 0, sizeof mem), std::memset(truth, 0, sizeof truth);
    l2.drop(), vec.drop(), scalar.drop(), targets.drop(), ordered();
    const auto handle = [](uintptr_t n) { return reinterpret_cast<VkCommandBuffer>(n * 0x10); };
    uintptr_t made = 1 + (uintptr_t)upto(1000);
    VkCommandBuffer cmd = handle(made);
    barrier_lean_begin_recording(), barrier_fresh(cmd), last_barrier_cmd = VK_NULL_HANDLE;
    for (int i = 0; i < commands; i++) {
        switch (upto(13)) {
        case 0: case 1: case 2: work(), vkCmdDispatch(cmd, 1, 1, 1); break;
        case 3: work(), work_now.read_scalar.clear(), vkCmdCopyBuffer(cmd, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, nullptr); break;
        case 4: work_now = {}, work_now.write_shader = pick(2, true), vkCmdFillBuffer(cmd, VK_NULL_HANDLE, 0, 4, 0); break;
        case 5: {   // (an update: behind a barrier, gpu_put's own (keep) or another's)
            if (upto(4)) full_barrier(cmd, "test inline", upto(2)), ordered();
            work_now = {}, work_now.write_shader = pick(2, true);
            vkCmdUpdateBuffer(cmd, VK_NULL_HANDLE, 0, 4, nullptr);
            break;
        }
        case 6: work(), copy_by_draws = upto(2), vkCmdCopyBufferToImage(cmd, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL, 0, nullptr); break;
        case 7: case 8: {   // (a pass: its start barrier, draws, sometimes the game's barrier inside, which ends it and starts another)
            pass_start_barrier(cmd), ordered();
            vkCmdBeginRendering(cmd, nullptr);
            for (int n = 1 + upto(3); n > 0; n--) {
                work();
                work_now.read_targets = pick(upto(2), false, true), work_now.write_targets = pick(upto(3), true, true);
                vkCmdDraw(cmd, 3, 1, 0, 0);
                if (!upto(6)) {
                    full_barrier(cmd, "test inside a pass"), ordered();
                }
            }
            vkCmdEndRendering(cmd);
            break;
        }
        case 9: case 10: full_barrier(cmd, "test"), ordered(); break;
        case 11:
            if (!game_fragment_barrier(cmd, 0x12)) full_barrier(cmd, "test game");
            ordered();
            break;
        default:
            if (upto(3)) break;
            full_barrier(cmd, "test recording end", true), ordered();
            if (upto(2)) {   // (the submission's end, the driver's: everything written back and dropped; the CPU reads)
                targets_flush(), l2_flush(), l2_drops--, vec.drop(), scalar.drop();
                for (int a = 0; a < kAddr; a++) see(mem[a], a);
            }
            cmd = handle(upto(3) ? ++made : made);   // (another command buffer, or the same one again)
            barrier_lean_begin_recording(), barrier_fresh(cmd), last_barrier_cmd = VK_NULL_HANDLE;
        }
    }
}

int main(int argc, char** argv) {
    const int runs = argc > 1 ? atoi(argv[1]) : 300;
    for (int r = 0; r < runs && !stale; r++) rng.seed(1000 + (uint32_t)r), one_run(400);
    std::printf("%ld reads, %ld stale, %ld barriers waited, %ld dropped L2; noted: %ld barriers, %ld left L2 alone, %ld the targets too\n", reads, stale,
                waits, l2_drops, (long)barrier_lean::st_all.load(), (long)barrier_lean::st_l2_left.load(), (long)barrier_lean::st_targets_left.load());
    return stale ? 1 : 0;
}
'''

# Copies of the code without one of its rules, each of which must show something old: (what, the text, the text in its place)
BROKEN = [
    ("an update's memory not noted", "MKWVK_LEAVES(MKWVK_MEMORY, __VA_ARGS__), ::mkwvk::rec::rx_vkCmdUpdateBuffer(", "::mkwvk::rec::rx_vkCmdUpdateBuffer("),
    ("no write-back before an update", "::mkwvk::barrier_before_update(MKWVK_CMD0(__VA_ARGS__)), ", ""),
    ("an image's copy not noted as one into targets", "MKWVK_LEAVES(MKWVK_MEMORY | MKWVK_TARGETS, __VA_ARGS__), ::mkwvk::rec::rx_vkCmdCopyBufferToImage(",
     "::mkwvk::rec::rx_vkCmdCopyBufferToImage("),
    ("a pass not noted", "::mkwvk::barrier_pass(MKWVK_CMD0(__VA_ARGS__), true), ", ""),
    ("a barrier not noted as lean", "barrier_lean::notes.set(cmd, l.after);", "barrier_lean::notes.set(cmd, l.after & ~barrier_lean::kLean);"),
    ("a pass's end not noted", "::mkwvk::barrier_pass(MKWVK_CMD0(__VA_ARGS__), false), ", "::mkwvk::barrier_lean::notes.set(MKWVK_CMD0(__VA_ARGS__), 0), "),
]


def source():
    work = (VK / "vk_work.h").read_text(encoding="utf-8")
    texture = (VK / "vk_texture.cpp").read_text(encoding="utf-8")
    work_ns = between(work, "namespace mkwvk {\nextern thread_local uint64_t work_epoch;", "} // namespace mkwvk")[len("namespace mkwvk {"):]
    macros = [line for line in work.splitlines() if line.startswith("#define MKWVK_") or line.startswith(tuple("#define %s(" % c for c in COMMANDS))]
    if len([m for m in macros if m.startswith("#define vkCmd")]) != len(COMMANDS):
        raise SystemExit("FAIL: vk_work.h's macros are not where this test looks for them")
    declared = between((VK / "vk_texture.h").read_text(encoding="utf-8"), "void full_barrier(VkCommandBuffer cmd", "\n") + "\n"
    barriers = (between(texture, "thread_local VkCommandBuffer last_barrier_cmd = VK_NULL_HANDLE;", "\n") + "\n" +
                between(texture, "thread_local uint64_t work_epoch = 0;", "void texture_begin_recording("))
    return (FIXTURE.replace("@@WORK@@", work_ns).replace("@@MACROS@@", "\n".join(macros)).replace("@@DECLARED@@", declared)
            .replace("@@BARRIERS@@", barriers))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--headers", required=True, type=Path)
    p.add_argument("--runs", default="1500")
    a = p.parse_args()
    text = source()
    with tempfile.TemporaryDirectory(prefix="barrier-lean-") as tmp:
        def build(name, body, *more):
            cpp, exe = Path(tmp) / (name + ".cpp"), Path(tmp) / name
            cpp.write_text(body, encoding="utf-8")
            r = subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers", "-Wno-unused-function",
                                "-Wno-unused-parameter", *more, "-I" + str(a.headers), "-I" + str(VK), str(cpp), "-o", str(exe)],
                               capture_output=True, text=True, timeout=150)
            if r.returncode:
                raise SystemExit("FAIL: %s did not build\n%s" % (name, r.stderr[-4000:]))
            return exe

        def run(exe, mode, runs):
            return subprocess.run([str(exe), runs], capture_output=True, text=True, timeout=150, env={"RX_VK_BARRIER_LEAN": mode, "PATH": "/usr/bin"})

        for what, old, new in BROKEN:
            if text.count(old) != 1:
                raise SystemExit("FAIL: broken copy %r: its text is there %d times" % (what, text.count(old)))
        with ThreadPoolExecutor(4) as pool:
            exe = pool.submit(build, "current", text, "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined")
            broken = [pool.submit(build, "broken%d" % i, text.replace(old, new)) for i, (_, old, new) in enumerate(BROKEN)]
            exe, broken = exe.result(), [b.result() for b in broken]
            for mode, r in zip("0123", pool.map(lambda m: run(exe, m, a.runs), "0123")):
                print("mode %s: %s" % (mode, (r.stdout or r.stderr[-1500:]).strip()))
                if r.returncode:
                    raise SystemExit("FAIL: mode %s" % mode)
                n = [int(w) for w in r.stdout.replace(",", "").split() if w.isdigit()]
                waited, dropped = n[2], n[3]
                # (a random recording is a third copies, fills and updates, each of which wants the next one whole; the game's is not)
                if mode == "0" and dropped < waited or mode != "0" and dropped * 3 > waited * 2:
                    raise SystemExit("FAIL: mode %s: %d of %d barriers dropped L2" % (mode, dropped, waited))
            for (what, _, _), r in zip(BROKEN, pool.map(lambda b: run(b, "3", a.runs), broken)):
                if r.returncode == 0:
                    raise SystemExit("FAIL: broken copy %r passed" % what)
    print("PASS: what every read sees is right in every mode, %d broken copies caught" % len(BROKEN))


if __name__ == "__main__":
    main()
