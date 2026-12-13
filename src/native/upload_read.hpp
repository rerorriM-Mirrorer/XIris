#pragma once
// Reading back what lies in upload memory (a dynamic buffer's slice): the processor maps it write-combined, so a plain
// read is uncached and goes out to memory on its own. Spell light's reads of effect corners there were most of its time
// (issue 116's profile, ten Fire IV). A streaming load (SSE4.1) takes the whole 64-byte line once and serves the reads
// that follow in it. Each 16-byte load is aligned and holds at least one byte asked for, so it stays within the
// buffer's own page.
#include <cstdint>
#include <cstring>
#include <intrin.h>
#include <smmintrin.h>

namespace xi12::native {

inline bool streaming_loads() {
    static const bool has = [] { int r[4]{}; __cpuid(r, 1); return (r[2] & (1 << 19)) != 0; }();   // (SSE4.1)
    return has;
}

// `size` bytes (at most 16) from `from` in upload memory into `out`; a plain copy without SSE4.1.
inline void upload_read(const uint8_t *from, void *out, unsigned size) {
    if (!streaming_loads()) { std::memcpy(out, from, size); return; }
    alignas(16) uint8_t chunk[32];
    const unsigned skew = unsigned(uintptr_t(from) & 15);
    auto *a = reinterpret_cast<__m128i *>(uintptr_t(from) - skew);
    _mm_store_si128(reinterpret_cast<__m128i *>(chunk), _mm_stream_load_si128(a));
    if (skew + size > 16) _mm_store_si128(reinterpret_cast<__m128i *>(chunk + 16), _mm_stream_load_si128(a + 1));
    std::memcpy(out, chunk + skew, size);
}

// `size` bytes from `from` in upload memory into `out`, in whole 64-byte lines: a line's four streaming loads back to
// back, so each line goes out to memory once and the lines' trips overlap (one read at a time waits for each in turn:
// spell light's and the haze's corner reads were a third of a four-song frame, issue 116). Each line holds a byte asked
// for, so it stays within the buffer's own page.
inline void upload_copy(const uint8_t *from, void *out, size_t size) {
    if (!streaming_loads()) { std::memcpy(out, from, size); return; }
    const uintptr_t first = uintptr_t(from), last = first + size;
    auto *o = static_cast<uint8_t *>(out);
    for (uintptr_t at = first & ~uintptr_t(63); at < last; at += 64) {
        alignas(16) uint8_t line[64];
        auto *a = reinterpret_cast<__m128i *>(at);
        const __m128i x0 = _mm_stream_load_si128(a), x1 = _mm_stream_load_si128(a + 1), x2 = _mm_stream_load_si128(a + 2),
                      x3 = _mm_stream_load_si128(a + 3);
        _mm_store_si128(reinterpret_cast<__m128i *>(line), x0); _mm_store_si128(reinterpret_cast<__m128i *>(line + 16), x1);
        _mm_store_si128(reinterpret_cast<__m128i *>(line + 32), x2); _mm_store_si128(reinterpret_cast<__m128i *>(line + 48), x3);
        const uintptr_t lo = at < first ? first : at, hi = at + 64 > last ? last : at + 64;
        std::memcpy(o + (lo - first), line + (lo - at), size_t(hi - lo));
    }
}

} // namespace xi12::native
