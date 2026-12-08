#pragma once
// which of a character draw's lights are its copies of
// the sun (or the moon), so the draw's sun term takes exactly their share. Apart from D3D12 so it can be tested offline
// (tests/sun-bodies-test.cpp); the device's fixed-function path uses it for characters' draws.
//
// A character carries its own copy of the zone light: measured on the local client it points
// exactly the same way and is exactly as bright outdoors (1.0x; some NPCs' moon copies 1.1x; an earlier measurement saw 1.03x-1.3x
// and 0.0006-0.0025 degrees off after the game's smoothing); lamps come first in its set, turned into directional lights
// toward the body, with lamp keys where the lamp registry knows them; a covered area's light points straight down at a
// constant brightness of about 0.61 (Lower Jeuno), which at noon and midnight is the zone light's direction too
// (0.45-0.55 of the noon sun, 0.73 of the midnight moon, 1.7x a dim 0.35 sun); a room's light can sit close (Ghebi's 28
// degrees off); some characters carry the sun twice. So: every directional light without a lamp key, within
// kSunAngleDegrees of this frame's zone light and between kSunShare and kSunShareMax of its brightness, is a sun copy;
// none while the zone light is black. A covered character is left as the game shaded it. A character's own test
// (SunCopyTest::Body) asks the brightness only of a light straight down, where the covered light is the one to tell
// apart: at dusk the characters' moon copies sat at 0.89 to 0.91 of the zone light (bump mapping on or off, Ashita or
// Windower), on the band's edge, and every character switched between our moon and the game's light from one frame to
// the next (KraturLabs/XIris#54).
//
// Lamp keys exist only where the lamp registry watches bodies (the eyes, M3/M4, the inspection build's
// native.scene_light_keys); in flat play a lamp has none, and only its direction and brightness keep it out. The
// brightnesses are compared after the game's tint, as the zone light comes (Device::sun_body_material_copies); our
// bodies' before each pass's gain, the game's own draws' after it. Known limit (tests/sun-bodies-test.cpp): under a
// moon dimmer than about 0.68 straight overhead, a covered 0.61 light falls inside the share and counts as a copy.
//
// (the same design, section 3): characters cast. The pure parts of it are here too: a body's triangle list for the
// helper's structure (sun_body_triangles), what its fade casts (sun_body_fade), the pool's blocks (SunBodyBlocks) and
// its records (SunBodyLedger: which bodies cast, nearest first, what is copied or made for each, what the pool's room
// goes to); the choice of the nearest bodies is sun_casters.hpp's keep_sun_casters. The GPU side (the pool, the
// uploads, the copies) is sun_body_pool.cpp.
#include "sun_casters.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace xi12::native {
// From the L4 probe: copies matched exactly in direction and at 1.0-1.1x in brightness.
constexpr double kSunAngleDegrees = 1.0;   // the most a copy's direction is off the zone light's
constexpr double kSunShare = 0.9;          // the least a copy's brightness is, as a share of the zone light's
constexpr double kSunShareMax = 1.4;       // the most (an earlier measurement saw up to 1.3x; a covered light under a dim sun is 1.7x)
constexpr double kSunZoneFloor = 0.01;     // a zone light dimmer than this has no copies (no sun or moon to trace)
// With our own light on everything (`loose`): any directional light this near the zone light's direction is its copy,
// whatever its brightness: a copy whose brightness ratio drifts past the limits as the moon comes up, or one a frame
// behind the zone light, must not flip between "traced" and "left as the game lit it, ours added on top".
constexpr double kSunLooseDegrees = 20.0;

struct SunBodyLight {
    bool directional = false;
    float diffuse[3]{};     // red, green, blue
    float direction[3]{};   // the way the light travels (D3D's convention), any length
    uint32_t lamp_key = 0;  // the lamp it came from (0: none, or not known)
};

// A light's brightness: its brightest channel.
inline double sun_body_brightness(const float (&diffuse)[3]) {
    return std::fmax(double(diffuse[0]), std::fmax(double(diffuse[1]), double(diffuse[2])));
}

