#include "cpu_deform.hpp"
#include <immintrin.h>

namespace xi12::native {
namespace {

__forceinline __m256d row(const float *bone) {
    return _mm256_cvtps_pd(_mm_loadu_ps(bone));
}

__forceinline __m256d term(float coordinate, const float *bone) {
    return _mm256_mul_pd(_mm256_set1_pd(coordinate), row(bone));
}

__forceinline __m256d add(__m256d a, __m256d b) {
    return _mm256_add_pd(a, b);
}

__forceinline void store_xyz(float *out, __m256d value) {
    const auto packed = _mm256_cvtpd_ps(value);
    _mm_storel_pi(reinterpret_cast<__m64 *>(out), packed);
    _mm_store_ss(out + 2, _mm_movehl_ps(packed, packed));
}

__forceinline void skin_one(float *p, float *n, const float *s, const float *a) {
    store_xyz(p, add(add(add(term(s[2], a + 8), term(s[1], a + 4)), term(s[0], a)), row(a + 12)));
    store_xyz(n, add(add(term(s[5], a + 8), term(s[4], a + 4)), term(s[3], a)));
}

// Keep the observed x87-53 addition order for each of the four two-bone paths.
template<bool Mirror, bool Duplicate>
__forceinline void skin_two(float *p, float *n, const float *s, const float *a, const float *b) {
    const auto ax = term(s[0], a), ay = term(s[2], a + 4), az = term(s[4], a + 8), at = term(s[6], a + 12);
    const auto bx = term(s[1], b), by = term(s[3], b + 4), bz = term(s[5], b + 8), bt = term(s[7], b + 12);
    if constexpr (!Mirror && !Duplicate)
        store_xyz(p, add(add(add(add(at, az), ay), ax), add(add(add(bt, by), bx), bz)));
    else if constexpr (Mirror && !Duplicate)
        store_xyz(p, add(add(add(add(ax, ay), at), az), add(add(add(bx, by), bt), bz)));
    else if constexpr (!Mirror)
        store_xyz(p, add(add(add(add(ax, at), az), ay), add(add(add(bx, bt), bz), by)));
    else
        store_xyz(p, add(add(add(add(ay, ax), at), az), add(add(add(by, bx), bt), bz)));

    const auto anx = term(s[8], a), any = term(s[10], a + 4), anz = term(s[12], a + 8);
    const auto bnx = term(s[9], b), bny = term(s[11], b + 4), bnz = term(s[13], b + 8);
    if constexpr (!Mirror && !Duplicate)
        store_xyz(n, add(add(add(anz, any), anx), add(add(bnz, bny), bnx)));
    else if constexpr (Mirror && !Duplicate)
        store_xyz(n, add(add(add(anx, anz), any), add(add(bnx, bnz), bny)));
    else if constexpr (!Mirror)
        store_xyz(n, add(add(add(anz, any), anx), add(add(bnx, bnz), bny)));
    else
        store_xyz(n, add(add(add(anx, anz), any), add(add(bnz, bny), bnx)));
}

template<bool Mirror>
void write_mirror(float *p, float *n, const float *source, const float *palette,
                  const scene::SkinWork *work, unsigned one, unsigned two, unsigned vertices) {
    const unsigned source_offset = Mirror ? one * 24 + two * 56 : 0;
    unsigned v = 0;
    for (; v < one; ++v, p += 3, n += 3) {
        const auto &w = work[v];
        skin_one(p, n, source + (w[0] - source_offset) / 4, palette + w[1] / 4);
    }
    for (; v < one + two; ++v, p += 3, n += 3) {
        const auto &w = work[v];
        skin_two<Mirror, false>(p, n, source + (w[0] - source_offset) / 4, palette + w[1] / 4, palette + w[2] / 4);
    }
    for (; v < vertices; ++v, p += 3, n += 3) {
        const auto &w = work[v];
        const auto *s = source + (w[0] - source_offset) / 4;
        const auto *a = palette + w[1] / 4;
        if (w[3] == 0)
            skin_one(p, n, s, a);
        else
            skin_two<Mirror, true>(p, n, s, a, palette + w[2] / 4);
    }
}

} // namespace

void write_cpu_skin(float *position, float *normal, const float *source, const float *palette,
                    const scene::SkinWork *work, unsigned one, unsigned two, unsigned vertices,
                    bool mirror) {
    if (mirror)
        write_mirror<true>(position, normal, source, palette, work, one, two, vertices);
    else
        write_mirror<false>(position, normal, source, palette, work, one, two, vertices);
}

} // namespace xi12::native
