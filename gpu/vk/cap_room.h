// (ps5, Grapnel Shot Next, 2026-12-26) The captures' buffers and the console's one memory.
//
// A capture is the copy of the pages the game wrote since its last submit (vk_memory.cpp capture_make). A frame's are 1 to 5 MB. While
// a place loads they are 20 to 256 MB each, several a second, and they were kept like a frame's: 24 of them, up to 768 MB, their
// buffers rounded up to 64, 128 or 192 MB. On a PC that is system memory. On the console it comes out of the memory the game, its
// textures and this program share: on the way to Death Mountain (run of 27b4aad7, 26/12/2026, 2517.9 s) 546 MiB went into them in
// 1.2 s, and the next, of 128 MiB, met the title's floor, where the title ends itself. In the house at Kakariko (2256.8 s) they left
// no room for a render target of 9 MB.
//
// So, where the free memory is known (vk_vma.cpp direct_free; the console, and a test that says what is free):
//   - a buffer is as large as its capture, in steps of 4 MB: the spares end at 32 MB there, so a larger one never meets a second capture;
//   - a capture of 16 MB and more, a buffer with memory of its own, gets one only while the line stays free after it. Without one its
//     pages are read at the replay, what a capture over 256 MB always did: a load's are written once and stay as they are;
//   - with less than twice the line free, the large ones go as soon as the chip is past their last use, not 24 submits later.
// The line: RX_VK_CAP_FREE_MB=<MiB> (0: none of this, as before), else 320 MiB over the title's floor.
#pragma once

#include <cstdint>

namespace mkwvk::cap_room {

inline constexpr uint64_t kOwn = 16ull << 20;       // (from here on a capture's buffer has a memory object of its own: cap_buf_get)
inline constexpr uint64_t kOver = 320ull << 20;     // (over the title's floor: the next pictures' targets, and the game's own growth meanwhile)
inline constexpr uint64_t kStep = 4ull << 20;

/// The buffer for a capture of `need` bytes, of 16 MB and up
inline uint64_t size_of(uint64_t need) { return (need + kStep - 1) & ~(kStep - 1); }

/// A new buffer of `size` bytes may be made with `free` left now (< 0: not known) and `line` to stay free (0: no such rule)
inline bool may_make(int64_t free, uint64_t size, uint64_t line) {
    return free < 0 || !line || size < kOwn || (uint64_t)free >= size + line;
}

/// A kept capture of `size` bytes goes now, its work done, however few came after it
inline bool goes_early(int64_t free, uint64_t size, uint64_t line) {
    return free >= 0 && line && size >= kOwn && (uint64_t)free < 2 * line;
}

} // namespace mkwvk::cap_room
