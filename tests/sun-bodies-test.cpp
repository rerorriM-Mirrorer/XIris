// Which of a character draw's lights are its sun copies (src/native/sun_bodies.hpp), offline: the copies the game makes
// (brighter, a hair off the zone light, once or twice), and what is not one (a covered area's light straight down, a lamp,
// a room light 28 degrees off, anything under a black zone light, points and spots). L4b's pure parts: a body's
// triangle list (lists and strips, 16- and 32-bit, mirrors, repeated passes, degenerate and stray triangles), its fade,
// the choice of the nearest bodies, the pool's blocks, and its records (SunBodyLedger: what is copied, made, kept, given
// up and cast each frame).
#include "sun_bodies.hpp"
#include "sun_casters.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>
using namespace xi12::native;
unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace {
// ---- The ledger: a sink that records what it is asked for ----
struct Sink {
    std::vector<uint32_t> counts;   // per body: its triangle list's index count (0: it comes out empty)
    bool refuse = false;            // place() answers false (no upload room)
    struct Call { uint32_t body, at; };
    struct Cast { uint32_t body, positions, indices, count; };
    std::vector<uint32_t> made;
    std::vector<Call> placed, copied;
    std::vector<Cast> cast_;
    uint32_t make(uint32_t i) { made.push_back(i); return counts[i]; }
    bool place(uint32_t i, uint32_t at) { if (refuse) return false; placed.push_back({i, at}); return true; }
    void copy(uint32_t i, uint32_t at) { copied.push_back({i, at}); }
    void cast(uint32_t i, uint32_t positions, uint32_t indices, uint32_t count) { cast_.push_back({i, positions, indices, count}); }
    void clear() { made.clear(); placed.clear(); copied.clear(); cast_.clear(); }
    const Cast *find(uint32_t i) const { for (const Cast &c : cast_) if (c.body == i) return &c; return nullptr; }
    bool copied_body(uint32_t i) const { for (const Call &c : copied) if (c.body == i) return true; return false; }
};
std::shared_ptr<const void> object() { return std::make_shared<int>(0); }
SunBodyIn body(uint64_t key, float distance, std::shared_ptr<const void> deformation, std::shared_ptr<const void> assets,
               uint64_t topology = 7, uint32_t bytes = 12000, uint64_t generation = 1) {
    SunBodyIn b;
    b.key = key, b.generation = generation, b.distance = distance, b.bytes = bytes, b.topology = topology;
    b.deformation = std::move(deformation), b.assets = std::move(assets);
    return b;
}
// The ledger's blocks for one frame never overlap (each block [at, at + its size) apart from every other).
bool apart(const Sink &s, uint32_t positions_bytes, uint32_t list_bytes) {
    std::vector<std::pair<uint32_t, uint32_t>> spans;
    for (const Sink::Cast &c : s.cast_) {
        spans.push_back({c.positions, c.positions + positions_bytes});
        spans.push_back({c.indices, c.indices + list_bytes});
    }
    std::sort(spans.begin(), spans.end());
    for (size_t i = 1; i < spans.size(); ++i)
        if (spans[i].first < spans[i - 1].second) return false;
    return true;
}
void ledger_tests();
}

