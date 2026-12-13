#pragma once
#include "scene_view_query.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

// The zone's water from above: over each unit square of the world, the level of the water there. Made once a zone from
// the game's own water faces (SceneViewGrid::water), for the scenery's shaders (a texture, scenery_renderer.cpp) and the
// helper's water mirror (each pixel's depth under it, beside its own colour). What lies under the level is under water:
// the shoreline is the ground's own, so a square may reach a unit past the water's edge without showing.
namespace xi12::native {
struct WaterMap {
    static constexpr float kNone = 1e30f;   // no water over this square (+y is down: nothing lies below it)
    int width = 0, height = 0;              // squares
    float origin_x = 0, origin_z = 0;       // the world x and z of square (0, 0)'s corner
    std::vector<float> level;               // row by row
    unsigned faces = 0, levels = 0;         // what it was made from: water faces, and how many different levels
    unsigned taken = 0;                     // squares whose faces gave no level, given the level of the water beside them
    // Where one water runs over another (Bastok Markets' upper canal over the lower): the upper water's level, and the
    // height down to which a point belongs to it (its bed and half a unit), each in 64ths of a unit as a signed 16 bits,
    // low and high (0: one water only). Empty in a zone with none; `stacked` such squares.
    std::vector<uint32_t> upper;
    unsigned stacked = 0;
    std::vector<float> marked;   // the levels its faces gave (0 among them where a face gave none)
    // Near the water (kShore squares round it, the map's margin): the level of the nearest water and how many squares
    // away it is (0 on the water itself; kNone and 255 beyond). Baked Shading keeps the paint by it, fading by height and
    // by distance (scenery_renderer.cpp): a rule that ended with the water's own squares drew a straight line on Valkurm's
    // beach (its wet sand marked, the dry sand beside it at the level) and left Bibiki's cyan bed beside the marking glaring.
    static constexpr int kShore = 16;
    std::vector<float> shore;
    std::vector<uint8_t> shore_far;
    // On the water: how many squares in from the nearest square without water it lies, the eight ways round (1 at the
    // edge, kInside at most; 0 off the water). The mirror comes in over them where the water is shallow (the scenery's
    // shader reads them smoothed): Valkurm's wet sand is marked a tenth under the level, so its mirror started at a sixth
    // of its share along the marking's edge, a line across the beach.
    static constexpr int kInside = 2;
    std::vector<uint8_t> inside;
    bool empty() const { return level.empty(); }
    float at(float x, float z) const {
        const float cx = std::floor(x - origin_x), cz = std::floor(z - origin_z);
        if (level.empty() || cx < 0 || cz < 0 || cx >= float(width) || cz >= float(height)) return kNone;
        return level[size_t(cz) * width + size_t(cx)];
    }
    float at(float x, float y, float z) const {   // the level over a point at height y (as the scenery's shader reads it)
        const float lower = at(x, z);
        if (lower == kNone || upper.empty()) return lower;
        const uint32_t u = upper[size_t(std::floor(z - origin_z)) * width + size_t(std::floor(x - origin_x))];
        return u && y < float(int16_t(u >> 16)) / 64 ? float(int16_t(u & 0xFFFF)) / 64 : lower;
    }
};

// Each face over the squares it covers and those within a unit of it (corners of the square and of the squares
// round it, tried against the face from above). Two levels over one square: the lower water's, so the higher one's bank
// is not taken for its bed; and where the higher one lies more than a unit over it, the higher one's too, for what lies
// no deeper than its bed (`upper`). Nothing where the faces span more than `limit` units either way (not a zone's water).
// A level of 0 is also what an object says when it gives none (Valkurm's outer sea, 3.9 under its level-0 pieces: its
// tint a hard line along the coast; Buburimu's, 20 under them; in Bastok Markets the lower canal's). So each body of
// such squares (joined edge to edge) takes the level of the water it touches, the nearest first: entered where its bed
// lies under that level, and then whole (a square of it that stands over the level is simply not under water). Not a
// body with a shore of its own at 0 (its shallowest bed within a unit or so of 0: Bastok's upper canal beside the
// lower); and a body that touches no water with a level is water at 0 (Windurst's ponds, Port Windurst's sea: the
// paint on their beds darkens at 0).
inline WaterMap water_map_build(const std::vector<SceneViewWater> &faces, int limit = 4096) {
    WaterMap map;
    float low_x = 1e30f, low_z = 1e30f, high_x = -1e30f, high_z = -1e30f;
    for (const auto &f : faces)
        for (const auto *p : {&f.a, &f.b, &f.c}) {
            if (!std::isfinite(p->x) || !std::isfinite(p->z) || !std::isfinite(f.level)) return map;
            low_x = (std::min)(low_x, p->x), high_x = (std::max)(high_x, p->x), low_z = (std::min)(low_z, p->z), high_z = (std::max)(high_z, p->z);
        }
    if (faces.empty()) return map;
    map.origin_x = std::floor(low_x) - 2 - WaterMap::kShore, map.origin_z = std::floor(low_z) - 2 - WaterMap::kShore;
    const float wide = std::ceil(high_x) + 3 + WaterMap::kShore - map.origin_x, deep = std::ceil(high_z) + 3 + WaterMap::kShore - map.origin_z;
    if (!(wide >= 1 && deep >= 1 && wide <= float(limit) && deep <= float(limit))) return map;
    map.width = int(wide), map.height = int(deep);
    map.level.assign(size_t(map.width) * map.height, WaterMap::kNone);
    std::vector<float> seen, unset(map.level.size(), WaterMap::kNone);   // (unset: a level-0 face's shallowest corner)
    std::vector<float> high(map.level.size(), WaterMap::kNone), high_bed(map.level.size(), -WaterMap::kNone);   // the highest water's level and bed
    static constexpr float offsets[5]{-1.f, 0.f, 0.5f, 1.f, 2.f};
    for (const auto &f : faces) {
        const float ax = f.a.x - map.origin_x, az = f.a.z - map.origin_z, bx = f.b.x - map.origin_x, bz = f.b.z - map.origin_z,
                    cx = f.c.x - map.origin_x, cz = f.c.z - map.origin_z;
        const float d = (bz - cz) * (ax - cx) + (cx - bx) * (az - cz);
        if (std::fabs(d) < 1e-9f) continue;   // seen edge on from above
        const auto uv = [&](float x, float z) {
            return std::pair{((bz - cz) * (x - cx) + (cx - bx) * (z - cz)) / d, ((cz - az) * (x - cx) + (ax - cx) * (z - cz)) / d};
        };
        const auto inside = [&](float x, float z) { const auto [u, v] = uv(x, z); return u >= -0.02f && v >= -0.02f && u + v <= 1.02f; };
        const float low_y = (std::min)({f.a.y, f.b.y, f.c.y}), high_y = (std::max)({f.a.y, f.b.y, f.c.y});
        const int x0 = (std::max)(0, int(std::floor((std::min)({ax, bx, cx}))) - 2), x1 = (std::min)(map.width - 1, int(std::floor((std::max)({ax, bx, cx}))) + 1);
        const int z0 = (std::max)(0, int(std::floor((std::min)({az, bz, cz}))) - 2), z1 = (std::min)(map.height - 1, int(std::floor((std::max)({az, bz, cz}))) + 1);
        bool used = false;
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) {
                bool covers = false;
                for (const float dz : offsets)
                    for (const float dx : offsets) covers = covers || inside(float(x) + dx, float(z) + dz);
                if (!covers) continue;
                used = true;
                if (f.level == 0.f) {
                    float &bed = unset[size_t(z) * map.width + x];
                    bed = (std::min)(bed, (std::min)({f.a.y, f.b.y, f.c.y}));
                    continue;
                }
                float &level = map.level[size_t(z) * map.width + x];
                level = level == WaterMap::kNone ? f.level : (std::max)(level, f.level);
                const size_t i = size_t(z) * map.width + x;
                const auto [u, v] = uv(float(x) + 0.5f, float(z) + 0.5f);   // the bed under the square's middle
                const float bed = std::clamp(u * f.a.y + v * f.b.y + (1 - u - v) * f.c.y, low_y, high_y);
                if (f.level < high[i]) high[i] = f.level, high_bed[i] = bed;
                else if (f.level == high[i]) high_bed[i] = (std::max)(high_bed[i], bed);
            }
        if (!used) continue;
        ++map.faces;
        if (std::find(seen.begin(), seen.end(), f.level) == seen.end() && seen.size() < 4096) seen.push_back(f.level);
    }
    map.levels = unsigned(seen.size());
    map.marked = seen;
    // shortcut: levels and beds past 511 units either way keep the lower water alone; widen the packing if one appears.
    for (size_t i = 0; i < map.level.size(); ++i) {
        const float split = high_bed[i] + 0.5f;
        if (map.level[i] == WaterMap::kNone || !(high[i] < map.level[i] - 1) || std::fabs(high[i]) > 511 || std::fabs(split) > 511) continue;
        if (map.upper.empty()) map.upper.assign(map.level.size(), 0);
        map.upper[i] = uint32_t(uint16_t(int16_t(std::lround(high[i] * 64)))) | uint32_t(uint16_t(int16_t(std::lround(split * 64)))) << 16;
        ++map.stacked;
    }
    high.clear(), high.shrink_to_fit(), high_bed.clear(), high_bed.shrink_to_fit();
    // The bodies of squares without a level of their own, and each one's shallowest bed.
    std::vector<uint32_t> body(map.level.size(), UINT32_MAX), front;
    std::vector<uint8_t> own, entered;   // a body: has a shore of its own at 0; has taken a level
    static constexpr int step[4][2]{{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    const auto level_less = [&](size_t i) { return map.level[i] == WaterMap::kNone && unset[i] != WaterMap::kNone; };
    for (size_t first = 0; first < map.level.size(); ++first) {
        if (!level_less(first) || body[first] != UINT32_MAX) continue;
        const uint32_t id = uint32_t(own.size());
        float shallow = WaterMap::kNone;
        front.assign(1, uint32_t(first));
        body[first] = id;
        for (size_t at = 0; at < front.size(); ++at) {
            const uint32_t i = front[at];
            shallow = (std::min)(shallow, unset[i]);
            const int x = int(i % uint32_t(map.width)), z = int(i / uint32_t(map.width));
            for (const auto &s : step) {
                const int nx = x + s[0], nz = z + s[1];
                if (nx < 0 || nz < 0 || nx >= map.width || nz >= map.height) continue;
                const size_t n = size_t(nz) * map.width + nx;
                if (!level_less(n) || body[n] != UINT32_MAX) continue;
                body[n] = id;
                front.push_back(uint32_t(n));
            }
        }
        own.push_back(shallow >= -1.f && shallow <= 1.5f);
        entered.push_back(0);
    }
    // Outward from the water that has a level, a square at a time.
    front.clear();
    for (size_t i = 0; i < map.level.size(); ++i)
        if (map.level[i] != WaterMap::kNone) front.push_back(uint32_t(i));
    for (size_t at = 0; at < front.size(); ++at) {
        const uint32_t i = front[at];
        const int x = int(i % uint32_t(map.width)), z = int(i / uint32_t(map.width));
        for (const auto &s : step) {
            const int nx = x + s[0], nz = z + s[1];
            if (nx < 0 || nz < 0 || nx >= map.width || nz >= map.height) continue;
            const size_t n = size_t(nz) * map.width + nx;
            if (!level_less(n) || own[body[n]]) continue;
            if (!entered[body[n]] && unset[n] < map.level[i] - 0.5f) continue;
            entered[body[n]] = 1;
            map.level[n] = map.level[i];
            ++map.taken;
            front.push_back(uint32_t(n));
        }
    }
    for (size_t i = 0; i < map.level.size(); ++i)
        if (level_less(i)) map.level[i] = 0.f;
    // The shore: outward from every square of water, the eight ways round, kShore squares at most.
    map.shore = map.level;
    map.shore_far.assign(map.level.size(), 255);
    front.clear();
    for (size_t i = 0; i < map.level.size(); ++i)
        if (map.level[i] != WaterMap::kNone) map.shore_far[i] = 0, front.push_back(uint32_t(i));
    for (size_t at = 0; at < front.size(); ++at) {
        const uint32_t i = front[at];
        if (map.shore_far[i] >= WaterMap::kShore) continue;
        const int x = int(i % uint32_t(map.width)), z = int(i / uint32_t(map.width));
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                const int nx = x + dx, nz = z + dz;
                if (nx < 0 || nz < 0 || nx >= map.width || nz >= map.height) continue;
                const size_t n = size_t(nz) * map.width + nx;
                if (map.shore_far[n] != 255) continue;
                map.shore_far[n] = uint8_t(map.shore_far[i] + 1), map.shore[n] = map.shore[i];
                front.push_back(uint32_t(n));
            }
    }
    // Inward: from every square without water into the water, kInside squares at most.
    map.inside.assign(map.level.size(), 0);
    front.clear();
    for (size_t i = 0; i < map.level.size(); ++i)
        if (map.level[i] == WaterMap::kNone) front.push_back(uint32_t(i));
    for (size_t at = 0; at < front.size(); ++at) {
        const uint32_t i = front[at];
        if (map.inside[i] >= WaterMap::kInside) continue;
        const int x = int(i % uint32_t(map.width)), z = int(i / uint32_t(map.width));
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                const int nx = x + dx, nz = z + dz;
                if (nx < 0 || nz < 0 || nx >= map.width || nz >= map.height) continue;
                const size_t n = size_t(nz) * map.width + nx;
                if (map.level[n] == WaterMap::kNone || map.inside[n]) continue;
                map.inside[n] = uint8_t(map.inside[i] + 1);
                front.push_back(uint32_t(n));
            }
    }
    for (size_t i = 0; i < map.level.size(); ++i)   // (water out of reach of any dry square: the most)
        if (map.level[i] != WaterMap::kNone && !map.inside[i]) map.inside[i] = WaterMap::kInside;
    return map;
}