// How a copy is told. Strict (the game's daylight layers, compared in the view's space): within kSunAngleDegrees and
// between kSunShare and kSunShareMax of the zone light's brightness. Body (a character, in the world's space): within
// kSunAngleDegrees at any brightness that is not black; a light straight down (within kSunAngleDegrees of +y) needs the
// band too. Loose (our own light on everything): within kSunLooseDegrees at any brightness that is not black.
enum class SunCopyTest { Strict, Body, Loose };

// Bit i is set when lights[i] is a copy of `zone` (the first 32 lights; a draw has at most 8).
inline uint32_t sun_body_copies(const SunBodyLight *lights, unsigned count, const SunBodyLight &zone, SunCopyTest test = SunCopyTest::Strict) {
    const double zone_brightness = sun_body_brightness(zone.diffuse);
    const double zx = zone.direction[0], zy = zone.direction[1], zz = zone.direction[2];
    const double zone_length = std::sqrt(zx * zx + zy * zy + zz * zz);
    if (!(zone_brightness >= kSunZoneFloor) || !(zone_length > 0)) return 0;
    const double near_cos = std::cos(kSunAngleDegrees * 3.14159265358979323846 / 180);
    const double min_cos = test == SunCopyTest::Loose ? std::cos(kSunLooseDegrees * 3.14159265358979323846 / 180) : near_cos;
    uint32_t copies = 0;
    for (unsigned i = 0; i < count && i < 32; ++i) {
        const SunBodyLight &l = lights[i];
        const double brightness = sun_body_brightness(l.diffuse);
        if (!l.directional || l.lamp_key)
            continue;
        const double x = l.direction[0], y = l.direction[1], z = l.direction[2];
        const double length = std::sqrt(x * x + y * y + z * z);
        const bool band = test == SunCopyTest::Strict || (test == SunCopyTest::Body && y >= near_cos * length);   // (FFXI's y points down)
        if (band ? !(brightness >= kSunShare * zone_brightness) || !(brightness <= kSunShareMax * zone_brightness) : !(brightness > 0))
            continue;
        if (length > 0 && (x * zx + y * zy + z * zz) / (length * zone_length) >= min_cos) copies |= 1u << i;
    }
    return copies;
}

// For the log, when a draw has no copy: its directional light (no lamp key) nearest the zone light's direction, as
// degrees off it and its brightness as a share of the zone light's. False when it has none.
inline bool sun_body_nearest(const SunBodyLight *lights, unsigned count, const SunBodyLight &zone, double &degrees, double &share) {
    const double zx = zone.direction[0], zy = zone.direction[1], zz = zone.direction[2];
    const double zone_length = std::sqrt(zx * zx + zy * zy + zz * zz);
    const double zone_brightness = std::fmax(sun_body_brightness(zone.diffuse), 1e-6);
    bool found = false;
    for (unsigned i = 0; i < count && i < 32 && zone_length > 0; ++i) {
        const SunBodyLight &l = lights[i];
        const double x = l.direction[0], y = l.direction[1], z = l.direction[2];
        const double length = std::sqrt(x * x + y * y + z * z);
        if (!l.directional || l.lamp_key || !(length > 0)) continue;
        const double c = std::fmin(1.0, std::fmax(-1.0, (x * zx + y * zy + z * zz) / (length * zone_length)));
        const double off = std::acos(c) * 180 / 3.14159265358979323846;
        if (!found || off < degrees) { degrees = off; share = sun_body_brightness(l.diffuse) / zone_brightness; found = true; }
    }
    return found;
}

// ---- characters cast ----------------------------------------------------------------------------------------
constexpr unsigned kSunBodyCap = 128;          // the nearest bodies our main view drew this frame cast (look::max_bodies)
constexpr unsigned kSunBodyNewLists = 16;      // triangle lists made a frame, the nearest bodies' first (a zone's arrival spread over frames)
constexpr uint32_t kSunBodyPoolBytes = 32u << 20;   // the shared pool of positions and triangle lists
constexpr uint32_t kSunBodyBlockBytes = 16u << 10;  // its smallest block
// A body's blocks are kept this many frames after it last cast (a frame without the sun, a camera turn, the cap's edge,
// the switch off and on: its list is not made again), unless the pool needs their room. Nothing kept is ever cast: a
// body casts only in a frame our main view drew it, and its positions are copied again whenever its pose is not the one
// its block holds.
constexpr unsigned kSunBodyKeepFrames = 300;

