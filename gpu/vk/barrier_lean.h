// (ps5, Grapnel Shot Next) RX_VK_BARRIER_LEAN: what a barrier asks of the console's driver. After Longshot Oberon's gpu/vk/barrier_lean.h (4.5.0,
// rimidalv333, GPL-3.0), whose rules these are; the notes are kept another way here. The rules alone, no Vulkan calls: tests/test_barrier_lean.py
//
// The renderer's barriers are memory barriers over everything: 400 to 530 a frame in Next's scenes (the log's "full barriers recorded", 24/12/2026).
// PS5_Mesa's RADV (0f86253f, the kit's; radv_cmd_buffer.c) makes each one a wait for the shaders, a flush of the colour and depth caches,
// new shader caches and, for any write named in the source's access mask with no image beside it, RADV_CMD_FLAG_INV_L2: the GPU's whole 4 MB L2
// cache written back and thrown away (radv_src_access_flush). So what came after each barrier was read from memory again: shaders, descriptors,
// vertices, textures.
// This GPU does not need that: its colour and depth caches go through L2 (16 L2 slices, a power of two: ac_gpu_info.c tcc_rb_non_coherent is
// false, can_skip_buffer_l2_flushes true), as the command processor's reads of indirect arguments do since GFX9. An image for which it does not
// hold (radv_image_is_l2_coherent) is noted by the driver as it is drawn to (rb_noncoherent_dirty), and radv_dst_access_flush adds the flush of L2.
//
// So a barrier's source is given no access: the same waits, the same flushes of the colour and depth caches and new shader caches (asked for
// from the destination's side, radv_dst_access_flush), and L2 stays. What still writes L2 back and drops it, as before:
//  - the first barrier of a command buffer (the CPU may have written since), and the first after a copy, a fill, an update, a query's reset or
//    results or a marker (memory the command processor may write beside L2);
//  - every barrier towards the host, a copy's own (it names a transfer's write), and the end of every recording (full_barrier's keep);
//  - the one before an update (vkCmdUpdateBuffer; not in Oberon's). The driver has the command processor write its bytes to memory itself, not
//    through L2 (radv_update_memory_cp: WRITE_DATA, MEM_GRBM). What a shader wrote to the same bytes before would still be in L2, and go over the
//    update's when it is written back: a counter the game's shaders count up and its command stream sets to 0 again, twice in one recording;
//  - the end of every submission, the driver's own (radv_ps5_completion_words, 0x30c): it is what makes the GPU's results the CPU's.
// 2, the console's default and Oberon's: a barrier with nothing drawn, cleared or copied since the last one (one compute pass after another) leaves
// the colour and depth caches alone too, which that one left clean. 1: L2 alone. 0: every barrier as the renderer says it, as before.
// 3, not in Oberon's: 2, and a buffer's copy or fill needs no L2 written back either. This driver makes them through L2: small ones by the command
// processor with DST_ADDR_USING_L2 (radv_cp_dma.c, cp_dma_use_L2), the rest by compute.
#pragma once
#include <atomic>
#include <cstdint>

#include <vulkan/vulkan_core.h>

