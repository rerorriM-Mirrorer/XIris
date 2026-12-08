// The game's 2D art filtering (src/native/screen_art.hpp), offline: art the game shrinks with linear filtering gets 16x,
// art it shrinks point by point and every draw that is not art keep the game's filter (issue 79).
#include "screen_art.hpp"
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace {
D3D12_SAMPLER_DESC sampler(D3D12_FILTER_TYPE min, D3D12_FILTER_TYPE mag, D3D12_FILTER_TYPE mip) {
    D3D12_SAMPLER_DESC s{};
    s.Filter = D3D12_ENCODE_BASIC_FILTER(min, mag, mip, D3D12_FILTER_REDUCTION_TYPE_STANDARD);
    s.MaxAnisotropy = 1;
    return s;
}
} // namespace

int main() {
    const auto P = D3D12_FILTER_TYPE_POINT, L = D3D12_FILTER_TYPE_LINEAR;
    // The game's font sheet: shrunk linear, enlarged point, no mips (the log of issue 79's test build).
    auto font = sampler(L, P, P);
    smooth_screen_art(font, true);
    CHECK(font.Filter == D3D12_FILTER_ANISOTROPIC && font.MaxAnisotropy == 16);
    auto logo = sampler(L, L, P);
    smooth_screen_art(logo, true);
    CHECK(logo.Filter == D3D12_FILTER_ANISOTROPIC && logo.MaxAnisotropy == 16);
    // Shrunk point by point: the game's choice stays.
    for (auto mag : {P, L}) {
        auto pixel = sampler(P, mag, P);
        const auto before = pixel.Filter;
        smooth_screen_art(pixel, true);
        CHECK(pixel.Filter == before && pixel.MaxAnisotropy == 1);
    }
    // Not art (a world draw, a copy of one of the game's pictures): untouched.
    auto copy = sampler(L, L, P);
    smooth_screen_art(copy, false);
    CHECK(copy.Filter == D3D12_ENCODE_BASIC_FILTER(L, L, P, D3D12_FILTER_REDUCTION_TYPE_STANDARD) && copy.MaxAnisotropy == 1);
    std::printf("screen art: %u checks passed\n", checks);
    return 0;
}