// A square's shore as the scenery's shader reads it off the water: the nearest water's level in 64ths of a unit, low 16
// bits, and how many squares away, high (0: no water near).
// shortcut: a shore level past 511 units either way counts as none near; widen the packing if one appears.
inline uint32_t water_shore_packed(const WaterMap &map, size_t i) {
    if (map.shore.empty() || map.shore_far[i] == 255 || !(std::fabs(map.shore[i]) <= 511)) return 0;
    return uint32_t(uint16_t(int16_t(std::lround(map.shore[i] * 64)))) | uint32_t(map.shore_far[i]) << 16;
}

// The sea the game draws past the water it marks (Kazham's beyond its docks: its sea sheets lie on over a plane of mud at
// the level, dry by the map above): from above, over each square of kCell units, the height of the game's sea sheet
// there (the highest where two lie over it; kNone: none). Made from the boxes on the ground of the sheets' draws, each
// at its own height (Device's effect_sea_note keeps only level sheets of the zone's own placed pictures that lie within
// a unit of a level the zone's water gives). The shaders take a point under it as under water, the mirror whole.
// shortcut: a draw's box, not its triangles; a sheet that is no rectangle covers its box's corners too (only what lies
// under its height there counts as wet). Its own shape if that shows.
struct WaterSheet { float height, x0, z0, x1, z1; };
// Whether a level sheet at `height` is the sea past the marked water: most of its points (x, z) lie where the zone's
// water gives no level within a unit of it. The game's waves along a shore (Valkurm's `nmic`, `nmka`: strips over the
// marked water) are not: their boxes reached over the beach, and its wet sand took the sea's whole mirror.
inline bool water_sheet_past_marked(const WaterMap &map, const float (*points)[2], size_t count, float height) {
    size_t marked = 0;
    for (size_t i = 0; i < count; ++i)
        marked += std::fabs(map.at(points[i][0], points[i][1]) - height) <= 1.f;
    return count && marked * 2 < count;
}
struct WaterSheets {
    static constexpr float kCell = 4;
    int width = 0, height = 0;
    float origin_x = 0, origin_z = 0;
    std::vector<float> level;
    bool empty() const { return level.empty(); }
    float at(float x, float z) const {
        const float cx = std::floor((x - origin_x) / kCell), cz = std::floor((z - origin_z) / kCell);
        if (level.empty() || cx < 0 || cz < 0 || cx >= float(width) || cz >= float(height)) return WaterMap::kNone;
        return level[size_t(cz) * width + size_t(cx)];
    }
};
inline WaterSheets water_sheets_build(const std::vector<WaterSheet> &sheets, int limit = 2048) {
    WaterSheets map;
    float low_x = 1e30f, low_z = 1e30f, high_x = -1e30f, high_z = -1e30f;
    for (const auto &s : sheets) {
        if (!(std::isfinite(s.height) && std::isfinite(s.x0) && std::isfinite(s.z0) && std::isfinite(s.x1) && std::isfinite(s.z1))) return map;
        low_x = (std::min)(low_x, s.x0), low_z = (std::min)(low_z, s.z0), high_x = (std::max)(high_x, s.x1), high_z = (std::max)(high_z, s.z1);
    }
    if (sheets.empty()) return map;
    const float k = WaterSheets::kCell;
    map.origin_x = std::floor(low_x / k) * k, map.origin_z = std::floor(low_z / k) * k;
    const float wide = std::ceil((high_x - map.origin_x) / k) + 1, deep = std::ceil((high_z - map.origin_z) / k) + 1;
    if (!(wide >= 1 && deep >= 1 && wide <= float(limit) && deep <= float(limit))) return map;
    map.width = int(wide), map.height = int(deep);
    map.level.assign(size_t(map.width) * map.height, WaterMap::kNone);
    for (const auto &s : sheets) {
        const int x0 = int(std::floor((s.x0 - map.origin_x) / k)), x1 = (std::min)(map.width - 1, int(std::floor((s.x1 - map.origin_x) / k)));
        const int z0 = int(std::floor((s.z0 - map.origin_z) / k)), z1 = (std::min)(map.height - 1, int(std::floor((s.z1 - map.origin_z) / k)));
        for (int z = (std::max)(z0, 0); z <= z1; ++z)
            for (int x = (std::max)(x0, 0); x <= x1; ++x) {
                float &l = map.level[size_t(z) * map.width + x];
                l = (std::min)(l, s.height);   // (+y is down: the highest)
            }
    }
    return map;
}
}