// One pass of a body's part as our main view draws it: `count` indices from `first` of the part's index list, a list or
// a strip, from mirror `mirror`'s positions.
struct SunBodyPass {
    uint32_t first = 0, count = 0;
    bool strip = false;
    uint32_t mirror = 0;
    bool operator==(const SunBodyPass &o) const { return first == o.first && count == o.count && strip == o.strip && mirror == o.mirror; }
};
// One part: its index list as the game's index buffer holds it (`wide`: 32-bit, else 16-bit), how many vertices each
// mirror has, where each mirror's positions start among the body's (in positions, 12 bytes each), and its passes (the
// ones hidden by the body's groups already left out, as our draw leaves them).
struct SunBodyPart {
    const void *indices = nullptr;
    uint32_t index_count = 0;
    bool wide = false;
    uint32_t vertices = 0, mirrors = 1;
    uint32_t base[2]{};
    const SunBodyPass *passes = nullptr;
    uint32_t pass_count = 0;
};
struct SunBodyListStats {
    uint32_t triangles = 0;           // in the list
    uint32_t degenerate = 0;          // left out: two corners the same (a strip's joins)
    uint32_t outside = 0;             // left out: a corner past its part's vertices, or a pass past its index list or mirrors
    uint32_t repeated_passes = 0;     // passes drawn again over the same range (an environment pass): their triangles once
};
// The body's triangle list for the helper: 32-bit indices into its positions (each part's and mirror's base added),
// strips made lists (every other triangle turned back, as the strip's winding alternates), degenerate triangles and a
// pass drawn again over the same range left out, a triangle naming a vertex its part does not have left out (it would
// read past the part). `out` is replaced.
inline SunBodyListStats sun_body_triangles(const SunBodyPart *parts, size_t count, std::vector<uint32_t> &out) {
    SunBodyListStats s;
    out.clear();
    for (size_t p = 0; p < count; ++p) {
        const SunBodyPart &part = parts[p];
        if (!part.indices) continue;
        const auto index = [&](uint32_t i) -> uint32_t {
            return part.wide ? static_cast<const uint32_t *>(part.indices)[i] : static_cast<const uint16_t *>(part.indices)[i];
        };
        for (uint32_t k = 0; k < part.pass_count; ++k) {
            const SunBodyPass &pass = part.passes[k];
            const uint32_t drawn = pass.strip ? (pass.count > 2 ? pass.count - 2 : 0) : pass.count / 3;
            if (std::find(part.passes, part.passes + k, pass) != part.passes + k) { ++s.repeated_passes; continue; }
            if (pass.mirror >= part.mirrors || pass.mirror >= 2 || pass.first > part.index_count || pass.count > part.index_count - pass.first) {
                s.outside += drawn;
                continue;
            }
            const uint32_t base = part.base[pass.mirror];
            const auto emit = [&](uint32_t a, uint32_t b, uint32_t c) {
                if (a == b || b == c || a == c) { ++s.degenerate; return; }
                if (a >= part.vertices || b >= part.vertices || c >= part.vertices) { ++s.outside; return; }
                out.push_back(base + a); out.push_back(base + b); out.push_back(base + c);
                ++s.triangles;
            };
            if (pass.strip)
                for (uint32_t t = 0; t + 2 < pass.count; ++t) {
                    const uint32_t a = index(pass.first + t), b = index(pass.first + t + 1), c = index(pass.first + t + 2);
                    if (t & 1) emit(b, a, c); else emit(a, b, c);
                }
            else
                for (uint32_t t = 0; t + 3 <= pass.count; t += 3)
                    emit(index(pass.first + t), index(pass.first + t + 1), index(pass.first + t + 2));
        }
    }
    return s;
}

// What a body casts (0 nothing, 255 solid; between, against the sun pass's dither): the colour alpha its main-view draw
// took (owned_actor_alpha, out of 128: a fading body's arrival and the near-camera fade, which is the alpha the game
// lays the body over the picture by). Not the arrival fade (+0x59C) on its own: it is 0 for the own body in first person,
// where our main view does not draw the body either.
inline uint32_t sun_body_fade(uint32_t alpha) {
    return alpha >= 128 ? 255u : (alpha * 255 + 64) / 128;
}

