// The scene ring's packing of a model (src/native/rt_pack.cpp), offline: offsets, pose blocks, records, texture dedupe,
// the two no-texture rules, the refusals and a texture's kept colour. No game, no GPU.
#include "rt_pack.hpp"
#include "native.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <new>
using namespace xi12::native;
namespace rt = xi12::rt;
namespace xi12 { void log(const char *, ...) {} }   // the renderer's log, not needed here
unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace {
// A square of side `size` in the xy plane, uv 0..1 over it, two triangles; `poses` copies of its positions, pose k moved
// up by k.
ScenerySurface square(float size, unsigned poses = 0, uint32_t color = 0xFFFFFFFF) {
    ScenerySurface s;
    const float c[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (unsigned i = 0; i < 4; ++i) {
        SceneryVertex v{};
        v.position = {c[i][0] * size, c[i][1] * size, 0};
        v.normal = {0, 0, 1};
        v.color = color + i;   // each vertex its own, to check the copy
        v.uv = {c[i][0], c[i][1]};
        s.vertices.push_back(v);
    }
    s.indices = {0, 1, 2, 0, 2, 3};
    for (unsigned k = 0; k < poses; ++k) {
        auto &p = s.poses.emplace_back();
        for (const auto &v : s.vertices)
            p.push_back({v.position.x, v.position.y + float(k), v.position.z});
    }
    return s;
}
template <class T> T at(const RtShape &shape, size_t offset) {
    T value;
    std::memcpy(&value, shape.bytes.data() + offset, sizeof value);
    return value;
}
bool same(const RtShape &shape, size_t offset, const void *data, size_t bytes) {
    return offset + bytes <= shape.bytes.size() && !std::memcmp(shape.bytes.data() + offset, data, bytes);
}
bool close_to(float a, float b) { return std::fabs(a - b) <= 1e-4f * (std::max)(1.f, std::fabs(b)); }
} // namespace

int main() {
    const int image_a = 0, image_b = 0;   // two game images: their addresses are their identities
    RtShape shape;
    // An opaque model: blended and empty parts left out; vertices then indices, packed in order; no records, no textures.
    {
        std::vector<ScenerySurface> s{square(1), square(1), ScenerySurface{}, square(2)};
        s[0].two_sided = true;
        s[1].blend = true;
        s[3].bump = true;   // a bump part without a texture stays in an opaque shape
        std::vector<RtTexture> t(s.size());
        CHECK(!pack_rt_shape(s, t.data(), 0, 1, false, shape));
        CHECK(shape.geometry.size() == 2 && shape.texture_surface.empty());
        const size_t part = 4 * 48 + 6 * 4;
        CHECK(shape.bytes.size() == 2 * part);
        const auto &g = shape.geometry;
        CHECK(g[0].vertex_offset == 0 && g[0].vertex_count == 4 && g[0].vertex_stride == 48 && g[0].index_offset == 192 &&
              g[0].index_count == 6 && g[0].flags == 1 && g[0].pose_offset == 0 && g[0].texture == rt::no_texture &&
              g[0].texture_format == 0);
        CHECK(g[1].vertex_offset == part && g[1].index_offset == part + 192 && g[1].flags == 0 && g[1].pose_offset == 0);
        CHECK(same(shape, 0, s[0].vertices.data(), 192) && same(shape, 192, s[0].indices.data(), 24));
        CHECK(same(shape, part, s[3].vertices.data(), 192) && same(shape, part + 192, s[3].indices.data(), 24));
        CHECK(at<uint32_t>(shape, 24) == 0xFFFFFFFF && at<float>(shape, 48 + 28) == 1.f);   // colour at +24, uv at +28
        // the bounds: a sphere round both squares (the side-2 one reaches 2, 2)
        CHECK(close_to(shape.bounds[0], 1) && close_to(shape.bounds[1], 1) && close_to(shape.bounds[2], 0) &&
              close_to(shape.bounds[3], std::sqrt(2.f)));
    }
    // Poses: the vertices and indices once, then every pose asked for (pose k at pose_offset + k x vertices x 12); a still
    // part in the same shape has none.
    {
        std::vector<ScenerySurface> s{square(1, 3), square(1)};
        std::vector<RtTexture> t(s.size());
        CHECK(!pack_rt_shape(s, t.data(), 0, 3, false, shape));
        CHECK(shape.geometry.size() == 2);
        const auto &g = shape.geometry;
        CHECK(g[0].vertex_offset == 0 && g[0].index_offset == 192 && g[0].pose_offset == 216);
        for (unsigned k = 0; k < 3; ++k)
            CHECK(same(shape, g[0].pose_offset + k * g[0].vertex_count * 12, s[0].poses[k].data(), 48));
        CHECK(g[1].vertex_offset == 216 + 3 * 48 && g[1].pose_offset == 0);
        CHECK(shape.bytes.size() == 2 * (192 + 24) + 3 * 48);
        CHECK(same(shape, 192, s[0].indices.data(), 24));
        CHECK(same(shape, 0, s[0].vertices.data(), 192));   // the attribute stream keeps the vertices' own positions
        // the bounds take in every pose sent (pose 2 lifted by 2)
        CHECK(close_to(shape.bounds[0], 0.5f) && close_to(shape.bounds[1], 1.5f) && close_to(shape.bounds[3], std::sqrt(2.5f)));
        // M4: the one pose it wants, as a single block.
        CHECK(!pack_rt_shape(s, t.data(), 2, 1, false, shape));
        CHECK(shape.geometry[0].pose_offset == 216 && same(shape, 216, s[0].poses[2].data(), 48));
        CHECK(shape.bytes.size() == 2 * (192 + 24) + 48);
        // Refused: poses outside the part's, a pose of another size, no pose at all.
        CHECK(pack_rt_shape(s, t.data(), 1, 3, false, shape) != nullptr);
        CHECK(pack_rt_shape(s, t.data(), 3, 1, false, shape) != nullptr);
        CHECK(pack_rt_shape(s, t.data(), 0, 0, false, shape) != nullptr);
        s[0].poses[1].pop_back();
        CHECK(pack_rt_shape(s, t.data(), 0, 3, false, shape) != nullptr);
        CHECK(!pack_rt_shape(s, t.data(), 2, 1, false, shape));   // that pose is not asked for
    }
    // An alpha-tested model: records first; each image copied once; a bump part without a texture left out; a plain one
    // without a texture samples none.
    {
        std::vector<ScenerySurface> s{square(1), square(2), square(1), square(1), square(1, 2), ScenerySurface{}};
        s[1].bump = true;   // textured bump: kept
        s[3].bump = true;   // bump without a texture: left out
        std::vector<RtTexture> t(s.size());
        t[0] = {&image_a, 64, 64, 28, 0x1688};
        t[1] = {&image_a, 64, 64, 28, 0x1688};   // the same image as part 0
        t[4] = {&image_b, 64, 32, 71, 0x1688};
        CHECK(!pack_rt_shape(s, t.data(), 0, 2, true, shape));
        const auto &g = shape.geometry;
        CHECK(g.size() == 4);   // parts 0, 1, 2 and 4
        CHECK(shape.texture_surface.size() == 2 && shape.texture_surface[0] == 0 && shape.texture_surface[1] == 4);
        CHECK(g[0].texture == 0 && g[1].texture == 0 && g[2].texture == rt::no_texture && g[3].texture == 1);
        // Each part's colour for bounce light rides in its flags: its texture's average (mid grey until one is given),
        // black for a part without a texture.
        CHECK(g[0].flags == 0x80808000u && g[2].flags == 0 && g[3].flags == 0x80808000u);
        t[4].colour = 0x102030;
        s[4].two_sided = true;
        CHECK(!pack_rt_shape(s, t.data(), 0, 2, true, shape) && shape.geometry[3].flags == 0x10203001u && shape.geometry[0].flags == 0x80808000u);
        CHECK(!pack_rt_shape(s, t.data(), 0, 2, false, shape) && shape.geometry.size() == 5 && shape.geometry[4].flags == 0x10203001u);   // opaque too
        // An opaque shape given its textures' formats (path tracing's mirror ray reads them) sends them as well, each once.
        CHECK(shape.texture_surface.size() == 2 && shape.geometry[0].texture == 0 && shape.geometry[1].texture == 0 &&
              shape.geometry[3].texture == rt::no_texture && shape.geometry[4].texture == 1 && shape.geometry[4].texture_format == 71);
        s[4].two_sided = false;
        t[4].colour = 0x808080;
        CHECK(!pack_rt_shape(s, t.data(), 0, 2, true, shape));   // as before, for the checks below
        CHECK(g[0].texture_format == 28 && g[0].texture_mapping == 0x1688 && g[2].texture_format == 0 && g[3].texture_format == 71);
        const size_t records = 4 * sizeof(rt::Record), part = 192 + 24;
        CHECK(g[0].vertex_offset == records && g[1].vertex_offset == records + part && g[2].vertex_offset == records + 2 * part);
        CHECK(g[3].vertex_offset == records + 3 * part && g[3].pose_offset == g[3].index_offset + 24);
        CHECK(shape.bytes.size() == records + 4 * part + 2 * 48);
        CHECK(same(shape, g[2].vertex_offset, s[2].vertices.data(), 192) && same(shape, g[3].vertex_offset, s[4].vertices.data(), 192));
        for (size_t n = 0; n < g.size(); ++n) {
            const auto r = at<rt::Record>(shape, n * sizeof(rt::Record));
            CHECK(r.vertex_offset == g[n].vertex_offset && r.index_offset == g[n].index_offset && r.vertex_stride == 48 &&
                  r.texture == g[n].texture && !r.reserved[0] && !r.reserved[1] && !r.reserved[2]);
        }
        // Texels per unit of the shape: 64 x 64 over a unit square 64; over a square of side 2, 32; none untextured;
        // 64 x 32 over a unit square sqrt(2048).
        CHECK(close_to(at<rt::Record>(shape, 0).texel_density, 64.f) && close_to(at<rt::Record>(shape, 32).texel_density, 32.f));
        CHECK(at<rt::Record>(shape, 64).texel_density == 0.f && close_to(at<rt::Record>(shape, 96).texel_density, std::sqrt(2048.f)));
        // From pose 0 of the shape: M4 asking for pose 1 alone measures pose 1 (here the same size, moved).
        s[4].poses[1] = {{0, 0, 0}, {2, 0, 0}, {2, 2, 0}, {0, 2, 0}};
        CHECK(!pack_rt_shape(s, t.data(), 1, 1, true, shape));
        CHECK(close_to(at<rt::Record>(shape, 96).texel_density, std::sqrt(2048.f) / 2));
        // Textures not sent (no alpha transport): every part samples none and the textured bump part stays.
        for (auto &texture : t)
            texture.format = 0;
        CHECK(!pack_rt_shape(s, t.data(), 0, 2, true, shape));
        CHECK(shape.geometry.size() == 4 && shape.texture_surface.empty());
        for (size_t n = 0; n < 4; ++n)
            CHECK(shape.geometry[n].texture == rt::no_texture && at<rt::Record>(shape, n * 32).texel_density == 0.f);
        // Only bump parts without a texture: nothing casts.
        std::vector<ScenerySurface> bare{square(1)};
        bare[0].bump = true;
        std::vector<RtTexture> none(1);
        CHECK(pack_rt_shape(bare, none.data(), 0, 1, true, shape) != nullptr && shape.bytes.empty());
        CHECK(!pack_rt_shape(bare, none.data(), 0, 1, false, shape));
    }
    // At most 64 parts; a part left out does not count.
    {
        std::vector<ScenerySurface> s(64, square(1));
        std::vector<RtTexture> t(65);
        CHECK(!pack_rt_shape(s, t.data(), 0, 1, true, shape) && shape.geometry.size() == 64);
        s.push_back(square(1));
        CHECK(pack_rt_shape(s, t.data(), 0, 1, true, shape) != nullptr && shape.geometry.empty());
        s.back().bump = true;
        CHECK(!pack_rt_shape(s, t.data(), 0, 1, true, shape) && shape.geometry.size() == 64);
        CHECK(pack_rt_shape(s, t.data(), 0, 1, false, shape) != nullptr);   // opaque: the bump part counts
    }
    // The largest buffer: refused one byte over (the renderer's limit is 4 GB, offsets being 32-bit).
    {
        std::vector<ScenerySurface> s{square(1, 2), square(1)};
        std::vector<RtTexture> t(s.size());
        const uint64_t size = 32 * 2 + 2 * (192 + 24) + 2 * 48;
        CHECK(!pack_rt_shape(s, t.data(), 0, 2, true, shape, size) && shape.bytes.size() == size);
        CHECK(pack_rt_shape(s, t.data(), 0, 2, true, shape, size - 1) != nullptr && shape.bytes.empty());
    }
    // A texture's average colour, each texel weighed by its alpha.
    {
        const auto fourcc = [](const char *c) { return uint32_t(uint8_t(c[0])) | uint32_t(uint8_t(c[1])) << 8 | uint32_t(uint8_t(c[2])) << 16 | uint32_t(uint8_t(c[3])) << 24; };
        // 32-bit: blue, green, red, alpha in memory. A red and a blue texel, the blue one see-through: red.
        const uint8_t argb[8] = {0, 0, 255, 255, 255, 0, 0, 0};
        CHECK(rt_texture_colour(21, argb, 8, 2, 1, true) == 0xFF0000);
        CHECK(rt_texture_colour(21, argb, 8, 2, 1, false) == 0x800080);   // a solid surface: its alpha is not read
        CHECK(rt_texture_colour(22, argb, 8, 2, 1, true) == 0x800080);    // a format without alpha: both count
        const uint8_t clear[8] = {9, 9, 9, 0, 9, 9, 9, 0};
        CHECK(rt_texture_colour(21, clear, 8, 2, 1, true) == 0x090909 && rt_texture_colour(21, clear, 8, 2, 1, false) == 0x090909);   // an empty alpha: every texel alike
        CHECK(rt_texture_colour(21, argb, 7, 2, 1, true) == 0x808080);    // too few bytes: mid grey
        CHECK(rt_texture_colour(999, argb, 8, 2, 1, true) == 0x808080 && rt_texture_colour(21, nullptr, 8, 2, 1, true) == 0x808080);
        const uint8_t r565[4] = {0x00, 0xF8, 0x1F, 0x00};           // red, blue
        CHECK(rt_texture_colour(23, r565, 4, 2, 1, true) == 0x800080);
        const uint8_t a4444[4] = {0x0F, 0xF0, 0xF0, 0x00};          // blue at full alpha; green see-through
        CHECK(rt_texture_colour(26, a4444, 4, 2, 1, true) == 0x0000FF && rt_texture_colour(26, a4444, 4, 2, 1, false) == 0x008080);
        // DXT1, one block: white and black ends, every texel the first: white; every texel the second: black.
        const uint8_t white[8] = {0xFF, 0xFF, 0x00, 0x00, 0, 0, 0, 0}, black[8] = {0xFF, 0xFF, 0x00, 0x00, 0x55, 0x55, 0x55, 0x55};
        CHECK(rt_texture_colour(fourcc("DXT1"), white, 8, 4, 4, true) == 0xFFFFFF && rt_texture_colour(fourcc("DXT1"), black, 8, 4, 4, false) == 0);
        // DXT1 in its three-colour form (first end not above the second): the fourth choice is see-through, so a block of
        // half red and half see-through is red.
        const uint8_t cut[8] = {0x00, 0xF8, 0x00, 0xF8, 0xF0, 0xF0, 0xF0, 0xF0};
        CHECK(rt_texture_colour(fourcc("DXT1"), cut, 8, 4, 4, true) == 0xFF0000 && rt_texture_colour(fourcc("DXT1"), cut, 8, 4, 4, false) == 0x800000);
        // DXT3: its own 4-bit alpha before the colour block; green at half the texels, the others see-through.
        const uint8_t dxt3[16] = {0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0xE0, 0x07, 0xE0, 0x07, 0, 0, 0, 0};
        CHECK(rt_texture_colour(fourcc("DXT3"), dxt3, 16, 4, 4, true) == 0x00FF00 && rt_texture_colour(fourcc("DXT3"), dxt3, 16, 4, 4, false) == 0x00FF00);
        // DXT5: alpha ends 255 and 0, every texel the first: all counts.
        const uint8_t dxt5[16] = {255, 0, 0, 0, 0, 0, 0, 0, 0x1F, 0x00, 0x1F, 0x00, 0, 0, 0, 0};
        CHECK(rt_texture_colour(fourcc("DXT5"), dxt5, 16, 4, 4, true) == 0x0000FF);
        CHECK(rt_texture_colour(fourcc("DXT5"), dxt5, 15, 4, 4, true) == 0x808080);
    }
    {   // A texture's colour kept on it (texture_colour): its smallest level of at least 16 texels a side, kept until its
        // pixels are written; a texture made at a freed one's address has its own (code review finding 13).
        alignas(Image) unsigned char place[sizeof(Image)];
        const auto make = [&](uint32_t read) {   // 64 x 64 in four levels (A8R8G8B8): level 2 (16 x 16) `read`, the others black
            Image *image = new (place) Image;
            image->format = D3DFMT_A8R8G8B8, image->width = image->height = 64, image->levels = 4;
            for (UINT l = 0; l < 4; ++l) {
                const uint32_t colour = l == 2 ? read : 0xFF000000;
                auto &level = image->shadow.emplace_back(size_t(image->level_width(l)) * image->level_height(l) * 4);
                for (size_t i = 0; i < level.size(); i += 4) std::memcpy(level.data() + i, &colour, 4);
            }
            return image;
        };
        Image *first = make(0x80204060);
        CHECK(texture_colour(*first, false, 1) == 0x204060 && texture_colour(*first, true, 1) == 0x204060);
        std::fill(first->shadow[2].begin(), first->shadow[2].end(), uint8_t(0x10));
        CHECK(texture_colour(*first, false, 1) == 0x204060);   // kept: worked out once
        first->colour_known = 0;   // what a write to its pixels does (a lock, a copy, an update, a read back)
        CHECK(texture_colour(*first, false, 1) == 0x101010 && texture_colour(*first, true, 1) == 0x101010);
        first->~Image();
        Image *second = make(0xFFA0C0E0);   // freed, and another made at its address
        CHECK(second == first && texture_colour(*second, false, 1) == 0xA0C0E0);
        second->shadow.resize(2);   // the level read has no CPU copy: the caller's colour, not kept
        second->colour_known = 0;
        CHECK(texture_colour(*second, true, 0x737373) == 0x737373 && !second->colour_known);
        second->~Image();
    }
    std::printf("PASS %u checks\n", checks);
    return 0;
}
