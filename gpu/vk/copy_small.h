#pragma once
// Grapnel Shot Next: a copy of a few words without a call of the C library's memcpy. The render thread made 82,000 such calls a frame in Castle Town
// (26 bytes in the middle: a descriptor, a bind of two buffers), each through the import table, and on the PS5 into the system's library. As that
// library does it itself: two copies of a known size, the first bytes and the last, that may overlap; those are single instructions.
#include <cstddef>
#include <cstdint>
#include <cstring>

template <size_t N>
[[gnu::always_inline]] inline void copy_ends(char* to, const char* from, size_t n) {   // (N <= n <= 2 N)
    struct Part { char b[N]; } first, last;
    std::memcpy(&first, from, N), std::memcpy(&last, from + (n - N), N);
    std::memcpy(to, &first, N), std::memcpy(to + (n - N), &last, N);
}
/// memcpy(to, from, n)
[[gnu::always_inline]] inline void copy_small(void* to, const void* from, size_t n) {
    char* const t = static_cast<char*>(to);
    const char* const f = static_cast<const char*>(from);
    if (n >= 16 && n <= 32) return copy_ends<16>(t, f, n);
    if (n >= 8 && n < 16) return copy_ends<8>(t, f, n);
    if (n > 32 && n <= 64) return copy_ends<32>(t, f, n);
    std::memcpy(t, f, n);
}
