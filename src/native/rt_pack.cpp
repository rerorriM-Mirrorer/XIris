#include "rt_pack.hpp"
#include "native.hpp"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace xi12::native {
namespace {
// Texels per unit of the shape over a part (its model space; the placement's scale is the ray's to apply): sqrt(texel
// area / model-space area), the triangles' areas summed. pose: its positions (null: the vertices' own).
float texel_density(const ScenerySurface &s, const std::vector<DirectX::XMFLOAT3> *pose, double texels) {
    const auto position = [&](uint32_t v) -> const DirectX::XMFLOAT3 & { return pose ? (*pose)[v] : s.vertices[v].position; };
    const size_t n = s.vertices.size();
    double uv = 0, world = 0;
    for (size_t i = 0; i + 3 <= s.indices.size(); i += 3) {
        const uint32_t a = s.indices[i], b = s.indices[i + 1], c = s.indices[i + 2];
        if (a >= n || b >= n || c >= n)
            continue;
        const auto &ua = s.vertices[a].uv, &ub = s.vertices[b].uv, &uc = s.vertices[c].uv;
        uv += std::abs(double(ub.x - ua.x) * (uc.y - ua.y) - double(uc.x - ua.x) * (ub.y - ua.y));
        const auto &pa = position(a), &pb = position(b), &pc = position(c);
        const double ex = pb.x - pa.x, ey = pb.y - pa.y, ez = pb.z - pa.z, fx = pc.x - pa.x, fy = pc.y - pa.y, fz = pc.z - pa.z;
        const double x = ey * fz - ez * fy, y = ez * fx - ex * fz, z = ex * fy - ey * fx;
        world += std::sqrt(x * x + y * y + z * z);
    }
    return world > 0 ? float(std::sqrt(uv * texels / world)) : 0.f;   // both sums are twice the areas
}
} // namespace