namespace {
void ledger_tests() {
    const auto none = SunBodyLedger::kNone;
    {   // Three bodies the first frame: each list made and placed, positions copied, cast, nearest first; blocks apart.
        SunBodyLedger l;
        l.reset(1u << 20, 16u << 10);
        Sink s;
        s.counts = {300, 600, 900};
        const auto d0 = object(), d1 = object(), d2 = object(), a0 = object(), a1 = object(), a2 = object();
        std::vector<SunBodyIn> in = {body(10, 9, d0, a0), body(11, 1, d1, a1), body(12, 4, d2, a2)};
        l.frame(1, in, s);
        CHECK(s.cast_.size() == 3 && s.cast_[0].body == 1 && s.cast_[1].body == 2 && s.cast_[2].body == 0);   // nearest first
        CHECK(s.made.size() == 3 && s.placed.size() == 3 && s.copied.size() == 3 && s.made[0] == 1);
        CHECK(s.find(0)->count == 300 && s.find(1)->count == 600 && s.find(2)->count == 900);
        CHECK(apart(s, 16u << 10, 16u << 10) && s.find(0)->positions != none && s.find(0)->indices != none);
        CHECK(l.stats().cast == 3 && l.stats().lists == 3 && l.stats().copies == 3 && l.stats().copied_bytes == 3 * 12000);
        const Sink::Cast first = *s.find(0);
        // The same poses next frame: nothing copied or made, the same blocks.
        s.clear();
        l.frame(2, in, s);
        CHECK(s.cast_.size() == 3 && s.made.empty() && s.placed.empty() && s.copied.empty());
        CHECK(s.find(0)->positions == first.positions && s.find(0)->indices == first.indices);
        // A new pose for body 0 (its streams skinned again): its positions copied again into its block, nothing made.
        in[0].deformation = object();
        s.clear();
        l.frame(3, in, s);
        CHECK(s.copied.size() == 1 && s.copied[0].body == 0 && s.copied[0].at == first.positions && s.made.empty());
        // New parts with the same pose (an assets change re-skins the streams under the same deformation): the list made
        // again and the positions copied again, never the new list over the old parts' positions.
        in[0].assets = object();
        s.clear();
        l.frame(4, in, s);
        CHECK(s.made.size() == 1 && s.made[0] == 0 && s.copied.size() == 1 && s.copied[0].body == 0 && s.find(0) != nullptr);
        // Another size of streams: a new positions block and a copy; the list kept.
        in[0].bytes = 40000;
        s.clear();
        l.frame(5, in, s);
        CHECK(s.copied.size() == 1 && s.copied[0].body == 0 && s.made.empty() && s.find(0) && s.find(0)->positions % (64u << 10) == 0);
        // A new body under the same key (another generation): everything made and copied afresh.
        in[1].generation = 2;
        s.clear();
        l.frame(6, in, s);
        CHECK(s.made.size() == 1 && s.made[0] == 1 && s.copied.size() == 1 && s.copied[0].body == 1);
        // A pose that went (its owner let go) and a new one in its place: never taken for the old one.
        std::weak_ptr<const void> gone = in[2].deformation;
        in[2].deformation.reset();
        in[2].deformation = object();
        s.clear();
        l.frame(7, in, s);
        CHECK(s.copied.size() == 1 && s.copied[0].body == 2);
        (void)gone;
        // Its parts cannot be read (topology 0): it casts nothing, and its blocks go.
        const uint32_t before = l.used();
        in[2].topology = 0;
        s.clear();
        l.frame(8, in, s);
        CHECK(!s.find(2) && s.cast_.size() == 2 && l.used() == before - 2 * (16u << 10) && l.stats().left[SunBodyLedger::LeftNoList] == 1);
    }
    {   // A body leaves and another takes its blocks in the same frame (a pool of two bodies): the one that left is not cast.
        SunBodyLedger l;
        l.reset(64u << 10, 16u << 10);   // four blocks: two bodies of one list block and one positions block each
        Sink s;
        s.counts = {300, 300, 300};
        const auto da = object(), db = object(), dc = object(), aa = object(), ab = object(), ac = object();
        std::vector<SunBodyIn> in = {body(1, 1, da, aa), body(2, 2, db, ab)};
        l.frame(1, in, s);
        CHECK(s.cast_.size() == 2 && l.used() == 64u << 10);
        const Sink::Cast b_was = *s.find(1);
        in = {body(1, 1, da, aa), body(3, 2, dc, ac)};
        s.counts = {300, 300};
        s.clear();
        l.frame(2, in, s);
        CHECK(s.cast_.size() == 2 && s.find(0) && s.find(1) && s.made.size() == 1 && s.made[0] == 1);
        const Sink::Cast &c_now = *s.find(1);
        CHECK((c_now.positions == b_was.positions || c_now.positions == b_was.indices) &&
              (c_now.indices == b_was.positions || c_now.indices == b_was.indices));   // body 2's blocks, now body 3's
        CHECK(l.stats().evicted == 1 && l.records() == 2);
    }
    {   // A full pool: the farthest bodies are the ones left out, and a body coming nearer takes the farthest one's room.
        SunBodyLedger l;
        l.reset(64u << 10, 16u << 10);
        Sink s;
        s.counts = {300, 300, 300};
        const auto d0 = object(), d1 = object(), d2 = object(), a0 = object(), a1 = object(), a2 = object();
        std::vector<SunBodyIn> in = {body(1, 30, d0, a0), body(2, 10, d1, a1), body(3, 20, d2, a2)};
        l.frame(1, in, s);
        CHECK(s.cast_.size() == 2 && s.find(1) && s.find(2) && !s.find(0) && l.stats().left[SunBodyLedger::LeftFull] == 1);
        // Body 1 comes nearest: it takes the room of body 2 (now the farthest), which casts nothing this frame.
        in[0].distance = 5;
        s.clear();
        l.frame(2, in, s);
        CHECK(s.cast_.size() == 2 && s.find(0) && s.find(1) && !s.find(2) && s.made.size() == 1 && s.made[0] == 0);
        CHECK(s.cast_[0].body == 0 && apart(s, 16u << 10, 16u << 10));
        // The next frame the same: no lists made again, nobody's blocks given up again.
        const uint64_t evicted = l.stats().evicted;
        s.clear();
        l.frame(3, in, s);
        CHECK(s.cast_.size() == 2 && s.made.empty() && s.copied.empty() && l.stats().evicted == evicted);
    }
    {   // At most kSunBodyNewLists lists a frame, the nearest bodies' first; the rest wait, and none casts meanwhile.
        SunBodyLedger l;
        l.reset(kSunBodyPoolBytes, kSunBodyBlockBytes);
        Sink s;
        std::vector<SunBodyIn> in;
        for (uint32_t i = 0; i < 20; ++i) {
            in.push_back(body(100 + i, float(20 - i), object(), object()));
            s.counts.push_back(3000);
        }
        l.frame(1, in, s);
        CHECK(s.made.size() == kSunBodyNewLists && s.cast_.size() == kSunBodyNewLists && l.stats().left[SunBodyLedger::LeftWaiting] == 4);
        bool nearest = true;
        for (const Sink::Cast &c : s.cast_) nearest = nearest && c.body >= 4;   // bodies 4-19 are the nearest 16
        CHECK(nearest);
        s.clear();
        l.frame(2, in, s);
        CHECK(s.made.size() == 4 && s.cast_.size() == 20);
        // Every body's parts change at once: the nearest 16 made and cast, the other 4 cast nothing (not their old lists).
        for (SunBodyIn &b : in) b.topology = 8;
        s.clear();
        l.frame(3, in, s);
        CHECK(s.made.size() == kSunBodyNewLists && s.cast_.size() == kSunBodyNewLists);
        bool fresh = true;
        for (uint32_t i = 0; i < 4; ++i) fresh = fresh && !s.find(i);
        CHECK(fresh);
    }
    {   // Kept across a gap: a frame without the sun, a body out of view a while, then forgotten after kSunBodyKeepFrames.
        SunBodyLedger l;
        l.reset(1u << 20, 16u << 10);
        Sink s;
        s.counts = {300, 300};
        std::vector<SunBodyIn> in = {body(1, 1, object(), object()), body(2, 2, object(), object())};
        l.frame(1, in, s);
        const uint32_t used = l.used();
        l.idle(2);   // no sun this frame
        s.clear();
        l.frame(3, in, s);
        CHECK(s.cast_.size() == 2 && s.made.empty() && s.copied.empty() && l.used() == used);
        // Body 2 out of view for 299 frames: back with its list and pose, nothing made or copied.
        const std::vector<SunBodyIn> one = {in[0]};
        for (uint64_t f = 4; f < 3 + kSunBodyKeepFrames; ++f) l.frame(f, one, s);
        s.clear();
        l.frame(3 + kSunBodyKeepFrames, in, s);
        CHECK(s.cast_.size() == 2 && s.made.empty() && s.copied.empty());
        // The sun off for kSunBodyKeepFrames: everything goes.
        const uint64_t last = 3 + kSunBodyKeepFrames;
        l.idle(last + kSunBodyKeepFrames - 1);
        CHECK(l.records() == 2 && l.used() == used);
        l.idle(last + kSunBodyKeepFrames);
        CHECK(l.records() == 0 && l.used() == 0);
        // forget(): every record at once.
        s.clear();
        l.frame(last + kSunBodyKeepFrames + 1, in, s);
        CHECK(s.made.size() == 2 && l.used() == used);
        l.forget();
        CHECK(l.records() == 0 && l.used() == 0);
    }
    {   // A list that comes out empty is not made again while its topology stays; a new topology is tried.
        SunBodyLedger l;
        l.reset(1u << 20, 16u << 10);
        Sink s;
        s.counts = {0};
        std::vector<SunBodyIn> in = {body(1, 1, object(), object())};
        l.frame(1, in, s);
        s.clear();
        l.frame(2, in, s);
        CHECK(s.made.empty() && s.cast_.empty() && l.stats().left[SunBodyLedger::LeftNoList] == 2 && l.used() == 0);
        in[0].topology = 9;
        s.counts = {30};
        l.frame(3, in, s);
        CHECK(s.made.size() == 1 && s.cast_.size() == 1);
    }
    {   // A key twice in one frame: the nearer one alone casts.
        SunBodyLedger l;
        l.reset(1u << 20, 16u << 10);
        Sink s;
        s.counts = {30, 30};
        std::vector<SunBodyIn> in = {body(5, 9, object(), object()), body(5, 2, object(), object())};
        l.frame(1, in, s);
        CHECK(s.cast_.size() == 1 && s.cast_[0].body == 1 && l.records() == 1);
    }
    {   // No upload room for a list: its block back at once, made again the next frame.
        SunBodyLedger l;
        l.reset(1u << 20, 16u << 10);
        Sink s;
        s.counts = {30};
        s.refuse = true;
        std::vector<SunBodyIn> in = {body(1, 1, object(), object())};
        l.frame(1, in, s);   // (its positions' block kept for the next frame, the list's given back)
        CHECK(s.cast_.empty() && l.used() == 16u << 10 && l.stats().left[SunBodyLedger::LeftWaiting] == 1);
        s.refuse = false;
        s.clear();
        l.frame(2, in, s);
        CHECK(s.made.size() == 1 && s.cast_.size() == 1);
    }
    {   // The cap: of 130 bodies the nearest 128 cast; a distance that is not a number counts as the farthest.
        SunBodyLedger l;
        l.reset(kSunBodyPoolBytes, kSunBodyBlockBytes);
        Sink s;
        std::vector<SunBodyIn> in;
        for (uint32_t i = 0; i < 130; ++i) {
            in.push_back(body(i, float(i), object(), object(), 7, 2400));
            s.counts.push_back(30);
        }
        in[3].distance = std::nanf("");
        for (uint64_t f = 1; f <= 9; ++f) l.frame(f, in, s);   // 16 lists a frame: all made by the ninth frame
        s.clear();
        l.frame(10, in, s);
        CHECK(s.cast_.size() == kSunBodyCap && !s.find(3) && !s.find(129) && s.find(128) && l.stats().left[SunBodyLedger::LeftCap] == 20);
        bool ordered = true;
        for (size_t i = 1; i < s.cast_.size(); ++i) ordered = ordered && in[s.cast_[i - 1].body].distance < in[s.cast_[i].body].distance;
        CHECK(ordered);
    }
}
}