// The pool's blocks: a buddy allocator over `size` bytes, blocks from `smallest` bytes up by powers of two (both powers
// of two), each at an offset that is a multiple of its size. A freed block joins its free buddy again.
class SunBodyBlocks {
public:
    static constexpr uint32_t kNone = UINT32_MAX;
    SunBodyBlocks() = default;
    SunBodyBlocks(uint32_t size, uint32_t smallest) { reset(size, smallest); }
    void reset(uint32_t size, uint32_t smallest) {
        smallest_ = smallest; orders_ = 0; used_ = 0;
        while ((uint64_t(smallest) << orders_) < size) ++orders_;
        ++orders_;   // order k: smallest << k bytes; the last is the whole pool
        free_.assign(orders_, {});
        free_[orders_ - 1].push_back(0);
        taken_.assign(size / smallest, 0);
    }
    uint32_t alloc(uint32_t bytes) {   // an offset, or kNone when no block is free
        if (!orders_ || !bytes) return kNone;
        uint32_t k = 0;
        while (k < orders_ && (uint64_t(smallest_) << k) < bytes) ++k;
        if (k >= orders_) return kNone;
        uint32_t j = k;
        while (j < orders_ && free_[j].empty()) ++j;
        if (j >= orders_) return kNone;
        const uint32_t at = free_[j].back();
        free_[j].pop_back();
        while (j > k) { --j; free_[j].push_back(at + (smallest_ << j)); }   // the upper halves stay free
        taken_[at / smallest_] = uint8_t(k + 1);
        used_ += smallest_ << k;
        return at;
    }
    void free(uint32_t at) {
        if (at == kNone || at % smallest_ || at / smallest_ >= taken_.size() || !taken_[at / smallest_]) return;
        uint32_t k = taken_[at / smallest_] - 1u;
        taken_[at / smallest_] = 0;
        used_ -= smallest_ << k;
        for (; k + 1 < orders_; ++k) {
            const uint32_t buddy = at ^ (smallest_ << k);
            auto &list = free_[k];
            const auto found = std::find(list.begin(), list.end(), buddy);
            if (found == list.end()) break;
            *found = list.back();
            list.pop_back();
            at = (std::min)(at, buddy);
        }
        free_[k].push_back(at);
    }
    uint32_t used() const { return used_; }
private:
    uint32_t smallest_ = 0, orders_ = 0, used_ = 0;
    std::vector<std::vector<uint32_t>> free_;   // free blocks' offsets by order
    std::vector<uint8_t> taken_;                // per smallest block: the order + 1 of a block handed out that starts there
};

// One body our main view drew this frame, as the pool's records see it (sun_body_pool.cpp fills it from the drawn body).
struct SunBodyIn {
    uint64_t key = 0, generation = 0;          // its scene record (a new body under the same key starts afresh)
    float distance = 0;                        // from the eye, squared
    uint32_t bytes = 0;                        // its streams as drawn (every part and mirror): its positions block
    uint64_t topology = 0;                     // what its triangle list is made from (0: none can be made, it casts nothing)
    std::shared_ptr<const void> deformation;   // the pose its streams hold
    std::shared_ptr<const void> assets;        // the parts they are of
};