const char *pack_rt_shape(const std::vector<ScenerySurface> &surfaces, const RtTexture *textures, uint32_t first_pose,
                          uint32_t pose_count, bool alpha, RtShape &out, uint64_t limit) {
    out.bytes.clear();
    out.geometry.clear();
    out.texture_surface.clear();
    if (!pose_count || pose_count > UINT16_MAX)
        return "no pose asked for, or more than the ring carries";
    // The parts and the size first, so nothing is copied for a model that cannot go.
    std::vector<uint32_t> parts;
    uint64_t size = 0;
    for (uint32_t i = 0; i < uint32_t(surfaces.size()); ++i) {
        const ScenerySurface &s = surfaces[i];
        if (s.blend || s.water_sheet || s.vertices.empty() || s.indices.empty() || (alpha && s.bump && !textures[i].image))
            continue;
        if (parts.size() == rt::max_geometry)
            return "more than 64 parts";
        if (!s.poses.empty()) {
            if (s.poses.size() < uint64_t(first_pose) + pose_count)
                return "a part without the poses asked for";
            for (uint32_t k = 0; k < pose_count; ++k)
                if (s.poses[first_pose + k].size() != s.vertices.size())
                    return "a pose of another size than its part";
        }
        size += uint64_t(s.vertices.size()) * sizeof(SceneryVertex) + uint64_t(s.indices.size()) * 4 +
                (s.poses.empty() ? 0 : uint64_t(pose_count) * s.vertices.size() * 12);
        parts.push_back(i);
    }
    if (parts.empty())
        return "nothing that casts";
    if (alpha)
        size += parts.size() * sizeof(rt::Record);
    if (size > limit)
        return "too large for 32-bit offsets";
    out.bytes.resize(size_t(size));
    uint8_t *const base = out.bytes.data();
    size_t at = alpha ? parts.size() * sizeof(rt::Record) : 0;
    const auto put = [&](const void *data, size_t bytes) {
        const auto offset = uint32_t(at);
        std::memcpy(base + at, data, bytes);
        at += bytes;
        return offset;
    };
    std::vector<const void *> images;   // per shape texture
    float lo[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, hi[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    const auto grow = [&](const DirectX::XMFLOAT3 &p) {
        const float v[3] = {p.x, p.y, p.z};
        for (int a = 0; a < 3; ++a)
            lo[a] = (std::min)(lo[a], v[a]), hi[a] = (std::max)(hi[a], v[a]);
    };
    for (size_t n = 0; n < parts.size(); ++n) {
        const ScenerySurface &s = surfaces[parts[n]];
        const RtTexture &t = textures[parts[n]];
        if (s.poses.empty())
            for (const SceneryVertex &v : s.vertices)
                grow(v.position);
        for (uint32_t k = 0; k < pose_count && !s.poses.empty(); ++k)
            for (const DirectX::XMFLOAT3 &p : s.poses[first_pose + k])
                grow(p);
        rt::Geometry g{};
        g.vertex_count = uint32_t(s.vertices.size());
        g.vertex_stride = sizeof(SceneryVertex);
        g.vertex_offset = put(s.vertices.data(), s.vertices.size() * sizeof(SceneryVertex));
        g.index_count = uint32_t(s.indices.size());
        g.index_offset = put(s.indices.data(), s.indices.size() * 4);
        for (uint32_t k = 0; k < pose_count && !s.poses.empty(); ++k) {   // never at 0: the part's vertices come first
            const uint32_t offset = put(s.poses[first_pose + k].data(), s.vertices.size() * 12);
            if (!k)
                g.pose_offset = offset;
        }
        g.flags = (s.two_sided ? 1u : 0u) | (t.image ? t.colour & 0xFFFFFF : 0u) << 8;
        g.texture = rt::no_texture;
        if (t.image && t.format) {   // (an opaque shape's: sent for path tracing's mirror ray alone)
            auto found = std::find(images.begin(), images.end(), t.image);
            if (found == images.end()) {
                out.texture_surface.push_back(parts[n]);
                found = images.insert(images.end(), t.image);
            }
            g.texture = uint32_t(found - images.begin());
            g.texture_format = t.format;
            g.texture_mapping = t.mapping;
        }
        if (alpha) {
            rt::Record r{g.vertex_offset, g.index_offset, g.vertex_stride, g.texture};
            if (g.texture != rt::no_texture)
                r.texel_density = texel_density(s, s.poses.empty() ? nullptr : &s.poses[first_pose], double(t.width) * t.height);
            std::memcpy(base + n * sizeof r, &r, sizeof r);
        }
        out.geometry.push_back(g);
    }
    float r2 = 0;
    for (int a = 0; a < 3; ++a) {
        out.bounds[a] = 0.5f * (lo[a] + hi[a]);
        r2 += 0.25f * (hi[a] - lo[a]) * (hi[a] - lo[a]);
    }
    out.bounds[3] = std::sqrt(r2);
    return nullptr;
}

uint32_t rt_texture_colour(uint32_t format, const uint8_t *pixels, size_t bytes, uint32_t width, uint32_t height, bool cut_out) {
    constexpr uint32_t grey = 0x808080;
    const auto fourcc = [](char a, char b, char c, char d) {
        return uint32_t(uint8_t(a)) | uint32_t(uint8_t(b)) << 8 | uint32_t(uint8_t(c)) << 16 | uint32_t(uint8_t(d)) << 24;
    };
    if (!pixels || !width || !height)
        return grey;
    double sum[3]{}, weight = 0, plain[3]{}, texels = 0;   // weighed by alpha, and every texel alike
    const auto add = [&](double r, double g, double b, double a) {
        sum[0] += r * a, sum[1] += g * a, sum[2] += b * a, weight += a;
        plain[0] += r, plain[1] += g, plain[2] += b, texels += 1;
    };
    const auto five = [](uint32_t v) { return double((v << 3) | (v >> 2)); };
    const auto six = [](uint32_t v) { return double((v << 2) | (v >> 4)); };
    const bool dxt1 = format == fourcc('D', 'X', 'T', '1'),
               dxt3 = format == fourcc('D', 'X', 'T', '2') || format == fourcc('D', 'X', 'T', '3'),
               dxt5 = format == fourcc('D', 'X', 'T', '4') || format == fourcc('D', 'X', 'T', '5');
    if (dxt1 || dxt3 || dxt5) {
        const uint32_t bw = (width + 3) / 4, bh = (height + 3) / 4, block = dxt1 ? 8 : 16;
        if (bytes < size_t(bw) * bh * block)
            return grey;
        const uint32_t step_x = (bw + 31) / 32, step_y = (bh + 31) / 32;
        for (uint32_t y = 0; y < bh; y += step_y)
            for (uint32_t x = 0; x < bw; x += step_x) {
                const uint8_t *b = pixels + (size_t(y) * bw + x) * block, *c = dxt1 ? b : b + 8;
                const uint32_t ends[2] = {uint32_t(c[0] | c[1] << 8), uint32_t(c[2] | c[3] << 8)};
                const uint32_t bits = c[4] | c[5] << 8 | c[6] << 16 | uint32_t(c[7]) << 24;
                double colour[4][3];
                for (int e = 0; e < 2; ++e)
                    colour[e][0] = five(ends[e] >> 11), colour[e][1] = six((ends[e] >> 5) & 63), colour[e][2] = five(ends[e] & 31);
                const bool three = dxt1 && ends[0] <= ends[1];   // three colours and a see-through one
                for (int k = 0; k < 3; ++k) {
                    colour[2][k] = three ? (colour[0][k] + colour[1][k]) / 2 : (2 * colour[0][k] + colour[1][k]) / 3;
                    colour[3][k] = three ? 0 : (colour[0][k] + 2 * colour[1][k]) / 3;
                }
                uint8_t eight[8]{};   // DXT4 and 5: the alpha's two ends and the steps between them
                if (dxt5) {
                    eight[0] = b[0], eight[1] = b[1];
                    for (int k = 1; k < 7; ++k)
                        eight[1 + k] = b[0] > b[1] ? uint8_t(((7 - k) * b[0] + k * b[1]) / 7) :
                                       k < 5 ? uint8_t(((5 - k) * b[0] + k * b[1]) / 5) : k == 5 ? uint8_t(0) : uint8_t(255);
                }
                const uint64_t steps = !dxt5 ? 0 : uint64_t(b[2]) | uint64_t(b[3]) << 8 | uint64_t(b[4]) << 16 | uint64_t(b[5]) << 24 |
                                                   uint64_t(b[6]) << 32 | uint64_t(b[7]) << 40;
                for (int i = 0; i < 16; ++i) {
                    const uint32_t pick = (bits >> (2 * i)) & 3;
                    const double a = dxt1 ? (three && pick == 3 ? 0.0 : 1.0) : dxt3 ? double((b[i / 2] >> (4 * (i & 1))) & 15) / 15 :
                                     double(eight[(steps >> (3 * i)) & 7]) / 255;
                    add(colour[pick][0], colour[pick][1], colour[pick][2], a);
                }
            }
    } else {
        // D3DFMT_A8R8G8B8 21, X8R8G8B8 22, R5G6B5 23, X1R5G5B5 24, A1R5G5B5 25, A4R4G4B4 26, X4R4G4B4 30
        const uint32_t size = format == 21 || format == 22 ? 4 : format == 23 || format == 24 || format == 25 || format == 26 || format == 30 ? 2 : 0;
        if (!size || bytes < size_t(width) * height * size)
            return grey;
        const uint32_t step_x = (width + 31) / 32, step_y = (height + 31) / 32;
        for (uint32_t y = 0; y < height; y += step_y)
            for (uint32_t x = 0; x < width; x += step_x) {
                const uint8_t *p = pixels + (size_t(y) * width + x) * size;
                const uint32_t v = size == 4 ? p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24 : uint32_t(p[0] | p[1] << 8);
                switch (format) {
                case 21: add((v >> 16) & 255, (v >> 8) & 255, v & 255, double(v >> 24) / 255); break;
                case 22: add((v >> 16) & 255, (v >> 8) & 255, v & 255, 1); break;
                case 23: add(five(v >> 11), six((v >> 5) & 63), five(v & 31), 1); break;
                case 24: add(five((v >> 10) & 31), five((v >> 5) & 31), five(v & 31), 1); break;
                case 25: add(five((v >> 10) & 31), five((v >> 5) & 31), five(v & 31), double(v >> 15)); break;
                case 26: add(((v >> 8) & 15) * 17.0, ((v >> 4) & 15) * 17.0, (v & 15) * 17.0, double(v >> 12) / 15); break;
                default: add(((v >> 8) & 15) * 17.0, ((v >> 4) & 15) * 17.0, (v & 15) * 17.0, 1); break;
                }
            }
    }
    if (!(texels > 0))
        return grey;
    const bool weighed = cut_out && weight > 0;
    uint32_t out = 0;
    for (int k = 0; k < 3; ++k)
        out = out << 8 | uint32_t((std::min)(255.0, (std::max)(0.0, (weighed ? sum[k] / weight : plain[k] / texels) + 0.5)));
    return out;
}

uint32_t texture_colour(Image &image, bool cut_out, uint32_t unknown) {
    const uint8_t bit = cut_out ? 2 : 1;
    if (image.colour_known & bit)
        return image.colour[cut_out];
    UINT level = 0;
    while (level + 1 < image.levels && (std::min)(image.level_width(level + 1), image.level_height(level + 1)) >= 16)
        ++level;
    const UINT sub = image.sub(0, level);
    if (sub >= image.shadow.size())
        return unknown;
    image.colour[cut_out] = rt_texture_colour(uint32_t(image.format), image.shadow[sub].data(), image.shadow[sub].size(),
                                              image.level_width(level), image.level_height(level), cut_out);
    image.colour_known |= bit;
    return image.colour[cut_out];
}
} // namespace xi12::native