namespace {
const double kPi = 3.14159265358979323846;
SunBodyLight light(float r, float g, float b, double x, double y, double z, bool directional = true, uint32_t key = 0) {
    SunBodyLight l;
    l.directional = directional;
    l.diffuse[0] = r; l.diffuse[1] = g; l.diffuse[2] = b;
    l.direction[0] = float(x); l.direction[1] = float(y); l.direction[2] = float(z);
    l.lamp_key = key;
    return l;
}
SunBodyLight scaled(const SunBodyLight &l, float k) {
    SunBodyLight o = l;
    for (float &c : o.diffuse) c *= k;
    return o;
}
// `l` turned by `degrees` away from its direction (about an axis across it), its brightness kept.
SunBodyLight turned(const SunBodyLight &l, double degrees) {
    const double x = l.direction[0], y = l.direction[1], z = l.direction[2], n = std::sqrt(x * x + y * y + z * z);
    const double d[3]{x / n, y / n, z / n};
    // An axis across d: d x (1, 0, 0), or d x (0, 0, 1) when d is near the x axis.
    double a[3] = {0, d[2], -d[1]};
    if (std::fabs(d[0]) > 0.9) { a[0] = d[1]; a[1] = -d[0]; a[2] = 0; }
    const double an = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    for (double &c : a) c /= an;
    const double t = degrees * kPi / 180, c = std::cos(t), s = std::sin(t);
    // Rodrigues, with the axis across d: d cos t + (a x d) sin t.
    const double cross[3]{a[1] * d[2] - a[2] * d[1], a[2] * d[0] - a[0] * d[2], a[0] * d[1] - a[1] * d[0]};
    SunBodyLight o = l;
    for (int i = 0; i < 3; ++i) o.direction[i] = float(d[i] * c + cross[i] * s);
    return o;
}
double angle(const SunBodyLight &a, const SunBodyLight &b) {
    double dot = 0, na = 0, nb = 0;
    for (int i = 0; i < 3; ++i) { dot += double(a.direction[i]) * b.direction[i]; na += double(a.direction[i]) * a.direction[i]; nb += double(b.direction[i]) * b.direction[i]; }
    return std::acos(std::fmin(1.0, dot / std::sqrt(na * nb))) * 180 / kPi;
}
uint32_t copies(const std::vector<SunBodyLight> &lights, const SunBodyLight &zone) {
    return sun_body_copies(lights.data(), unsigned(lights.size()), zone);
}
} // namespace