// The pool's records: per body its positions block (and the pose and parts it holds) and its triangle list's block
// (and what it was made from). Each frame, with this frame's bodies, the nearest first: a list made when its topology
// or parts are not the ones its block holds (at most kSunBodyNewLists a frame; never the old list meanwhile), the
// positions copied when the pose or parts are not the ones their block holds, then the body cast. A body not chosen
// keeps its blocks kSunBodyKeepFrames frames; when the pool is full, the longest unchosen record gives its blocks back
// first, then the farthest chosen body not yet placed this frame (it casts nothing this frame). The records know a
// pose and parts by their owners (weak references: nothing is kept alive, and no later object can be taken for them).
// Freed blocks may be reused at once: the renderer's queue waits for the helper's job of each hand-off before its next
// copies. The sink (sun_body_pool.cpp; the offline test's own) does the work:
//   uint32_t make(i)                    body i's triangle list made in its own buffer: its index count (0: none, the
//                                       body casts nothing while its topology stays)
//   bool place(i, at)                   that list into block `at` (false: not this frame, it is made again next frame)
//   void copy(i, at)                    body i's positions into block `at`
//   void cast(i, positions, indices, index_count)   body i casts from these blocks this frame
class SunBodyLedger {
public:
    enum Left : unsigned { LeftCap, LeftNoList, LeftWaiting, LeftFull, LeftCount };
    struct Stats {
        uint64_t frames = 0, cast = 0, copies = 0, copied_bytes = 0, lists = 0, evicted = 0;
        uint64_t left[LeftCount]{};   // the bodies left out of a frame, by why: over the cap, no triangle list,
                                      // theirs still to be made, no room in the pool
    };
    static constexpr uint32_t kNone = SunBodyBlocks::kNone;
    void reset(uint32_t pool_bytes, uint32_t smallest) { records_.clear(); blocks_.reset(pool_bytes, smallest); }
    void forget() {   // every record, its blocks free
        for (auto &[key, r] : records_) free_blocks(r);
        records_.clear();
    }
    // A frame in which no body casts (the sun not traced, the switch off): records last chosen kSunBodyKeepFrames ago go.
    void idle(uint64_t now) { prune(now); }
    template <class Sink> void frame(uint64_t now, const std::vector<SunBodyIn> &bodies, Sink &sink);
    const Stats &stats() const { return stats_; }
    void reset_stats() { stats_ = {}; }
    uint32_t used() const { return blocks_.used(); }
    size_t records() const { return records_.size(); }

private:
    struct Record {
        uint64_t generation = 0;
        uint32_t positions = kNone, positions_bytes = 0;
        uint32_t indices = kNone, index_count = 0;
        uint64_t topology = 0;                  // what its list (or its empty list) was made from; 0: none made
        bool empty = false;                     // its list came out empty: not made again while the topology stays
        std::weak_ptr<const void> list_assets;  // the parts its list is of
        std::weak_ptr<const void> pose, pose_assets;   // what its positions block holds
        uint64_t chosen = 0;                    // the last frame it was chosen
    };
    struct Choice {   // keep_sun_casters's contender: every body one
        float distance = 0;
        bool cutout = true;
        uint32_t index = 0;
    };
    static bool same(const std::weak_ptr<const void> &a, const std::shared_ptr<const void> &b) {
        return b && !a.owner_before(b) && !b.owner_before(a);
    }
    static bool holds(const Record &r) { return r.positions != kNone || r.indices != kNone; }
    void free_list(Record &r) {
        blocks_.free(r.indices);
        r.indices = kNone; r.index_count = 0; r.topology = 0; r.empty = false; r.list_assets.reset();
    }
    void free_positions(Record &r) {
        blocks_.free(r.positions);
        r.positions = kNone; r.positions_bytes = 0; r.pose.reset(); r.pose_assets.reset();
    }
    void free_blocks(Record &r) { free_list(r); free_positions(r); }
    void prune(uint64_t now) {   // unchosen records that hold nothing, or were last chosen kSunBodyKeepFrames ago
        for (auto it = records_.begin(); it != records_.end();) {
            Record &r = it->second;
            if (r.chosen != now && (!holds(r) || now - r.chosen >= kSunBodyKeepFrames)) {
                free_blocks(r);
                it = records_.erase(it);
            } else
                ++it;
        }
    }
    // A block of `bytes` for chosen body k: when none is free, the longest unchosen record's blocks go first, then the
    // farthest chosen bodies' not yet placed (`end` shrinks: they cast nothing this frame).
    uint32_t room(uint32_t bytes, size_t k, size_t &end, uint64_t now) {
        for (;;) {
            const uint32_t at = blocks_.alloc(bytes);
            if (at != kNone) return at;
            auto oldest = records_.end();
            for (auto it = records_.begin(); it != records_.end(); ++it)
                if (it->second.chosen != now && holds(it->second) && (oldest == records_.end() || it->second.chosen < oldest->second.chosen))
                    oldest = it;
            if (oldest != records_.end()) {
                free_blocks(oldest->second);
                records_.erase(oldest);
                ++stats_.evicted;
                continue;
            }
            bool freed = false;
            while (end > k + 1 && !freed) {
                Record &farthest = *chosen_[--end].record;   // (not `far`: a Windows macro)
                freed = holds(farthest);
                free_blocks(farthest);
            }
            if (!freed) return kNone;
            ++stats_.evicted;
        }
    }
    SunBodyBlocks blocks_;
    std::unordered_map<uint64_t, Record> records_;   // by the body's scene key
    std::vector<Choice> choices_;
    struct Pick {
        Record *record;   // (pointers into records_ stay valid while other records come and go)
        uint32_t index;   // the body's
    };
    std::vector<Pick> chosen_;                       // this frame's, nearest first
    std::vector<float> scratch_;
    Stats stats_;
};

