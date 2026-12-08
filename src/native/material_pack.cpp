// The material pack's files and keys (material_maps.hpp), apart from the GPU so they can be tested offline
// (tests/material-maps-test.cpp).
#include "material_maps.hpp"
#include <algorithm>
#include <cstring>
#include <cwchar>

namespace xi12::native {
namespace {
uint32_t u32(const std::vector<uint8_t> &b, size_t at) {
    uint32_t v;
    std::memcpy(&v, b.data() + at, 4);
    return v;
}
constexpr uint32_t fourcc(char a, char b, char c, char d) {
    return uint32_t(uint8_t(a)) | uint32_t(uint8_t(b)) << 8 | uint32_t(uint8_t(c)) << 16 | uint32_t(uint8_t(d)) << 24;
}
} // namespace

bool material_key(uint32_t format, const uint8_t *blocks, size_t bytes, uint32_t width, uint32_t height, uint64_t &key) {
    const bool dxt1 = format == fourcc('D', 'X', 'T', '1'), dxt3 = format == fourcc('D', 'X', 'T', '3');
    const size_t need = size_t((width + 3) / 4) * ((height + 3) / 4) * (dxt1 ? 8 : 16);
    if (!(dxt1 || dxt3) || !blocks || !width || !height || bytes < need)
        return false;
    constexpr uint64_t prime = 0x100000001B3ull;
    uint64_t h = 0xCBF29CE484222325ull;
    const auto mix = [&](uint64_t v) { h = (h ^ v) * prime; };
    mix(uint64_t(width) << 32 | height);
    mix(dxt3 ? 2 : 1);
    for (size_t at = 0; at < need; at += 8) {   // (whole words: DXT blocks are 8 or 16 bytes)
        uint8_t w[8];
        std::memcpy(w, blocks + at, 8);
        if (dxt3 && at % 16 == 0)   // a block's alpha half: each 4-bit value doubled, at most 15
            for (uint8_t &b : w)
                b = uint8_t((std::min)((b & 15) * 2, 15) | (std::min)((b >> 4) * 2, 15) << 4);
        uint64_t v;
        std::memcpy(&v, w, 8);
        mix(v);
    }
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;   // splitmix64's finish: FNV over whole words mixes the high bits poorly
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
    key = h ^ (h >> 31);
    return true;
}

bool MaterialIndex::read(const std::vector<uint8_t> &b, const char *magic) {
    content.clear();
    map.clear();
    if (b.size() < 8 || std::memcmp(b.data(), magic, 4))
        return false;
    const size_t n = u32(b, 4);
    if (n > (b.size() - 8) / 16)
        return false;
    content.resize(n);
    map.resize(n);
    for (size_t i = 0; i < n; ++i) {
        std::memcpy(&content[i], b.data() + 8 + i * 16, 8);
        std::memcpy(&map[i], b.data() + 16 + i * 16, 8);
        if (i && content[i] <= content[i - 1]) {   // a search needs them sorted
            content.clear();
            map.clear();
            return false;
        }
    }
    return !content.empty();
}

// Model-specific entries extend the texture identity with a separator and the model's 16 display bytes.
bool MaterialIndex::find_surface(uint64_t identity, const char (&model)[17], uint64_t &kind) const {
    if (model[0]) {
        constexpr uint64_t prime = 0x100000001B3ull;
        uint64_t piece = (identity ^ 0xffu) * prime;
        for (size_t i = 0; i < 16; ++i)
            piece = (piece ^ uint8_t(model[i])) * prime;
        if (find(piece, kind)) return true;
    }
    return find(identity, kind);
}

bool MaterialIndex::find(uint64_t key, uint64_t &out) const {
    const auto at = std::lower_bound(content.begin(), content.end(), key);
    if (at == content.end() || *at != key)
        return false;
    out = map[size_t(at - content.begin())];
    return true;
}

bool MaterialFile::read(const std::vector<uint8_t> &b) {
    if (b.size() < 20 || std::memcmp(b.data(), "VMAT", 4) || u32(b, 4) != 1)
        return false;
    width = u32(b, 8), height = u32(b, 12), levels = u32(b, 16);
    // (16384 a side at most, Direct3D 12's own limit: 65536 x 65536 makes a level's size wrap to 0 in the 32-bit game.)
    if (!levels || levels > 16 || width % 4 || height % 4 || !width || !height || width > 16384 || height > 16384 ||
        (width >> (levels - 1)) < 4 || (height >> (levels - 1)) < 4)
        return false;
    chain = 0;
    for (uint32_t l = 0; l < levels; ++l)
        chain += level_bytes(width >> l, height >> l);
    if (b.size() < 20 + 2 * chain)
        return false;
    normal = b.data() + 20;
    rough_metal = normal + chain;
    return true;
}

std::wstring material_path(const std::wstring &dir, uint64_t key) {
    wchar_t k[17];
    swprintf(k, 17, L"%016llx", static_cast<unsigned long long>(key));
    return dir + L"\\maps\\" + std::wstring(k, 2) + L"\\" + k + L".vmat";
}
} // namespace xi12::native