namespace mkwvk::barrier_lean {

/// A command buffer's note: what was recorded into it since its last whole barrier (every stage's every write)
constexpr uint64_t kBeside = 1ull << 59;    // memory written, or maybe written, past L2: by an update, a marker, a query, an image's copy, the CPU
constexpr uint64_t kCopied = 1ull << 60;    // a buffer copied into or filled
constexpr uint64_t kMemory = kBeside | kCopied;   // the next one writes L2 back and drops it (kCopied: not with 3)
constexpr uint64_t kTargets = 1ull << 61;   // colour or depth written: the next one flushes their caches
constexpr uint64_t kInPass = 1ull << 62;    // between vkCmdBeginRendering and vkCmdEndRendering: what is drawn is not noted, so kTargets stays
constexpr uint64_t kLean = 1ull << 63;      // its last whole barrier left L2 alone: it may hold what memory does not have yet
constexpr uint64_t kUnknown = kMemory | kTargets;   // a new one's, and one's not noted
constexpr int kMost = 3;                    // (RX_VK_BARRIER_LEAN's highest)
constexpr uint64_t drops(int mode) { return mode >= 3 ? kBeside : kMemory; }

/// The notes, by command buffer. One thread at a time records into a command buffer, and hands it on under a lock, so an entry's reads and writes
/// are in order; two that share a place push each other out, and one not found counts as new. No thread_local: the console pays a call for each
class Notes {
public:
    static constexpr uint32_t kPlaces = 64;
    uint64_t of(VkCommandBuffer cmd) const {
        const uint64_t v = place(cmd).load(std::memory_order_relaxed);
        return (v & kHandle) == handle(cmd) ? v & ~kHandle : kUnknown;
    }
    void set(VkCommandBuffer cmd, uint64_t flags) { place(cmd).store(handle(cmd) | flags, std::memory_order_relaxed); }
    void add(VkCommandBuffer cmd, uint64_t flags) {
        const uint64_t now = of(cmd);
        if ((now & flags) != flags) set(cmd, now | flags);
    }
    void pass(VkCommandBuffer cmd, bool begins) { set(cmd, begins ? of(cmd) | kTargets | kInPass : (of(cmd) | kTargets) & ~kInPass); }
    /// A new recording: whatever the handle held
    void fresh(VkCommandBuffer cmd) { set(cmd, kUnknown); }
    /// Work recorded by a library, which nothing here sees: into which command buffer is not known
    void library() {
        for (std::atomic<uint64_t>& p : places) p.fetch_or(kUnknown, std::memory_order_relaxed);
    }

private:
    static constexpr uint64_t kHandle = (1ull << 59) - 1;
    static uint64_t handle(VkCommandBuffer cmd) { return (uint64_t)(uintptr_t)cmd & kHandle; }
    static uint32_t at(VkCommandBuffer cmd) { return (uint32_t)((handle(cmd) * 0x9E3779B97F4A7C15ull) >> 58); }
    const std::atomic<uint64_t>& place(VkCommandBuffer cmd) const { return places[at(cmd)]; }
    std::atomic<uint64_t>& place(VkCommandBuffer cmd) { return places[at(cmd)]; }
    std::atomic<uint64_t> places[kPlaces]{};
};
static_assert(Notes::kPlaces == 1u << (64 - 58));

constexpr VkAccessFlags2 kShaderWrites = VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
constexpr VkAccessFlags2 kTargetReads = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
/// VK_ACCESS_2_MEMORY_READ_BIT without the colour and depth caches' part
constexpr VkAccessFlags2 kReadsButTargets = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT |
                                            VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_UNIFORM_READ_BIT |
                                            VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT;

struct Masks {
    VkAccessFlags2 src, dst;
    bool changed;
};

inline bool whole(VkPipelineStageFlags2 src_stages, VkAccessFlags2 src) {
    return (src_stages & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) && (src & VK_ACCESS_2_MEMORY_WRITE_BIT);
}

/// A memory (or buffer) barrier's access masks as this driver should be given them, now: the command buffer's note
inline Masks masks(VkAccessFlags2 src, VkPipelineStageFlags2 dst_stages, VkAccessFlags2 dst, int mode, uint64_t now) {
    const Masks as_is{src, dst, false};
    if (!mode || !src || (now & drops(mode))) return as_is;
    if ((dst_stages & VK_PIPELINE_STAGE_2_HOST_BIT) || (dst & (VK_ACCESS_2_HOST_READ_BIT | VK_ACCESS_2_HOST_WRITE_BIT))) return as_is;
    if (src & ~(kShaderWrites | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT))
        return as_is;   // (a copy's, the host's: said on purpose)
    Masks m{VK_ACCESS_2_NONE, dst, true};
    if (mode >= 2 && !(now & kTargets)) {   // (nothing of theirs since they were last flushed)
        if (dst & VK_ACCESS_2_MEMORY_READ_BIT) m.dst = (dst & ~(VkAccessFlags2)VK_ACCESS_2_MEMORY_READ_BIT) | kReadsButTargets;
        m.dst &= ~kTargetReads;
        return m;
    }
    // (the source's half of their flush, which goes with its access: asked for from the destination's side)
    if (src & (VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)) m.dst |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
    if (src & (VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)) m.dst |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    return m;
}

/// A dependency with its masks made lean, on the caller's stack
struct Lean {
    static constexpr uint32_t kMost = 4;
    VkDependencyInfo info;
    VkMemoryBarrier2 mem[kMost];
    VkBufferMemoryBarrier2 buf[kMost];
    uint64_t after = kUnknown;   // (the command buffer's note once it is recorded)
    bool changed = false, targets_left = false;   // (L2 left alone; the colour and depth caches too)
};

/// The dependency to record, now being its command buffer's note: d itself, or l made from it; l.after says what is noted then
inline const VkDependencyInfo* lean(const VkDependencyInfo* d, int mode, uint64_t now, Lean& l) {
    bool settles = false, meta = false;
    for (uint32_t i = 0; i < d->memoryBarrierCount; i++)
        settles |= whole(d->pMemoryBarriers[i].srcStageMask, d->pMemoryBarriers[i].srcAccessMask);
    // (a change of layout may have the driver clear or expand an image's metadata, with draws or dispatches of its own)
    for (uint32_t i = 0; i < d->imageMemoryBarrierCount; i++) meta |= d->pImageMemoryBarriers[i].oldLayout != d->pImageMemoryBarriers[i].newLayout;
    const uint32_t nm = d->memoryBarrierCount, nb = d->bufferMemoryBarrierCount;
    l.changed = l.targets_left = false;
    if (mode && nm + nb && nm <= Lean::kMost && nb <= Lean::kMost && !d->pNext) {
        l.info = *d;
        for (uint32_t i = 0; i < nm; i++) {
            VkMemoryBarrier2& b = l.mem[i] = d->pMemoryBarriers[i];
            const Masks m = masks(b.srcAccessMask, b.dstStageMask, b.dstAccessMask, mode, now);
            b.srcAccessMask = m.src, b.dstAccessMask = m.dst, l.changed |= m.changed;
        }
        for (uint32_t i = 0; i < nb; i++) {
            VkBufferMemoryBarrier2& b = l.buf[i] = d->pBufferMemoryBarriers[i];
            const Masks m = masks(b.srcAccessMask, b.dstStageMask, b.dstAccessMask, mode, now);
            b.srcAccessMask = m.src, b.dstAccessMask = m.dst, l.changed |= m.changed;
        }
        l.info.pMemoryBarriers = l.mem, l.info.pBufferMemoryBarriers = l.buf;
        l.targets_left = l.changed && mode >= 2 && !(now & kTargets);
    }
    l.after = settles ? (now & kInPass) | (now & kInPass ? kTargets : 0) | (l.changed ? kLean : 0) : now;
    if (meta) l.after |= kTargets;
    return l.changed ? &l.info : d;
}

inline Notes notes;
/// The switch, read at each recording's start (vk_texture.cpp barrier_lean_begin_recording): HOS_AB may set it. able: it can be on in this run, so
/// the notes are taken, with the mode at 0 too
inline std::atomic<int> mode{0};
inline std::atomic<bool> able{false};
/// (counts: the barriers recorded, those that left L2 alone, those of them that left the colour and depth caches alone too; and of those that did not
/// leave L2 alone: for a buffer's copy or fill and nothing else, for what is noted beside L2, and for what they name themselves)
inline std::atomic<int64_t> st_all{0}, st_l2_left{0}, st_targets_left{0}, st_for_copies{0}, st_for_beside{0}, st_own_words{0};
inline void count(const Lean& l, int mode, uint64_t now) {
    st_all.fetch_add(1, std::memory_order_relaxed);
    if (l.changed) st_l2_left.fetch_add(1, std::memory_order_relaxed);
    else if (mode) (now & kBeside ? st_for_beside : now & drops(mode) ? st_for_copies : st_own_words).fetch_add(1, std::memory_order_relaxed);
    if (l.targets_left) st_targets_left.fetch_add(1, std::memory_order_relaxed);
}

} // namespace mkwvk::barrier_lean