template <class Sink> void SunBodyLedger::frame(uint64_t now, const std::vector<SunBodyIn> &bodies, Sink &sink) {
    ++stats_.frames;
    // The nearest kSunBodyCap, nearest first (so the lists made a frame and the pool's room go to the nearest).
    choices_.clear();
    for (uint32_t i = 0; i < bodies.size(); ++i)   // (a distance that is not a number counts as the farthest)
        choices_.push_back({bodies[i].distance >= 0 ? bodies[i].distance : FLT_MAX, true, i});
    stats_.left[LeftCap] += keep_sun_casters(choices_, kSunBodyCap, scratch_);
    std::sort(choices_.begin(), choices_.end(), [&](const Choice &a, const Choice &b) {
        return a.distance < b.distance || (!(b.distance < a.distance) && bodies[a.index].key < bodies[b.index].key);
    });
    chosen_.clear();
    for (const Choice &c : choices_) {
        const SunBodyIn &b = bodies[c.index];
        Record &r = records_[b.key];
        if (r.chosen == now) continue;        // (a key twice in one frame: the nearer one alone)
        if (r.generation != b.generation) {   // another body under the same key (or a new record)
            free_blocks(r);
            r = Record{};
            r.generation = b.generation;
        }
        r.chosen = now;
        chosen_.push_back({&r, c.index});
    }
    prune(now);
    size_t end = chosen_.size();
    unsigned made = 0;
    for (size_t k = 0; k < end; ++k) {
        const uint32_t i = chosen_[k].index;
        const SunBodyIn &b = bodies[i];
        Record &r = *chosen_[k].record;
        if (!b.topology) {   // its parts cannot be read here: nothing, and nothing kept of an older list
            free_blocks(r);
            ++stats_.left[LeftNoList];
            continue;
        }
        const bool listed = r.topology == b.topology && same(r.list_assets, b.assets);
        if (listed && r.empty) { ++stats_.left[LeftNoList]; continue; }
        if (!listed) {   // never the old list meanwhile
            free_list(r);
            if (made >= kSunBodyNewLists) { ++stats_.left[LeftWaiting]; continue; }
        }
        // Its positions' room first: a body that does not fit has no list made for it.
        if (r.positions == kNone || r.positions_bytes != b.bytes) {
            free_positions(r);
            const uint32_t at = room(b.bytes, k, end, now);
            if (at == kNone) { ++stats_.left[LeftFull]; continue; }
            r.positions = at; r.positions_bytes = b.bytes;
        }
        if (!listed) {
            ++made;
            const uint32_t count = sink.make(i);
            if (!count) {
                free_positions(r);
                r.topology = b.topology; r.list_assets = b.assets; r.empty = true;
                ++stats_.left[LeftNoList];
                continue;
            }
            const uint32_t at = room(count * 4, k, end, now);
            if (at == kNone) { ++stats_.left[LeftFull]; continue; }
            if (!sink.place(i, at)) {
                blocks_.free(at);
                ++stats_.left[LeftWaiting];
                continue;
            }
            r.indices = at; r.index_count = count; r.topology = b.topology; r.list_assets = b.assets;
            ++stats_.lists;
        }
        if (!same(r.pose, b.deformation) || !same(r.pose_assets, b.assets)) {
            sink.copy(i, r.positions);
            r.pose = b.deformation; r.pose_assets = b.assets;
            ++stats_.copies;
            stats_.copied_bytes += b.bytes;
        }
        sink.cast(i, r.positions, r.indices, r.index_count);
        ++stats_.cast;
    }
    stats_.left[LeftFull] += chosen_.size() - end;   // the farthest, whose room went to nearer bodies
}
} // namespace xi12::native