int main() {
    CHECK(kSunAngleDegrees == 1.0 && kSunShare == 0.9 && kSunShareMax == 1.4 && kSunZoneFloor == 0.01);   // sun_bodies.hpp's measured rule
    {   // The loose rule (our own light on everything): by direction alone, within 20 degrees, whatever the brightness.
        CHECK(kSunLooseDegrees == 20.0);
        SunBodyLight zone;
        zone.directional = true;
        zone.diffuse[0] = zone.diffuse[1] = zone.diffuse[2] = 0.5f;
        zone.direction[0] = 0.94f; zone.direction[1] = 0.342f; zone.direction[2] = 0;   // 20 degrees above the horizon
        SunBodyLight set[4];
        set[0] = zone; set[0].diffuse[0] = set[0].diffuse[1] = set[0].diffuse[2] = 0.9f;   // a copy 1.8 times as bright
        set[1] = zone; set[1].direction[0] = 0; set[1].direction[1] = 1;                    // the covered light, straight down
        set[2] = zone; set[2].direction[0] = 0.985f; set[2].direction[1] = 0.174f;          // 10 degrees off
        set[3] = zone; set[3].lamp_key = 7;                                                  // a keyed lamp
        CHECK(sun_body_copies(set, 4, zone) == 0 && sun_body_copies(set, 4, zone, SunCopyTest::Loose) == 0b0101u);
        CHECK(sun_body_copies(set, 4, zone, SunCopyTest::Body) == 0b0001u);   // (a character's own: in its direction only)
        set[1].direction[0] = 0.94f; set[1].direction[1] = 0.342f; set[1].diffuse[0] = set[1].diffuse[1] = set[1].diffuse[2] = 0;
        CHECK(sun_body_copies(set, 4, zone, SunCopyTest::Loose) == 0b0101u);   // a black light is no copy
        CHECK(sun_body_copies(set, 4, zone, SunCopyTest::Body) == 0b0001u);
    }
    // An afternoon sun, as the zone light hands it (world, the way it travels), and the noon sun straight down (FFXI's y
    // points down).
    const SunBodyLight sun = light(1.17f, 1.12f, 0.95f, 0.42, 0.89, 0.18);
    const SunBodyLight noon = light(1.17f, 1.17f, 1.17f, 0, 1, 0);
    {   // The character's own copy: 1.3x the world's, 0.002 degrees off after the game's smoothing. A copy.
        const SunBodyLight copy = turned(scaled(sun, 1.3f), 0.002);
        CHECK(std::fabs(angle(copy, sun) - 0.002) < 0.0005);
        CHECK(copies({copy}, sun) == 1u);
        CHECK(copies({turned(scaled(noon, 1.3f), 0.002)}, noon) == 1u);
        // Exactly the zone light (bit for bit) is one too, and so is the 1.03x copy.
        CHECK(copies({sun}, sun) == 1u && copies({turned(scaled(sun, 1.03f), 0.0006)}, sun) == 1u);
        // Measured colours: (1.57, 1.51, 1.04) against the world's (1.25, 1.19, 0.76).
        CHECK(copies({light(1.57f, 1.51f, 1.04f, 0.42, 0.89, 0.18)}, light(1.25f, 1.19f, 0.76f, 0.42, 0.89, 0.18)) == 1u);
    }
    {   // A covered area's light straight down at 0.45 under the 1.17 noon sun: the same direction, not the sun.
        CHECK(copies({light(0.45f, 0.45f, 0.45f, 0, 1, 0)}, noon) == 0u);
        CHECK(copies({light(0.43f, 0.41f, 0.38f, 0, 1, 0)}, noon) == 0u);   // a cave's (Qufim: 0.32 to 0.43)
    }
    {   // A lamp's light (keyed), a room light 28 degrees off, anything under a black zone light: none.
        const SunBodyLight copy = turned(scaled(sun, 1.3f), 0.002);
        SunBodyLight lamp = copy; lamp.lamp_key = 0x1234;
        CHECK(copies({lamp}, sun) == 0u);
        CHECK(copies({turned(scaled(sun, 1.1f), 28)}, sun) == 0u);
        CHECK(copies({copy}, scaled(sun, 0.0f)) == 0u);
        CHECK(copies({scaled(sun, 0.005f)}, scaled(sun, 0.005f)) == 0u);   // a zone light below 0.01: no sun to trace
        CHECK(copies({scaled(sun, 0.012f)}, scaled(sun, 0.012f)) == 1u);   // a dim moon above it still is
    }
    {   // A doubled sun: both copies count; lamps (turned into directional lights toward the body) come first.
        const std::vector<SunBodyLight> set{light(0.85f, 0.47f, 0.3f, -0.6, 0.2, 0.77, true, 7), light(0.6f, 0.5f, 0.4f, 0.7, 0.1, -0.7),
                                            turned(scaled(sun, 1.03f), 0.0006), turned(scaled(sun, 1.3f), 0.0025)};
        CHECK(copies(set, sun) == 0xCu);
        // The zone light last in a set of three: its bit only.
        CHECK(copies({light(0.6f, 0.5f, 0.4f, 0.7, 0.1, -0.7), light(0.85f, 0.47f, 0.3f, -0.6, 0.2, 0.77), turned(scaled(sun, 1.2f), 0.001)}, sun) == 4u);
    }
    {   // 0.24 degrees (after a clock step) still counts; the limits at 1 degree and 0.9 to 1.4 of the brightness.
        CHECK(copies({turned(scaled(sun, 1.2f), 0.24)}, sun) == 1u);
        CHECK(copies({turned(sun, 0.95)}, sun) == 1u && copies({turned(sun, 1.05)}, sun) == 0u);
        CHECK(copies({scaled(sun, 0.91f)}, sun) == 1u && copies({scaled(sun, 0.89f)}, sun) == 0u);
        CHECK(copies({scaled(sun, 1.39f)}, sun) == 1u && copies({scaled(sun, 1.41f)}, sun) == 0u);
        CHECK(copies({turned(sun, 180)}, sun) == 0u);   // the opposite way
    }
    {   // Lamps in flat play carry no key (only where the lamp registry watches bodies): a lamp turned toward the body,
        // brighter than the sun, is kept out by its direction alone.
        CHECK(copies({turned(scaled(sun, 1.4f), 12)}, sun) == 0u);
        // The probe's cases: with the sun or the moon straight overhead, a covered area's
        // straight-down light (about 0.61 in Lower Jeuno) is told from it by brightness. Noon (1.15-1.38): out. The
        // midnight moon (0.822, the covered light at 0.73 of it): out. A dim 0.35 sun (1.7x): out. Port Jeuno's covered
        // ev01 light (0.70, 0.67, 0.69) under its noon sun (1.16, 1.14, 1.02), at 0.603: out. Some NPCs' moon copy at
        // 1.1x: in.
        const SunBodyLight covered = light(0.61f, 0.61f, 0.61f, 0, 1, 0), moon = light(0.80f, 0.81f, 0.822f, 0, 1, 0);
        CHECK(copies({covered}, light(1.30f, 1.25f, 1.10f, 0, 1, 0)) == 0u);
        CHECK(copies({covered}, moon) == 0u);
        CHECK(copies({covered}, light(0.353f, 0.33f, 0.30f, 0, 1, 0)) == 0u);
        CHECK(copies({light(0.70f, 0.67f, 0.69f, 0, 1, 0)}, light(1.16f, 1.14f, 1.02f, 0, 1, 0)) == 0u);
        CHECK(copies({scaled(moon, 1.1f)}, moon) == 1u);
        // KNOWN LIMIT: under a moon dimmer than about 0.68 overhead, the covered light falls inside the share.
        CHECK(copies({covered}, light(0.62f, 0.62f, 0.62f, 0, 1, 0)) == 1u);
    }
    {   // A character's own test (SunCopyTest::Body): in the zone light's direction at any brightness that is not black, but
        // straight down a covered area's light is told from the sun or moon overhead by brightness, as above.
        // KraturLabs/XIris#54: at dusk the characters' moon copies sat at 0.89 to 0.91 of the zone light, on the band's
        // edge, and every character switched between our moon and the game's light.
        const auto body = [](const std::vector<SunBodyLight> &set, const SunBodyLight &zone) {
            return sun_body_copies(set.data(), unsigned(set.size()), zone, SunCopyTest::Body);
        };
        const SunBodyLight dusk_moon = light(0.58f, 0.57f, 0.81f, -0.79, 0.61, 0);   // the Home Point's moon at dusk
        CHECK(body({scaled(dusk_moon, 0.90f)}, dusk_moon) == 1u && body({scaled(dusk_moon, 0.899f)}, dusk_moon) == 1u);
        CHECK(copies({scaled(dusk_moon, 0.899f)}, dusk_moon) == 0u);   // (the strict test leaves it out)
        CHECK(body({scaled(sun, 0.3f)}, sun) == 1u && body({scaled(sun, 1.8f)}, sun) == 1u);
        CHECK(body({scaled(sun, 0.0f)}, sun) == 0u);
        CHECK(body({turned(sun, 0.95)}, sun) == 1u && body({turned(sun, 1.05)}, sun) == 0u);
        CHECK(body({turned(scaled(sun, 1.1f), 28)}, sun) == 0u && body({turned(scaled(sun, 1.4f), 12)}, sun) == 0u);
        SunBodyLight lamp = sun; lamp.lamp_key = 5;
        CHECK(body({lamp}, sun) == 0u && body({light(1.5f, 1.4f, 1.2f, 0.42, 0.89, 0.18, false)}, sun) == 0u);
        CHECK(body({scaled(sun, 0.005f)}, scaled(sun, 0.005f)) == 0u);   // a zone light below 0.01: none
        CHECK(body({light(1.5f, 1.4f, 1.2f, NAN, 0.89, 0.18)}, sun) == 0u && body({light(NAN, NAN, NAN, 0.42, 0.89, 0.18)}, sun) == 0u);
        // Straight down: the covered light under the noon sun and the midnight moon stays out; the copy is in.
        const SunBodyLight covered = light(0.61f, 0.61f, 0.61f, 0, 1, 0);
        CHECK(body({covered}, light(1.30f, 1.25f, 1.10f, 0, 1, 0)) == 0u && body({covered}, light(0.80f, 0.81f, 0.822f, 0, 1, 0)) == 0u);
        CHECK(body({light(0.45f, 0.45f, 0.45f, 0, 1, 0)}, noon) == 0u && body({turned(scaled(noon, 1.3f), 0.002)}, noon) == 1u);
        // KNOWN LIMIT: within a degree of straight down the band's edge stays (a copy at 0.89 of the noon sun: out).
        CHECK(body({scaled(noon, 0.89f)}, noon) == 0u);
    }
    {   // Only directional lights: a point or a spot in the very direction is not a copy.
        CHECK(copies({light(1.5f, 1.4f, 1.2f, 0.42, 0.89, 0.18, false)}, sun) == 0u);
        // A direction of any length, but not none; a zone light without a direction has no copies.
        SunBodyLight longer = scaled(sun, 1.2f);
        for (float &c : longer.direction) c *= 3;
        CHECK(copies({longer}, sun) == 1u);
        CHECK(copies({light(1.5f, 1.4f, 1.2f, 0, 0, 0)}, sun) == 0u);
        CHECK(copies({scaled(sun, 1.2f)}, light(1.17f, 1.12f, 0.95f, 0, 0, 0)) == 0u);
        // Brightness is the brightest channel: a red-only copy at 0.95 of the zone's brightest counts.
        CHECK(copies({light(1.11f, 0, 0, 0.42, 0.89, 0.18)}, sun) == 1u);
        // Not a number: never a copy.
        CHECK(copies({light(NAN, NAN, NAN, 0.42, 0.89, 0.18)}, sun) == 0u);
        CHECK(copies({light(1.2f, 1.2f, 1.2f, NAN, 0.89, 0.18)}, sun) == 0u);
        CHECK(copies({scaled(sun, 1.2f)}, light(NAN, NAN, NAN, 0.42, 0.89, 0.18)) == 0u);
        CHECK(sun_body_copies(nullptr, 0, sun) == 0u);
    }
    {   // The log's nearest light of a draw with no copy: lamps with a key, points and lights without a direction left out.
        double off = -1, share = -1;
        SunBodyLight lamp = sun; lamp.lamp_key = 3;
        const std::vector<SunBodyLight> set{lamp, light(1.5f, 1.4f, 1.2f, 0.42, 0.89, 0.18, false), light(1, 1, 1, 0, 0, 0),
                                            turned(scaled(sun, 0.5f), 0.5), turned(scaled(sun, 2.0f), 30)};
        CHECK(sun_body_nearest(set.data(), unsigned(set.size()), sun, off, share));
        CHECK(std::fabs(off - 0.5) < 0.01 && std::fabs(share - 0.5) < 0.01);
        CHECK(!sun_body_nearest(set.data(), 3, sun, off, share));
        CHECK(!sun_body_nearest(set.data(), unsigned(set.size()), light(1, 1, 1, 0, 0, 0), off, share));
    }
    {   // At most 32 lights are told apart (a draw has 8): the 33rd is not looked at.
        std::vector<SunBodyLight> many(40, light(0.6f, 0.5f, 0.4f, 0.7, 0.1, -0.7));
        many[31] = scaled(sun, 1.3f);
        many[32] = scaled(sun, 1.3f);
        CHECK(copies(many, sun) == 0x80000000u);
    }

    // ---- characters cast ----
    {   // A triangle list from a 16-bit list pass: each index plus its mirror's base, in order.
        const uint16_t list16[6] = {0, 1, 2, 2, 1, 3};
        const SunBodyPass pass{0, 6, false, 0};
        SunBodyPart part;
        part.indices = list16, part.index_count = 6, part.vertices = 4, part.base[0] = 10, part.passes = &pass, part.pass_count = 1;
        std::vector<uint32_t> out;
        SunBodyListStats s = sun_body_triangles(&part, 1, out);
        CHECK((out == std::vector<uint32_t>{10, 11, 12, 12, 11, 13}) && s.triangles == 2 && !s.degenerate && !s.outside);
        // The same from 32-bit indices, with a pass that starts inside the list (first 3: the second triangle).
        const uint32_t list32[6] = {0, 1, 2, 2, 1, 3};
        const SunBodyPass second{3, 3, false, 0};
        part.indices = list32, part.wide = true, part.passes = &second;
        s = sun_body_triangles(&part, 1, out);
        CHECK((out == std::vector<uint32_t>{12, 11, 13}) && s.triangles == 1);
    }
    {   // A strip becomes a list, every other triangle turned back (its winding alternates); the joins' degenerate
        // triangles (two corners the same) are left out.
        const uint16_t strip[8] = {0, 1, 2, 3, 3, 4, 4, 5};
        const SunBodyPass pass{0, 8, true, 0};
        SunBodyPart part;
        part.indices = strip, part.index_count = 8, part.vertices = 6, part.passes = &pass, part.pass_count = 1;
        std::vector<uint32_t> out;
        const SunBodyListStats s = sun_body_triangles(&part, 1, out);
        // Triangles t = 0..5: (0 1 2), (1 2 3) turned (2 1 3), (2 3 3) degenerate, (3 3 4) degenerate, (3 4 4) degenerate,
        // (4 4 5) degenerate.
        CHECK((out == std::vector<uint32_t>{0, 1, 2, 2, 1, 3}) && s.triangles == 2 && s.degenerate == 4);
        // A strip of fewer than three indices draws nothing.
        const SunBodyPass short_strip{0, 2, true, 0};
        part.passes = &short_strip;
        CHECK(!sun_body_triangles(&part, 1, out).triangles && out.empty());
    }
    {   // Two mirrors: each pass takes its own mirror's base; two parts, each its own list and bases.
        const uint16_t a[3] = {0, 1, 2}, b[6] = {0, 1, 2, 1, 2, 3};
        const SunBodyPass a_passes[2] = {{0, 3, false, 0}, {0, 3, false, 1}};
        const SunBodyPass b_pass{0, 6, false, 0};
        SunBodyPart parts[2];
        parts[0].indices = a, parts[0].index_count = 3, parts[0].vertices = 3, parts[0].mirrors = 2;
        parts[0].base[0] = 0, parts[0].base[1] = 6, parts[0].passes = a_passes, parts[0].pass_count = 2;   // positions 0-2, normals, then 6-8
        parts[1].indices = b, parts[1].index_count = 6, parts[1].vertices = 4, parts[1].base[0] = 12, parts[1].passes = &b_pass;
        parts[1].pass_count = 1;
        std::vector<uint32_t> out;
        const SunBodyListStats s = sun_body_triangles(parts, 2, out);
        CHECK((out == std::vector<uint32_t>{0, 1, 2, 6, 7, 8, 12, 13, 14, 13, 14, 15}) && s.triangles == 4);
    }
    {   // A pass drawn again over the same range (an environment pass over the body): its triangles once. The same range
        // from the other mirror is not a repeat.
        const uint16_t list[3] = {0, 1, 2};
        const SunBodyPass passes[3] = {{0, 3, false, 0}, {0, 3, false, 0}, {0, 3, false, 1}};
        SunBodyPart part;
        part.indices = list, part.index_count = 3, part.vertices = 3, part.mirrors = 2, part.base[1] = 3, part.passes = passes;
        part.pass_count = 3;
        std::vector<uint32_t> out;
        const SunBodyListStats s = sun_body_triangles(&part, 1, out);
        CHECK((out == std::vector<uint32_t>{0, 1, 2, 3, 4, 5}) && s.repeated_passes == 1 && s.triangles == 2);
    }
    {   // Left out: a triangle naming a vertex past its part's, a pass past its index list, a mirror the part does not have.
        const uint16_t list[6] = {0, 1, 2, 0, 1, 9};
        const SunBodyPass passes[3] = {{0, 6, false, 0}, {3, 6, false, 0}, {0, 3, false, 1}};
        SunBodyPart part;
        part.indices = list, part.index_count = 6, part.vertices = 3, part.passes = passes, part.pass_count = 3;
        std::vector<uint32_t> out{7, 7, 7};   // replaced
        const SunBodyListStats s = sun_body_triangles(&part, 1, out);
        CHECK((out == std::vector<uint32_t>{0, 1, 2}) && s.triangles == 1 && s.outside == 1 + 2 + 1);
        // A part without an index list adds nothing.
        part.indices = nullptr;
        CHECK(!sun_body_triangles(&part, 1, out).triangles && out.empty());
    }
    {   // The fade: the draw's colour alpha out of 128 (owned_actor_alpha) to 0-255: 128 and above solid, 0 nothing.
        CHECK(sun_body_fade(128) == 255 && sun_body_fade(200) == 255 && sun_body_fade(0) == 0);
        CHECK(sun_body_fade(64) == 128 && sun_body_fade(1) == 2 && sun_body_fade(127) == 253);
        for (uint32_t a = 1; a < 128; ++a) CHECK(sun_body_fade(a) > sun_body_fade(a - 1) && sun_body_fade(a) < 255);
    }
    {   // The choice: of 200 bodies, the nearest kSunBodyCap (128), every body a contender, kept in their walk's order.
        struct Choice { float distance; bool cutout; uint32_t index; };
        std::vector<Choice> bodies;
        for (uint32_t i = 0; i < 200; ++i) bodies.push_back({float((i * 37) % 200), true, i});   // distances 0..199, shuffled
        std::vector<float> scratch;
        CHECK(keep_sun_casters(bodies, kSunBodyCap, scratch) == 72 && bodies.size() == kSunBodyCap);
        bool order = true, nearest = true;
        for (size_t i = 0; i < bodies.size(); ++i) {
            order = order && (!i || bodies[i - 1].index < bodies[i].index);
            nearest = nearest && bodies[i].distance < 128;
        }
        CHECK(order && nearest);
        // 100 bodies: all kept, none moved.
        bodies.resize(100);
        for (uint32_t i = 0; i < 100; ++i) bodies[i] = {float(100 - i), true, i};
        CHECK(keep_sun_casters(bodies, kSunBodyCap, scratch) == 0 && bodies.size() == 100 && bodies[0].index == 0 && bodies[99].index == 99);
    }
    {   // The pool's blocks: 1 MB in 64 KB blocks.
        SunBodyBlocks blocks(1u << 20, 1u << 16);
        const uint32_t a = blocks.alloc(60000), b = blocks.alloc(65536), c = blocks.alloc(65537);   // 64, 64, 128 KB
        CHECK(a != SunBodyBlocks::kNone && b != SunBodyBlocks::kNone && c != SunBodyBlocks::kNone);
        CHECK(a % 65536 == 0 && b % 65536 == 0 && c % 131072 == 0 && a != b && c != a && c != b + 0 && blocks.used() == 4u << 16);
        CHECK(blocks.alloc(0) == SunBodyBlocks::kNone && blocks.alloc((1u << 20) + 1) == SunBodyBlocks::kNone);
        // Reused after free: the same block again.
        blocks.free(b);
        CHECK(blocks.alloc(1000) == b && blocks.used() == 4u << 16);
        // Full: 16 blocks of 64 KB in all; the 13 left, then a refusal; a freed one is taken again.
        std::vector<uint32_t> taken;
        for (uint32_t at; (at = blocks.alloc(65536)) != SunBodyBlocks::kNone;) taken.push_back(at);
        CHECK(taken.size() == 12 && blocks.used() == 1u << 20 && blocks.alloc(1) == SunBodyBlocks::kNone);
        blocks.free(taken[5]);
        CHECK(blocks.alloc(65536) == taken[5] && blocks.alloc(65536) == SunBodyBlocks::kNone);
        // Everything freed joins back into the whole pool: one block of 1 MB fits again. A double free or a stray
        // offset changes nothing.
        for (uint32_t at : taken) blocks.free(at);
        blocks.free(a), blocks.free(b), blocks.free(c);
        blocks.free(a), blocks.free(12345), blocks.free(SunBodyBlocks::kNone);
        CHECK(blocks.used() == 0 && blocks.alloc(1u << 20) == 0 && blocks.alloc(1) == SunBodyBlocks::kNone);
        // The renderer's pool: 32 MB of 16 KB blocks holds 128 bodies of 2 800 vertices (24 bytes each) and their lists.
        SunBodyBlocks pool(kSunBodyPoolBytes, kSunBodyBlockBytes);
        unsigned fit = 0;
        for (unsigned i = 0; i < kSunBodyCap; ++i)
            fit += pool.alloc(2800 * 24) != SunBodyBlocks::kNone && pool.alloc(3000 * 12) != SunBodyBlocks::kNone;
        CHECK(fit == kSunBodyCap && pool.used() <= kSunBodyPoolBytes);
    }
    ledger_tests();
    std::printf("sun bodies: %u checks passed\n", checks);
    return 0;
}
