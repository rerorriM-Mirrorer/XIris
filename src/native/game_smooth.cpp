// Smooth motion: each of the game's routines that reads its tick, given the step it needs at any frame rate.
//
// Which routines there are, where they are in the client, how each must be re-timed and the arithmetic of each are
// TrueFPS's findings (SQLCommit, version 1.3, MIT licence; THIRD_PARTY_NOTICES.md), rebuilt here for a renderer that finds
// and patches the game once at start and never unloads: no live install or removal, no thread freezes, no cells that
// outlive the module. Every site is found by a pattern that must match once and is checked byte for byte; a routine with
// anything missing is left as the game has it, on whole 60ths, and the log says why.
//
// The step: `s`, this frame's 60ths with fractions; `w`, whole 60ths with the rest carried; a loop that ran once a 60th runs
// `n` = ceil(s / 1.05) times by `sig` = s / n, and its per-60th easing factor k becomes 1 - (1 - k)^sig. "Native" is the
// game's default 30 frames a second, 2 60ths a frame: counters and pulses the game counts per frame keep native's cadence.
#include "game_smooth.hpp"
#include "guarded_read.hpp"
#include "game.hpp"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <intrin.h>
#include <map>
#include <string>
#include <vector>

namespace xi12::native {
namespace {
constexpr uint32_t kBits025 = 0x3E800000, kBits0125 = 0x3E000000, kBits005 = 0x3D4CCCCD, kBits05 = 0x3F000000, kBits075 = 0x3F400000,
    kBits1 = 0x3F800000, kBitsM1 = 0xBF800000, kBits001 = 0x3C23D70A, kBits002 = 0x3CA3D70A, kBits00001 = 0x38D1B717, kBits04 = 0x3ECCCCCD,
    kBits004 = 0x3D23D70A, kBitsSixDeg = 0x3DD67750, kBits0012 = 0x3C449BA6, kBitsM0125 = 0xBE000000, kBits132 = 0x3D000000,
    kBitsFiveNinths = 0x3F0E38E4;
constexpr double kNative = 2.0;   // the game's default 30 frames a second: 2 60ths a frame
float fb(uint32_t bits) { float f; std::memcpy(&f, &bits, 4); return f; }

// ---- The frame's values, and what the patched code and the stubs read (plain globals: the stubs are assembly) ------------
struct Frame { double s = 1, sig = 1; float phi = 0, move = 1; int32_t w = 1, n = 1; bool one = true; };
Frame g_frame;
uint8_t g_one = 1;   // sig is 1: every factor stub runs the game's own instruction
float g_f025 = .25f, g_f0125 = .125f, g_f05 = .5f, g_sigma = 1, g_q075 = .75f, g_p025 = .25f;
float g_f001 = fb(kBits001), g_f002 = fb(kBits002), g_f00001 = fb(kBits00001), g_fc001 = fb(kBits001), g_fc00001 = fb(kBits00001);
float g_fz025 = .25f, g_fzlow = -1, g_fzhigh = 1, g_fl04 = fb(kBits04), g_fl004 = fb(kBits004), g_fsound = 1;
double g_sig = 1;
// The factors the camera's calls push, as the game holds them (another tool may retune them), and their conversion.
uint32_t g_lookat_bits = kBits025, g_recenter_bits = kBits005, g_reset_bits = kBits0125, g_first_bits = kBits0125;
float g_lookat_k = .25f, g_recenter_k = fb(kBits005), g_reset_k = .125f, g_first_k = .125f, g_reset_f = .125f;
float g_k005 = fb(kBits005), g_k0012 = fb(kBits0012), g_km0125 = fb(kBitsM0125), g_spring_far = 100;
// Beyond TrueFPS (the survey of the tick's other readers): model actors' turn (1/8 a 60th) and characters' head turn (1/32),
// as the camera's factors; a window's slide into place and the map's fade, which the game moves once a drawn frame, moved by
// the frame's whole 60ths instead (the game's own step at one, none at none).
uint32_t g_model_bits = kBits0125, g_head_bits = kBits132;
float g_model_k = .125f, g_head_k = fb(kBits132);
float g_slide_k = fb(kBitsFiveNinths), g_slide_down = -1, g_slide_up = 1;
int32_t g_fade_w = 1;
// The game's own code the stubs pass to.
uintptr_t g_scale, g_scale_out, g_accessor, g_d8c, g_d88, g_effects, g_counter_fn, g_net_icon, g_history, g_segment, g_sweep,
    g_recovery_hold, g_trail_tail, g_job_walker, g_eb0_ret, g_app_slot, g_lerp;
float g_ground_reach = 1, g_call_step = 1, g_web0 = 1;
uint32_t g_ent_frame = 0;
uint8_t g_glow_on, g_net_icon_on, g_history_on, g_obstruction_on, g_trail_on, g_counter_on, g_gust_on;
int32_t g_glow_counter = 0;
double g_glow_ticks = 0, g_ui_carry = 0;
uint64_t g_ui_total = 0;   // whole native frames elapsed, fractions carried, none skipped
float g_event_step = 1, g_native_real = 1, g_six_degree = fb(kBitsSixDeg);
long g_player = -1;
bool g_move_real = false, g_was_on = false;
DWORD g_thread = 0;
uintptr_t g_self_lo = 0, g_self_hi = 0;   // this module: XIris's own characters read the tick as the game's motion does

enum Group : uint8_t {
    CameraInput, LookAt, Recenter, Eye, ResetKey, LockOn, FirstPerson, RenderPos, Heading, Alpha, AnimRate, Motion, Effects,
    Entities, Glow, Visibility, Player, MovementDeadband, MotionFade, CameraGate, NetIcon, History, Obstruction, ZoomReturn,
    LightBlend, ShadowDirection, CastBar, ActorState, WorldPhase, Trails, EventWalk, EventMove, EventTimedMove, SoundGrace,
    MouseRepeat, HelpDesk, ConnectionRetry, ActorCounters, PreviewCamera, WindGusts, HoldBar, PlayerGravity, EffectSound,
    EffectSkeleton, MovedFlag, GroundSweep, ScheduleMoves, MapWindow, ModelTurn, HeadTurn, WindowSlide, MapFade, kGroups
};
uint8_t g_on[kGroups] = {};
bool g_found[kGroups] = {};

// ---- Arithmetic --------------------------------------------------------------------------------------------------------
double clamp01(double x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
float per_iteration(uint32_t bits, bool one, double sig) { const double k = fb(bits); return one ? float(k) : float(1 - std::pow(1 - k, sig)); }
// Per-frame easing min(k * step, 1) on native's clock: g with s * g = 1 - (1 - 2k)^(s / 2).
float native_ease(uint32_t bits, double s) {
    const float literal = fb(bits);
    if (s == kNative) return literal;
    const double r = 1 - kNative * double(literal);
    if (!(s > 0)) return float(-std::log(r) / kNative);
    return float(-std::expm1((s / kNative) * std::log(r)) / s);
}
// The eye's auto-rotate: x * 0.05 of the way a 60th; over sig 60ths 1 - (1 - x * 0.05)^sig.
double __cdecl rot_factor(double x) { return 1 - std::pow(clamp01(1 - x * double(g_k005)), g_sig); }
// The distance spring between 6 and 100 (e = d - 6, eye += D * e * 0.012 a 60th): the factor on D over sig 60ths.
double __cdecl spring_factor(double e, float d) {
    if (!(d > 0)) return e * double(g_k0012) * g_sig;
    return e * (1 - std::pow(clamp01(1 - double(g_k0012) * d), g_sig)) / d;
}
// The push-out below 3 (x = 3 - d; eye -= D * x * 0.125 a 60th).
double __cdecl push_factor(double x, float d) {
    const double k = -double(g_km0125);
    if (d < 1e-6f) return -x * k * g_sig;
    return -x * (1 - std::pow(clamp01(1 - k * d), g_sig)) / d;
}
// The heading loops: the caller's per-60th k as the factor for sig.
void __cdecl convert_k(float *k) { *k = float(1 - std::pow(1 - clamp01(*k), g_sig)); }

// A counter the game counts down by 1 a call, run down by a fraction instead; a write of the game's restarts it.
struct Shadow { int32_t last = 0; double value = 0; bool valid = false; };
Shadow g_shadow_d8c, g_shadow_d88;
int32_t shadow_countdown(Shadow &c, int32_t *p, double by, bool stop_at_zero) {
    if (!c.valid || *p != c.last) c.value = double(*p);
    c.value -= by;
    if (stop_at_zero && c.value < 0) c.value = 0;
    const int32_t r = int32_t(std::ceil(c.value - 1e-6));
    *p = r;
    c.last = r;
    c.valid = true;
    return r;
}
int32_t __cdecl countdown_sigma(int32_t *p) { return shadow_countdown(g_shadow_d8c, p, g_sigma, false); }
int32_t __cdecl countdown_call(int32_t *p) { return shadow_countdown(g_shadow_d88, p, g_call_step, true); }
// The reset key's loop: h = min(s, 2R) 60ths left, ceil(h / 1.05) iterations of 1 - (1 - k)^(h / n).
float reset_iterations() {
    g_reset_f = g_reset_k;
    const double s = g_frame.s;
    if (!g_d88) return float(g_frame.n);
    const int32_t cur = *reinterpret_cast<int32_t *>(g_d88);
    const double r = kNative * ((g_shadow_d88.valid && cur == g_shadow_d88.last) ? g_shadow_d88.value : double(cur));
    if (!(r < s)) return float(g_frame.n);
    const double h = r > 0 ? r : 0;
    const int32_t nh = h > 0 ? int32_t(std::ceil(h / 1.05 - 1e-9)) : 0;
    if (nh <= 0) return 0;
    const double sig = h / nh, k = fb(g_reset_bits);
    g_reset_f = sig == 1 ? float(k) : float(1 - std::pow(1 - k, sig));
    return float(nh);
}

// Other characters between server updates (0x08CD90): remaining 60ths at +0xF0, stamp +0x162, length +0x164. A fractional
// remainder per segment: move min(s, R) / R, arrive when R <= s, publish ceil(R - s).
struct EntityClock { uintptr_t ent = 0; double remaining = 0; int16_t published = 0; uint16_t stamp = 0, length = 0; uint32_t frame = 0; };
constexpr size_t kClockBits = 12, kClockProbe = 16;
EntityClock g_ent_clocks[size_t(1) << kClockBits];
float g_ent_arrive = 0, g_ent_dec = 0, g_ent_rot = 1;
EntityClock *entity_clock(uintptr_t ent) {
    const size_t mask = (size_t(1) << kClockBits) - 1, home = size_t((uint32_t(ent) * 2654435761u) >> (32 - kClockBits));
    EntityClock *claim = nullptr;
    for (size_t i = 0; i < kClockProbe; ++i) {
        EntityClock &c = g_ent_clocks[(home + i) & mask];
        if (c.ent == ent) return &c;
        if (!claim && (c.ent == 0 || c.frame + 1 < g_ent_frame)) claim = &c;
    }
    return claim;
}
float __cdecl entity_step(uintptr_t ent, int32_t n, int32_t path) {
    g_ent_arrive = 0; g_ent_dec = 0; g_ent_rot = 1;
    if (GetCurrentThreadId() != g_thread || !g_on[Entities] || n <= 0) return float(n);
    const double s = g_frame.s;
    const uint16_t stamp = *reinterpret_cast<uint16_t *>(ent + 0x162), length = *reinterpret_cast<uint16_t *>(ent + 0x164);
    EntityClock *c = entity_clock(ent);
    const double r = !c ? double(n) - double(g_frame.phi)
        : (c->ent == ent && c->published == n && c->stamp == stamp && c->length == length) ? c->remaining : double(n);
    bool arrive;
    int32_t published;
    if (!c) {   // no free clock: the frame's own whole 60ths
        published = n > g_frame.w ? n - g_frame.w : 0;
        arrive = published == 0;
    } else {
        arrive = r - s <= 1e-6;
        const double left = arrive ? 0 : r - s;
        published = arrive ? 0 : int32_t(std::ceil(left - 1e-6));
        *c = EntityClock{ent, left, int16_t(published), stamp, length, g_ent_frame};
    }
    const double h = arrive ? r : s;
    g_ent_arrive = arrive ? float(n) : 0;    // the game snaps when n <= this
    g_ent_dec = float(n - published);        // the game takes this from +0xF0
    g_ent_rot = h == 1 ? 1.f : float((1 - std::pow(0.9375, h)) / 0.0625);   // times the game's 0.0625
    return path == 1 ? float(r) : float(arrive ? s : r);
}

// Weapon trails: ticks carried per trail, the update and its aging only on whole native frames (2 60ths); between, straight
// to the draw. Trail fields: phase +0x14B8, rate +0x14BC, sample high-water +0x14B0.
struct TrailClock { uintptr_t obj = 0; double carry = 0; float phase = 0; int32_t high = 0; uint32_t frame = 0; uint64_t seen = 0; };
constexpr size_t kTrailBits = 8;
TrailClock g_trail_clocks[size_t(1) << kTrailBits];
float g_trail_quantum = 2;
uint32_t g_trail_quantum_frame = UINT32_MAX;
float trail_lifetime_step() { return (g_trail_on && g_trail_quantum_frame == g_ent_frame) ? g_trail_quantum : float(g_frame.w); }
int __cdecl trail_decide(uintptr_t trail) {   // 0 skip, 1 run (g_trail_quantum), 2 the game's own call
    if (GetCurrentThreadId() != g_thread) return 2;
    const float phase = *reinterpret_cast<const float *>(trail + 0x14B8), rate = *reinterpret_cast<const float *>(trail + 0x14BC);
    const int32_t high = *reinterpret_cast<const int32_t *>(trail + 0x14B0);
    const size_t mask = (size_t(1) << kTrailBits) - 1, home = size_t((uint32_t(trail) * 2654435761u) >> (32 - kTrailBits));
    TrailClock *clock = nullptr, *empty = nullptr, *stale = nullptr;
    for (size_t i = 0; i < 16 && !clock; ++i) {
        TrailClock &c = g_trail_clocks[(home + i) & mask];
        if (c.obj == trail) clock = &c;
        else if (!c.obj) { if (!empty) empty = &c; }
        else if (!stale && g_ui_total - c.seen > 60) stale = &c;
    }
    const double first = (std::max)(kNative, g_frame.s);
    if (!clock) {
        if (!empty && !stale) { g_trail_quantum = float(g_frame.w); g_trail_quantum_frame = g_ent_frame; return 2; }
        clock = empty ? empty : stale;
        *clock = TrailClock{trail, first, phase, high, g_ent_frame, g_ui_total};
    } else if (phase < clock->phase - 1e-5f * (std::max)(1.f, std::fabs(clock->phase)) || high < clock->high) {
        clock->carry = first;   // a reused object: started again
        clock->frame = g_ent_frame;
    }
    if (clock->frame != g_ent_frame) { clock->frame = g_ent_frame; clock->carry += g_frame.s; }
    clock->seen = g_ui_total;
    clock->high = high;
    clock->phase = phase;
    if (clock->carry + 1e-9 < kNative) return 0;
    const double quantum = g_frame.s + 1e-9 >= kNative ? std::floor(clock->carry + 1e-9) : kNative * std::floor(clock->carry / kNative + 1e-9);
    clock->carry = (std::max)(0.0, clock->carry - quantum);
    g_trail_quantum = float(quantum);
    g_trail_quantum_frame = g_ent_frame;
    const float after = float(double(phase) + double(g_trail_quantum) * double(rate));
    if (after > phase) clock->phase = after;
    return 1;
}

// Cutscene moves (MoveTo, MoveMode2, SMove): 0 between native frame boundaries, a native frame's worth at one; every frame
// once frames average more than a native frame. A non-player actor that has not moved for 15 pulses (about half a second)
// is given 2, 3 ... times the step, up to 20 60ths (a high frame rate leaves some short of their mark).
struct EventPace { double carry = 0, real = 0, avg = 0; bool slow = false; };
EventPace g_event_pace;
float event_move_step(EventPace &p, double s, double move) {
    if (!(s > 0)) s = 0;
    if (!(move > 0)) { p.carry += s; return 0; }
    const double speed = s / move, pulse = std::floor(kNative * speed + 1e-9);
    p.avg = p.avg > 0 ? p.avg + (move - p.avg) / 16 : move;
    if (p.avg >= (p.slow ? 2.015 : 2.03)) {
        p.slow = true;
        const double owed = p.carry + s;
        double whole = std::floor(owed + 1e-9);
        if (whole < pulse) whole = owed + 1e-9 >= pulse / 2 ? pulse : 0;
        p.carry = owed - whole;
        return float(whole);
    }
    if (p.slow) { p.slow = false; p.real = kNative - move / 2; p.carry = speed * p.real + (std::max)(0.0, p.carry); }
    const double end = p.real + move;
    if (end + 1e-9 < kNative) { p.real = end; p.carry += s; return 0; }
    const double crossed = std::floor(end / kNative + 1e-9), after = (std::max)(0.0, end - crossed * kNative);
    const double share = (std::min)(1.0, (std::max)(0.0, (move - after) / move)), owed = p.carry + s * share;
    p.carry = s - s * share;
    const double shift = 0.03 * (0.5 - (std::min)(1.0, after / move)) * move;
    p.real = after + shift;
    p.carry += speed * shift;
    const double whole = std::floor(owed + 1e-9);
    p.carry += (std::max)(0.0, owed - whole);
    return float(whole);
}
struct EventClock { uintptr_t runner = 0; uint32_t frame = 0; uint64_t seen = 0; uint16_t cursor = 0; float pos[3] = {}; int32_t stalls = 0; float value = 0; };
EventClock g_event_clocks[64];
float event_move_value(uintptr_t runner) {
    const float base = g_event_step;
    if (!(base > 0) || !runner) return base;
    EventClock *clock = nullptr, *empty = nullptr, *stale = nullptr;
    for (auto &c : g_event_clocks) {
        if (c.runner == runner) { clock = &c; break; }
        if (!c.runner) { if (!empty) empty = &c; }
        else if (!stale && g_ui_total - c.seen > 60) stale = &c;
    }
    if (clock && clock->frame == g_ent_frame) return clock->value;   // the same move call's later reads
    uint16_t cursor = 0, index = 0;
    uintptr_t actor = 0;
    float pos[3] = {};
    uint8_t head[0x264];   // the runner up to its actor
    const bool ok = read_guarded(runner, head, sizeof head) && (std::memcpy(&cursor, head + 0x256, 2),
        std::memcpy(&index, head + 2, 2), std::memcpy(&actor, head + 0x260, sizeof actor), actor) &&
        read_guarded(actor + 0x140, pos, sizeof pos);
    if (!clock) {
        clock = empty ? empty : stale;
        if (!clock) return base;
        *clock = EventClock{};
        clock->runner = runner;
    } else {
        const bool same = ok && cursor == clock->cursor && std::memcmp(pos, clock->pos, sizeof pos) == 0;
        clock->stalls = same ? clock->stalls + 1 : 0;
    }
    float value = base;
    if (ok && g_player >= 0 && clock->stalls >= 15 && long(index) != g_player) {
        const int32_t level = 1 + (clock->stalls - 15) / 15;
        value = (std::max)(base, (std::min)(20.f, base * float(1 + level)));
    }
    clock->frame = g_ent_frame;
    clock->seen = g_ui_total;
    clock->cursor = cursor;
    std::memcpy(clock->pos, pos, sizeof pos);
    clock->value = value;
    return value;
}
// The target name pulse: a counter whose 16c degrees is the phase of the native frames elapsed (22.5 a cycle).
int32_t glow_counter_for(double frames) {
    double t = std::fmod(frames, 22.5);
    if (t < 0) t += 22.5;
    return (23 * (int32_t(std::floor(t * 2)) % 45)) % 45;
}
// The network icon: each multiple of its period (11 - quality / 10 native frames) crossed advances its phase once.
int32_t __fastcall net_icon_paced(int32_t *icon, int, int32_t base, int32_t quality) {
    if (!base) return 0;
    static const void *obj = nullptr;
    static uint64_t last = 0;
    int32_t period = (std::max)(1, 11 - quality / 10), phase = icon[0x34 / 4];
    if (phase < 0 || phase > 3) phase = 0;
    if (obj == icon && g_ui_total >= last) phase = int32_t((uint64_t(phase) + g_ui_total / period - last / period) % 4);
    obj = icon;
    last = g_ui_total;
    icon[0x34 / 4] = phase;
    return phase + base;
}
// The camera's recovery history: at most one sample per native frame per history.
uint32_t __fastcall history_due(void *h) {
    static const void *obj[4] = {};
    static uint64_t frame[4] = {};
    static int next = 0;
    for (int i = 0; i < 4; ++i) {
        if (obj[i] != h) continue;
        if (frame[i] == g_ui_total) return 0;
        frame[i] = g_ui_total;
        return 1;
    }
    obj[next] = h; frame[next] = g_ui_total; next = (next + 1) % 4;
    return 1;
}
// The camera against a wall: on a frame shorter than native, the test reaches 0.55 past the eye (the snap's 0.5 and a
// margin); the eye is put back on a miss. Not while its recovery would run (hold 0 and four samples in the history).
uint32_t __fastcall obstruction_test(void *world, int, float *start, float *eye, float *hit) {
    using Test = uint32_t(__fastcall *)(void *, int, float *, float *, float *);
    const auto original = reinterpret_cast<Test>(g_segment);
    const uint8_t count = *reinterpret_cast<const uint8_t *>(reinterpret_cast<uintptr_t>(eye) - 0x44 + 0xF0);
    if (*reinterpret_cast<const int32_t *>(g_recovery_hold) == 0 && count >= 4) return original(world, 0, start, eye, hit);
    const float dx = eye[0] - start[0], dy = eye[1] - start[1], dz = eye[2] - start[2], len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!(len > 1e-4f)) return original(world, 0, start, eye, hit);
    const float k = 0.55f / len, saved[3] = {eye[0], eye[1], eye[2]};
    eye[0] += dx * k; eye[1] += dy * k; eye[2] += dz * k;
    const uint32_t result = original(world, 0, start, eye, hit);
    if (!(result & 0xFF)) { eye[0] = saved[0]; eye[1] = saved[1]; eye[2] = saved[2]; }
    return result;
}
// The ground under your character: on a short frame a grounded drop is tiny and the native sweep can miss the floor; then a
// sweep 2 / s as long, taking only its height (no shove: stairs stay climbable).
uint32_t __fastcall ground_sweep(void *world, int, float *from, float *to, float *out) {
    using Sweep = uint32_t(__fastcall *)(void *, int, float *, float *, float *);
    const auto original = reinterpret_cast<Sweep>(g_sweep);
    const float k = g_ground_reach, drop = to[1] - from[1];
    g_ground_reach = 1;
    if (!(k > 1) || !(drop > 0)) return original(world, 0, from, to, out);
    const uint32_t hit = original(world, 0, from, to, out);
    if (hit & 0xFF) return hit;
    const float saved = to[1];
    float deep[3] = {};
    to[1] = from[1] + drop * k;
    const uint32_t deep_hit = original(world, 0, from, to, deep);
    to[1] = saved;
    if (!(deep_hit & 0xFF)) return hit;
    out[0] = to[0]; out[1] = deep[1]; out[2] = to[2];
    return deep_hit;
}
// PlayOnline's connection retries: a record retrying (state 2, count > 0) visited at most 30 times a second.
long __cdecl retry_gate(uintptr_t rec) {
    struct Slot { uintptr_t rec; LONGLONG last; };
    static Slot slots[16] = {};
    static LONGLONG frequency = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    if (!rec) return 1;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const int32_t state = int32_t(word(rec + 0x24)), count = int32_t(word(rec + 0x28));
    const LONGLONG period = frequency / 30;
    Slot *slot = nullptr, *spare = nullptr;
    for (auto &s : slots) {
        if (s.rec == rec) { slot = &s; break; }
        if (!spare && !s.rec) spare = &s;
    }
    if (state == 2 && count > 0 && slot && now.QuadPart >= slot->last && now.QuadPart - slot->last < period - period / 20) return 0;
    if (!slot) slot = spare;
    if (slot) *slot = {rec, now.QuadPart};
    return 1;
}
// The mount's load wait (phase 0xE, to 150) and a Trust's emote weapon hide (to 4): counters the game raises once a drawn
// frame (+0x1CC), raised by the native frames passed instead, a fraction carried per actor.
struct Carry { uintptr_t actor; float carry; uint32_t seen; };
Carry g_carries[16] = {};
uint32_t g_carry_stamp = 0;
int32_t counter_advance(uintptr_t actor, int32_t end, uint8_t phase) {
    if (!actor) return 0;
    int32_t counter = int32_t(word(actor + 0x1CC)), next;
    bool on = g_counter_on != 0;
    if (on && phase) on = *reinterpret_cast<const uint8_t *>(actor + 0x1BC) == phase;
    if (!on) next = counter < 0x7FFFFFFF ? counter + 1 : counter;
    else if (counter >= end) { for (auto &c : g_carries) if (c.actor == actor) c = {}; next = counter; }
    else {
        const uint32_t stamp = ++g_carry_stamp;
        Carry *mine = nullptr, *spare = nullptr, *oldest = nullptr;
        for (auto &c : g_carries) {
            if (c.actor == actor) { mine = &c; break; }
            if (!c.actor) { if (!spare) spare = &c; }
            else if (!oldest || stamp - c.seen > stamp - oldest->seen) oldest = &c;
        }
        if (!mine && !spare && oldest && stamp - oldest->seen >= 32) spare = oldest;
        if (!mine && spare) *spare = {actor, 0, stamp}, mine = spare;
        int32_t add = 1;
        if (mine) {
            mine->seen = stamp;
            float total = (std::min)(10.f, (std::max)(0.f, mine->carry + g_native_real / float(kNative)));
            const float whole = std::floor(total);
            mine->carry = total - whole;
            add = int32_t(whole);
        }
        next = counter + (std::min)(add, end - counter);
        if (next >= end) for (auto &c : g_carries) if (c.actor == actor) c = {};
    }
    std::memcpy(reinterpret_cast<void *>(actor + 0x1CC), &next, 4);
    return next;
}
int32_t __cdecl mount_counter(uintptr_t actor) { return counter_advance(actor, 150, 0x0E); }
int32_t __cdecl emote_counter(uintptr_t actor) { return counter_advance(actor, 4, 0); }
// Cloth wind gusts (0x188A50): each call resamples the strength (+0x134) while a gust blows (+0x140), else decays it by
// 0.01; run for the native frames passed (0: the routine leaves at once).
int32_t __cdecl wind_gust_step(uintptr_t env) {
    const int32_t n = !g_gust_on ? 1 : g_native_real >= float(kNative) ? int32_t(g_native_real / float(kNative)) : 0;
    if (!env || n <= 0) return 0;
    if (word(env + 0x140)) return 1;
    float s;
    std::memcpy(&s, reinterpret_cast<const void *>(env + 0x134), 4);
    for (int32_t i = 0; i < n; ++i) { s -= fb(kBits001); if (s < 0) s = 0; }   // as the game's fld; fsub; fst, bit for bit
    std::memcpy(reinterpret_cast<void *>(env + 0x134), &s, 4);
    return 0;
}

// ---- The answers by kind -----------------------------------------------------------------------------------------------
enum : uint8_t { W, S, N, Reset, EntArrive, EntDec, EntRot, Trail, EventMoveKind, NativeReal, EventTimer, MoveS, EffectsKind };
float gravity_step(uintptr_t actor) {   // your character's gravity, every frame; arms the ground sweep's reach
    const float s = g_move_real ? float(g_frame.s) : float(g_frame.w);
    float fall = 1;
    const bool grounded = read_guarded(actor + 0xF4, &fall, 4) && fall == 0;
    g_ground_reach = (g_move_real && grounded && s > 0 && s < float(kNative)) ? float(kNative) / s : 1.f;
    return s;
}
float special(uint8_t kind, uintptr_t esi) {
    switch (kind) {
    case Reset: return reset_iterations();
    case EntArrive: return g_ent_arrive;
    case EntDec: return g_ent_dec;
    case EntRot: return g_ent_rot;
    case Trail: return trail_lifetime_step();
    case EventMoveKind: return event_move_value(esi);
    case EventTimer: return g_event_step;   // SMove's countdown: native steps, never the stall help
    case NativeReal: return g_native_real;
    case MoveS: return gravity_step(esi);
    case EffectsKind: return g_on[Effects] ? float(g_frame.s) + 1.f / 1024 : float(g_frame.w);   // the countdown's own step
    default: return float(g_frame.w);
    }
}
struct Entry { uintptr_t ret; uint8_t kind, group; };
std::vector<Entry> g_entries;   // sorted by return address; written once, before the tick functions answer
}   // namespace

float __cdecl smooth_tick(uintptr_t ret, uintptr_t esi) {
    const auto at = std::lower_bound(g_entries.begin(), g_entries.end(), ret, [](const Entry &e, uintptr_t r) { return e.ret < r; });
    uint8_t kind = W;
    if (at != g_entries.end() && at->ret == ret) { if (g_on[at->group]) kind = at->kind; }
    else if (ret >= g_self_lo && ret < g_self_hi && g_on[Motion]) kind = S;   // XIris's own characters: as the game's motion
    if (kind >= Reset && GetCurrentThreadId() != g_thread) kind = W;          // a routine's own answer only on the game's thread
    const float whole = float(g_frame.w);
    if (ret == g_eb0_ret && ret) g_web0 = whole;   // the effects engine's whole-60th copy, for its three truncating readers
    return kind == W ? whole : kind == S ? float(g_frame.s) : kind == N ? float(g_frame.n) : special(kind, esi);
}
bool smooth_move_real() { return g_move_real; }
void smooth_tick_entry(uintptr_t tick, uintptr_t entry) { if (g_accessor == tick) g_accessor = entry; }

namespace {
// ---- Stubs: each keeps what the code it replaced kept ----------------------------------------------------------------
// The camera's factor calls (`push K; push vec; call helper`): K replaced by its conversion when it is the game's own factor.
__declspec(naked) void scale_stub_lookat() {
    __asm {
        mov eax, dword ptr [g_lookat_bits]
        cmp dword ptr [esp + 8], eax
        jne pass
        mov eax, dword ptr [g_lookat_k]
        mov dword ptr [esp + 8], eax
    pass:
        jmp dword ptr [g_scale]
    }
}
__declspec(naked) void scale_stub_first() {
    __asm {
        mov eax, dword ptr [g_first_bits]
        cmp dword ptr [esp + 8], eax
        jne pass
        mov eax, dword ptr [g_first_k]
        mov dword ptr [esp + 8], eax
    pass:
        jmp dword ptr [g_scale]
    }
}
__declspec(naked) void scale_stub_reset() {
    __asm {
        mov eax, dword ptr [g_reset_bits]
        cmp dword ptr [esp + 8], eax
        jne pass
        mov eax, dword ptr [g_reset_f]
        mov dword ptr [esp + 8], eax
    pass:
        jmp dword ptr [g_scale]
    }
}
__declspec(naked) void scale_stub_recenter() {
    __asm {
        mov eax, dword ptr [g_recenter_bits]
        cmp dword ptr [esp + 0Ch], eax
        jne pass
        mov eax, dword ptr [g_recenter_k]
        mov dword ptr [esp + 0Ch], eax
    pass:
        jmp dword ptr [g_scale_out]
    }
}
__declspec(naked) void scale_stub_model() {
    __asm {
        mov eax, dword ptr [g_model_bits]
        cmp dword ptr [esp + 8], eax
        jne pass
        mov eax, dword ptr [g_model_k]
        mov dword ptr [esp + 8], eax
    pass:
        jmp dword ptr [g_scale]
    }
}
// The head turn's blend (`push t; push from; push to; push out; call blend`): t is its fourth argument.
__declspec(naked) void lerp_stub_head() {
    __asm {
        mov eax, dword ptr [g_head_bits]
        cmp dword ptr [esp + 10h], eax
        jne pass
        mov eax, dword ptr [g_head_k]
        mov dword ptr [esp + 10h], eax
    pass:
        jmp dword ptr [g_lerp]
    }
}
// The map's fade step `mov dl,[esi+0A4h]` (only dl is read after it): the step times the frame's whole 60ths, at most 255.
__declspec(naked) void map_fade_stub() {
    __asm {
        push eax
        movzx eax, byte ptr [esi + 0A4h]
        imul eax, dword ptr [g_fade_w]
        cmp eax, 255
        jbe fits
        mov eax, 255
    fits:
        mov dl, al
        pop eax
        ret
    }
}
// A six-byte `fmul [K]` as `call stub; nop`; sig 1 runs that fmul. eax, ecx, edx kept; d at the caller's [esp+14h].
__declspec(naked) void rot_stub() {
    __asm {
        cmp byte ptr [g_one], 0
        je slow
        fmul dword ptr [g_k005]
        ret
    slow:
        push eax
        push ecx
        push edx
        sub esp, 8
        fstp qword ptr [esp]
        call rot_factor
        add esp, 8
        pop edx
        pop ecx
        pop eax
        ret
    }
}
// The 6..100 spring keeps the game's `fmul [0.012]` and replaces the seven bytes after it (`fstp [esp]; lea eax,[esp+2Ch]`).
// The loop's beyond-100 branch jumps to the same place with its own factor applied: the game's test of d is run again.
__declspec(naked) void spring_stub() {
    __asm {
        cmp byte ptr [g_one], 0
        je slow
    displaced:
        fstp dword ptr [esp + 4]
        lea eax, [esp + 30h]
        ret
    slow:
        fld dword ptr [esp + 18h]
        fcomp dword ptr [g_spring_far]
        fnstsw ax
        test ah, 41h
        jz displaced
        fdiv dword ptr [g_k0012]
        push eax
        push ecx
        push edx
        push dword ptr [esp + 24h]
        sub esp, 8
        fstp qword ptr [esp]
        call spring_factor
        add esp, 0Ch
        pop edx
        pop ecx
        pop eax
        jmp displaced
    }
}
__declspec(naked) void push_stub() {
    __asm {
        cmp byte ptr [g_one], 0
        je slow
        fmul dword ptr [g_km0125]
        ret
    slow:
        push eax
        push ecx
        push edx
        push dword ptr [esp + 24h]
        sub esp, 8
        fstp qword ptr [esp]
        call push_factor
        add esp, 0Ch
        pop edx
        pop ecx
        pop eax
        ret
    }
}
// The auto-rotate hold (`mov eax,[D8C]; dec eax; mov [D8C],eax`): eax the new value, SF for the game's `jns`.
__declspec(naked) void d8c_stub() {
    __asm {
        push ecx
        push edx
        push dword ptr [g_d8c]
        call countdown_sigma
        add esp, 4
        pop edx
        pop ecx
        test eax, eax
        ret
    }
}
// The reset-camera counter (`dec dword ptr [D88]`), down by s / 2 a call.
__declspec(naked) void d88_stub() {
    __asm {
        push ecx
        push edx
        push dword ptr [g_d88]
        call countdown_call
        add esp, 4
        pop edx
        pop ecx
        ret
    }
}
// The heading loops' step call: the caller's k at its [esp+14h] converted, then the game's step.
__declspec(naked) void heading_stub() {
    __asm {
        cmp byte ptr [g_one], 0
        jne go
        push ecx
        push edx
        lea eax, [esp + 20h]
        push eax
        call convert_k
        add esp, 4
        pop edx
        pop ecx
    go:
        jmp dword ptr [g_accessor]
    }
}
// Other characters, path 1 (`movsx ebp,word [esi+F0h]; mov [esp+18h],ebp` as `call ent_stub1` + NOPs; its `fild` a `fld`):
// [esp+18h] = the divisor, ebp = n. Path 2 (`movsx ecx,ax; mov [esp+18h],ecx; fild`): ST0 = the divisor, ecx = [esp+18h] = n.
__declspec(naked) void ent_stub1() {
    __asm {
        push eax
        push ecx
        push edx
        movsx ebp, word ptr [esi + 0F0h]
        push 1
        push ebp
        push esi
        call entity_step
        add esp, 0Ch
        fstp dword ptr [esp + 28h]
        pop edx
        pop ecx
        pop eax
        ret
    }
}
__declspec(naked) void ent_stub2() {
    __asm {
        push eax
        push edx
        movsx ecx, ax
        push 2
        push ecx
        push esi
        call entity_step
        add esp, 0Ch
        movsx ecx, word ptr [esi + 0F0h]
        mov dword ptr [esp + 24h], ecx
        pop edx
        pop eax
        ret
    }
}
// The target name pulse's frame-counter call.
__declspec(naked) void glow_stub() {
    __asm {
        cmp byte ptr [g_glow_on], 0
        je original
        mov eax, dword ptr [g_glow_counter]
        ret
    original:
        jmp dword ptr [g_counter_fn]
    }
}
__declspec(naked) void net_icon_stub() {
    __asm {
        cmp byte ptr [g_net_icon_on], 0
        je original
        push dword ptr [esp + 8]
        push dword ptr [esp + 8]
        call net_icon_paced
        ret 8
    original:
        jmp dword ptr [g_net_icon]
    }
}
__declspec(naked) void history_stub() {
    __asm {
        cmp byte ptr [g_history_on], 0
        je original
        push ecx
        call history_due
        pop ecx
        test eax, eax
        jz skip
    original:
        jmp dword ptr [g_history]
    skip:
        ret 8
    }
}
__declspec(naked) void obstruction_stub() {
    __asm {
        cmp byte ptr [g_obstruction_on], 0
        je original
        push dword ptr [esp + 12]
        push dword ptr [esp + 12]
        push dword ptr [esp + 12]
        call obstruction_test
        ret 12
    original:
        jmp dword ptr [g_segment]
    }
}
__declspec(naked) void ground_sweep_stub() {
    __asm {
        push dword ptr [esp + 12]
        push dword ptr [esp + 12]
        push dword ptr [esp + 12]
        call ground_sweep
        ret 12
    }
}
// The trail update's step call: ESI the trail; skip goes straight to the draw tail, dropping only our return address.
__declspec(naked) void trail_stub() {
    __asm {
        cmp byte ptr [g_trail_on], 0
        je client
        push ecx
        push edx
        push esi
        call trail_decide
        add esp, 4
        pop edx
        pop ecx
        cmp eax, 1
        je run
        ja client
        add esp, 4
        jmp dword ptr [g_trail_tail]
    run:
        fld dword ptr [g_trail_quantum]
        ret
    client:
        jmp dword ptr [g_accessor]
    }
}
__declspec(naked) void retry_stub() {
    __asm {
        cmp byte ptr [g_on + ConnectionRetry], 0
        je original
        push dword ptr [esp + 4]
        call retry_gate
        add esp, 4
        test eax, eax
        jz skip
    original:
        jmp dword ptr [g_job_walker]
    skip:
        xor eax, eax
        ret
    }
}
// The mount's load wait (`inc eax; mov [esi+1CCh],eax`, 7 bytes); a Trust's emote hide (`inc ecx; test bl,bl;
// mov [esi+1CCh],ecx`, 9 bytes: the game's `je` reads the flags of `test bl,bl`, run last).
__declspec(naked) void mount_stub() {
    __asm {
        push ecx
        push edx
        push esi
        call mount_counter
        add esp, 4
        pop edx
        pop ecx
        ret
    }
}
__declspec(naked) void emote_stub() {
    __asm {
        push esi
        call emote_counter
        add esp, 4
        mov ecx, eax
        test bl, bl
        ret
    }
}
// Cloth wind gusts (`mov eax,[esi+140h]; test eax,eax; je`, 10 bytes): 0 leaves through the routine's own epilogue
// (`push ecx; push esi` at its start), else the game's resample follows.
__declspec(naked) void gust_stub() {
    __asm {
        push ecx
        push edx
        push esi
        call wind_gust_step
        add esp, 4
        pop edx
        pop ecx
        test eax, eax
        jz done
        ret
    done:
        add esp, 4
        pop esi
        pop ecx
        ret
    }
}

// ---- Where each routine is (the game's own code, found by pattern; TrueFPS's table, its RVAs as comments) --------------
enum class Kind : uint8_t {
    SwapImm,      // `D8 0D/25/1D/15` or `D9 05` imm32: the float operand's address swapped for one of ours (4 bytes, atomic)
    CallToStub,   // `E8 rel32`: the call's target swapped for a stub (4 bytes, atomic)
    ReplaceCall,  // `length` bytes as `call stub` + NOPs
    ReplaceFld,   // `D9 8x B0 0E 00 00` as `D9 05 <ours>`
    Byte,         // the first byte as `new_byte`
    Disp8,        // a `jle disp8`'s displacement as `new_byte` (the original in float2_bits)
};
enum class Target : uint8_t { None, Scale, ScaleOut, StepAccessor, FrameCounter, NetIconFn, HistoryWriter, SegmentTest, TrailStep, JobWalker, Sweep, Lerp };
enum class Global : uint8_t { None, D8C, D88, EffectsObj };
enum class Band : uint8_t { Exact, UnitPositive, UnitNegative };
struct SiteSpec {
    const char *name, *locator;
    int8_t locator_offset;
    const char *context;
    int8_t context_offset;
    Kind kind;
    uint8_t length;
    int8_t float_at;          // the imm32 at site + float_at names a float that must hold float_bits (0: none)
    uint32_t float_bits;
    int8_t float2_at;
    uint32_t float2_bits;
    Target target;
    Global global;
    int8_t global_at;
    void (*stub)();
    float *slot;
    float *constant_copy;     // our copy of the game's constant the stub uses (a retuned one is followed)
    uint8_t new_byte;
    Band band;
    int8_t context_float_at;  // a pushed factor at site + this, copied to *context_bits (0: none)
    uint32_t *context_bits;
};
constexpr const char *kLocLookAt = "E8 ?? ?? ?? ?? 8D 84 24 A0 00 00 00 8D 4C 24 70";
constexpr const char *kLocMoved = "D8 1D ?? ?? ?? ?? DF E0 25 00 41 00 00 75 09 C6 86 F8 00 00 00 01";
constexpr const char *kLocSoundFloor = "E8 ?? ?? ?? ?? D8 AE 10 01 00 00 D8 1D ?? ?? ?? ?? DF E0 F6 C4 05 7A 11 E8";
constexpr const char *kLocSkeletonFloor = "E8 ?? ?? ?? ?? D8 AB 10 01 00 00 D8 1D ?? ?? ?? ?? DF E0 F6 C4 05 7A 11 E8";
constexpr const char *kLocGravity = "E8 ?? ?? ?? ?? D8 0D ?? ?? ?? ?? 8D 54 24 20 8D 84 24 8C 00 00 00 52 50 D9 5C 24 34";
constexpr const char *kLocSoundGrace = "D9 86 E4 01 00 00 D8 25 ?? ?? ?? ?? D9 9E E4 01 00 00";
constexpr const char *kLocJobWalk = "A1 ?? ?? ?? ?? 8D 74 07 04 8A 44 07 05 84 C0 74 2C 56 E8 ?? ?? ?? ?? 83 C4 04 85 C0 74 1E 8B 4E 04";
constexpr const char *kLocMountWait = "3D 96 00 00 00 72 18 8B 86 A0 00 00 00 89 A8 9C 05 00 00 C7 86 CC 01 00 00 97 00 00 00 EB 24 40 89 86 CC 01 00 00 8B 8E A4 00 00 00 3B CD 74 13 E8";
constexpr const char *kLocEmoteHide = "8B 8E CC 01 00 00 41 84 DB 89 8E CC 01 00 00 0F 84 ?? ?? ?? ?? 8B 96 C8 01 00 00 8B 8E A0 00 00 00 52 8B 96 C4 01 00 00";
constexpr const char *kLocPreviewYaw = "D8 25 ?? ?? ?? ?? EB 06 D8 05 ?? ?? ?? ?? D9 5C 24 40 8B 4C 24 40";
constexpr const char *kLocPreviewPitch = "D8 25 ?? ?? ?? ?? EB 06 D8 05 ?? ?? ?? ?? D9 5C 24 40 8B 44 24 40";
constexpr const char *kLocPreviewCamera = "D9 E1 DD 5C 24 14 E8 ?? ?? ?? ?? D8 0D ?? ?? ?? ?? DC 5C 24 14 DF E0 F6 C4 05 7A 26 D9 44 24 08 D8 1D ?? ?? ?? ?? D9 46 44";
constexpr const char *kLocWindGust =
    "8B 86 40 01 00 00 85 C0 74 29 E8 ?? ?? ?? ?? 99 F7 BE 3C 01 00 00 03 96 38 01 00 00 89 54 24 04 DB 44 24 04 "
    "D8 0D ?? ?? ?? ?? D9 9E 34 01 00 00 5E 59 C3 D9 86 34 01 00 00 D8 25 ?? ?? ?? ?? D9 96 34 01 00 00 "
    "D8 1D ?? ?? ?? ?? DF E0 F6 C4 05 7A 0A C7 86 34 01 00 00 00 00 00 00 5E 59 C3";
constexpr const char *kCtxWindGust = "51 56 8B F1 E8 ?? ?? ?? ?? D8 AE 44 01 00 00 D9 96 44 01 00 00";
constexpr const char *kLocTrail = "8B 86 C0 14 00 00 85 C0 74 04 8B 28 EB 02 33 ED E8 ?? ?? ?? ?? D8 8E BC 14 00 00";
constexpr const char *kLocGlow = "E8 ?? ?? ?? ?? C1 E0 04 99 B9 68 01 00 00 89 6C 24 10 F7 F9";
constexpr const char *kLocVis = "8B BE F0 09 00 00 E8 ?? ?? ?? ?? 25 03 00 00 80 79 05 48 83 C8 FC 40 3B C7";
constexpr const char *kLocRenderX = "D8 0D ?? ?? ?? ?? 83 C4 0C D9 5C 24 10 D9 44 24 14";
constexpr const char *kLocLightBlend = "D8 0D ?? ?? ?? ?? D9 54 24 10 D8 1D ?? ?? ?? ?? DF E0 25 00 01 00 00 75 08 C7 44 24 10 00 00 80 3F";
constexpr const char *kLocShadowFirst = "C7 46 08 00 00 00 00 E8 ?? ?? ?? ?? D8 0D ?? ?? ?? ?? D9 54 24 18 D8 1D";
constexpr const char *kLocShadowSecond = "50 E8 ?? ?? ?? ?? 83 C4 10 E8 ?? ?? ?? ?? D8 0D ?? ?? ?? ?? D9 54 24 18 D8 1D";
constexpr const char *kLocZoomReturn =   // the trailing default zoom distance wildcarded: other tools retune it
    "E8 ?? ?? ?? ?? D8 2D ?? ?? ?? ?? D8 0D ?? ?? ?? ?? D9 5C 24 10 D9 05 ?? ?? ?? ?? D8 5C 24 10 DF E0 F6 C4 05 7A 2A "
    "D9 44 24 10 D8 1D ?? ?? ?? ?? DF E0 F6 C4 05 7A 19 C7 44 24 10 ?? ?? ?? ??";
// Beyond TrueFPS (the 0x... comments: one client build's RVAs).
constexpr const char *kLocApproach = "83 EC 2C 56 57 8B F1 E8 ?? ?? ?? ?? D9 5C 24 08 D9 86 08 01 00 00 D8 64 24 08 8D 4C 24 18";
constexpr const char *kLocMapOpen = "D8 86 E4 00 00 00 D9 9E C4 00 00 00 E8 ?? ?? ?? ?? D8 8E D4 00 00 00 33 C0 8A 86 D8 00 00 00";
constexpr const char *kLocModelTick = "E8 ?? ?? ?? ?? D9 54 24 0C D8 1D ?? ?? ?? ?? DF E0 25 00 41 00 00 0F 85 ?? ?? ?? ?? 57 8D BE 44 07 00 00";
constexpr const char *kLocModelFactor = "8D 44 24 14 68 ?? ?? ?? ?? 50 E8 ?? ?? ?? ?? 8D 4C 24 1C 51 57 E8";
constexpr const char *kLocHeadTick = "E8 ?? ?? ?? ?? D9 54 24 10 D8 1D ?? ?? ?? ?? DF E0 25 00 41 00 00 75 ?? 8D 4C 24 1C 68";
constexpr const char *kLocHeadBlend = "68 ?? ?? ?? ?? 8D 94 24 84 00 00 00 51 8D 44 24 24 52 50 E8 ?? ?? ?? ?? 8D 4C 24 2C 51 E8";
#define XI_SLIDE "DB 44 24 14 D8 0D ?? ?? ?? ?? D8 15 ?? ?? ?? ?? DF E0 F6 C4 05 7A 26 D8 15 ?? ?? ?? ?? DF E0 25 00 41 00 00 75 17 " \
                 "66 3B D9 74 12 DD D8 7E 08 D9 05 ?? ?? ?? ?? EB 06 D9 05 ?? ?? ?? ?? E8 ?? ?? ?? ?? "
constexpr const char *kLocSlideX = XI_SLIDE "03 C3", *kLocSlideY = XI_SLIDE "03 D8";   // (x adds bx, y into bx)
#undef XI_SLIDE
constexpr const char *kLocMapFade = "8A 96 A4 00 00 00 8B FA 81 E7 FF 00 00 00 3B CF";
constexpr SiteSpec kSites[] = {
    // 0 the look-at follow loop (0x1F5D9)
    {"look-at factor call", kLocLookAt, 0, "68 ?? ?? ?? ?? 52", -6, Kind::CallToStub, 5, 0, 0, 0, 0, Target::Scale, Global::None, 0, &scale_stub_lookat, nullptr, nullptr, 0, Band::Exact, -5, &g_lookat_bits},
    // 1 the recenter loop (0x1F6D1)
    {"recenter factor call", "E8 ?? ?? ?? ?? 8D 44 24 34 8D 4C 24 34 50 55 51", 0, "68 ?? ?? ?? ?? 8D 54 24 2C 51 52", -11, Kind::CallToStub, 5, 0, 0, 0, 0, Target::ScaleOut, Global::None, 0, &scale_stub_recenter, nullptr, nullptr, 0, Band::Exact, -10, &g_recenter_bits},
    // 2-9 the eye follow loop (0x1FA55 ...)
    {"eye hold countdown", "D8 25 ?? ?? ?? ?? D9 15 ?? ?? ?? ?? D8 1D ?? ?? ?? ?? DF E0", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits1, 0, 0, Target::None, Global::None, 0, nullptr, &g_sigma, nullptr, 0, Band::Exact, 0, nullptr},
    {"eye auto-rotate hold", "A1 ?? ?? ?? ?? 48 A3 ?? ?? ?? ?? 79 0C C7 05 ?? ?? ?? ?? 00 00 00 00", 0, nullptr, 0, Kind::ReplaceCall, 11, 0, 0, 0, 0, Target::None, Global::D8C, 1, &d8c_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    {"eye auto-rotate factor", "D8 0D ?? ?? ?? ?? D9 1C 24 50 51 E8 ?? ?? ?? ??", 0, nullptr, 0, Kind::ReplaceCall, 6, 2, kBits005, 0, 0, Target::None, Global::None, 0, &rot_stub, nullptr, &g_k005, 0, Band::UnitPositive, 0, nullptr},
    {"eye spring beyond 100", "D8 0D ?? ?? ?? ?? EB 24 D9 44 24 10 D8 1D ?? ?? ?? ??", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits05, 0, 0, Target::None, Global::None, 0, nullptr, &g_f05, nullptr, 0, Band::Exact, 0, nullptr},
    {"eye spring 6..100", "D8 0D ?? ?? ?? ?? D9 1C 24 8D 44 24 2C 50 E8 ?? ?? ?? ??", 6, "D9 44 24 10 D8 25 ?? ?? ?? ?? 51", -17, Kind::ReplaceCall, 7, -4, kBits0012, 0, 0, Target::None, Global::None, 0, &spring_stub, nullptr, &g_k0012, 0, Band::UnitPositive, 0, nullptr},
    {"eye push-out", "D8 0D ?? ?? ?? ?? D9 1C 24 50 E8 ?? ?? ?? ?? 8D 4C 24 30", 0, "D9 05 ?? ?? ?? ?? D8 64 24 10 51 8D 44 24 2C", -15, Kind::ReplaceCall, 6, 2, kBitsM0125, 0, 0, Target::None, Global::None, 0, &push_stub, nullptr, &g_km0125, 0, Band::UnitNegative, 0, nullptr},
    {"eye horizontal push x", "D8 0D ?? ?? ?? ?? D9 5C 24 38 D9 44 24 40 D8 C9", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits0125, 0, 0, Target::None, Global::None, 0, nullptr, &g_f0125, nullptr, 0, Band::Exact, 0, nullptr},
    {"eye horizontal push z", "D8 0D ?? ?? ?? ?? D9 5C 24 40 DD D8 E8 ?? ?? ?? ??", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits0125, 0, 0, Target::None, Global::None, 0, nullptr, &g_f0125, nullptr, 0, Band::Exact, 0, nullptr},
    // 10-11 the reset-camera key (0x2017C, 0x201A8)
    {"reset-key factor call", "E8 ?? ?? ?? ?? 8D 94 24 C0 00 00 00 8D 84 24 80 00 00 00", 0, "68 ?? ?? ?? ?? 51", -6, Kind::CallToStub, 5, 0, 0, 0, 0, Target::Scale, Global::None, 0, &scale_stub_reset, nullptr, nullptr, 0, Band::Exact, -5, &g_reset_bits},
    {"reset-key frame counter", "FF 0D ?? ?? ?? ?? 8D 8C 24 F4 00 00 00 E8 ?? ?? ?? ??", 0, nullptr, 0, Kind::ReplaceCall, 6, 0, 0, 0, 0, Target::None, Global::D88, 2, &d88_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    // 12 the lock-on distance (0x205CD)
    {"lock-on factor", "D9 05 ?? ?? ?? ?? D8 C9 D9 C0 DE C3 DE E9 D9 CA", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits025, 0, 0, Target::None, Global::None, 0, nullptr, &g_f025, nullptr, 0, Band::Exact, 0, nullptr},
    // 13-14 the first-person camera (0x2119D, 0x2121F)
    {"first-person look-at call", "E8 ?? ?? ?? ?? 8D 54 24 14 52 56 E8 ?? ?? ?? ??", 0, "68 ?? ?? ?? ?? 51", -6, Kind::CallToStub, 5, 0, 0, 0, 0, Target::Scale, Global::None, 0, &scale_stub_first, nullptr, nullptr, 0, Band::Exact, -5, &g_first_bits},
    {"first-person eye call", "E8 ?? ?? ?? ?? 8D 4C 24 14 51 56 E8 ?? ?? ?? ??", 0, "68 ?? ?? ?? ?? 50", -6, Kind::CallToStub, 5, 0, 0, 0, 0, Target::Scale, Global::None, 0, &scale_stub_first, nullptr, nullptr, 0, Band::Exact, -5, &g_first_bits},
    // 15-17 actors' drawn position (0xC65EE ...)
    {"render position x", kLocRenderX, 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits0125, 0, 0, Target::None, Global::None, 0, nullptr, &g_f0125, nullptr, 0, Band::Exact, 0, nullptr},
    {"render position y", "D8 0D ?? ?? ?? ?? D9 5C 24 14 D9 44 24 18 D8 0D ?? ?? ?? ?? D9 5C 24 18 D9 44 24 3C", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits0125, 0, 0, Target::None, Global::None, 0, nullptr, &g_f0125, nullptr, 0, Band::Exact, 0, nullptr},
    {"render position z", "D8 0D ?? ?? ?? ?? D9 5C 24 18 D9 44 24 3C D8 44 24 10", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits0125, 0, 0, Target::None, Global::None, 0, nullptr, &g_f0125, nullptr, 0, Band::Exact, 0, nullptr},
    // 18-19 actors' heading (0xC6882, 0xC6C64)
    {"heading loop A call", "FF 90 3C 01 00 00 89 44 24 14 DB 44 24 14 D8 0D ?? ?? ?? ?? D9 5C 24 14 E8 ?? ?? ?? ??", 24, "8B 6C 24 14", 0x1C, Kind::CallToStub, 5, 0, 0, 0, 0, Target::StepAccessor, Global::None, 0, &heading_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    {"heading loop B call", "FF 92 3C 01 00 00 89 44 24 14 DB 44 24 14 D8 0D ?? ?? ?? ?? D9 5C 24 14 E8 ?? ?? ?? ??", 24, "8B 6C 24 14", 0x1C, Kind::CallToStub, 5, 0, 0, 0, 0, Target::StepAccessor, Global::None, 0, &heading_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    // 20-21 the walk animation's rate filter (0xC8B36, 0xC8B3E)
    {"animation rate old", "D8 0D ?? ?? ?? ?? D9 C9 D8 0D ?? ?? ?? ?? DE C1 D9 5C 24 04", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits075, 0, 0, Target::None, Global::None, 0, nullptr, &g_q075, nullptr, 0, Band::Exact, 0, nullptr},
    {"animation rate new", "D8 0D ?? ?? ?? ?? DE C1 D9 5C 24 04 8B 06 8B CE", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits025, 0, 0, Target::None, Global::None, 0, nullptr, &g_p025, nullptr, 0, Band::Exact, 0, nullptr},
    // 22-24 the effects engine's three readers of its cached step that truncate it: the whole-60th copy
    {"effects colour fade", "D9 80 B0 0E 00 00 8B F1 0F BF 4F 02 89 4C 24 18", 0, "A1 ?? ?? ?? ??", -12, Kind::ReplaceFld, 6, 0, 0, 0, 0, Target::None, Global::EffectsObj, -11, nullptr, &g_web0, nullptr, 0, Band::Exact, 0, nullptr},
    {"effects +0xD6 A", "D9 81 B0 0E 00 00 D8 05 ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B CF", 0, "8B 0D ?? ?? ?? ??", -6, Kind::ReplaceFld, 6, 0, 0, 0, 0, Target::None, Global::EffectsObj, -4, nullptr, &g_web0, nullptr, 0, Band::Exact, 0, nullptr},
    {"effects +0xD6 B", "D9 81 B0 0E 00 00 D8 05 ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B CE", 0, "8B 0D ?? ?? ?? ?? 66 8B AE D6 00 00 00", -13, Kind::ReplaceFld, 6, 0, 0, 0, 0, Target::None, Global::EffectsObj, -11, nullptr, &g_web0, nullptr, 0, Band::Exact, 0, nullptr},
    // 25-27 other characters' movement (0x8D340 ...; the divisor stub before the fild becomes a fld)
    {"entity path 1 divisor", "0F BF AE F0 00 00 00 89 6C 24 18 E8 ?? ?? ?? ??", 0, nullptr, 0, Kind::ReplaceCall, 11, 0, 0, 0, 0, Target::None, Global::None, 0, &ent_stub1, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    {"entity path 1 fild", "DB 44 24 18 D9 46 24 D8 64 24 2C D8 F1 D9 5E 54", 0, nullptr, 0, Kind::Byte, 4, 0, 0, 0, 0, Target::None, Global::None, 0, nullptr, nullptr, nullptr, 0xD9, Band::Exact, 0, nullptr},
    {"entity path 2 divisor", "0F BF C8 89 4C 24 18 DB 44 24 18 D9 46 24 D8 66 04", 0, nullptr, 0, Kind::ReplaceCall, 11, 0, 0, 0, 0, Target::None, Global::None, 0, &ent_stub2, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    // 28 the target name pulse (0x83197)
    {"target name pulse counter call", kLocGlow, 0, "F6 87 88 00 00 00 04 74 52 33 C9 8A 4E 03 8B E9", -16, Kind::CallToStub, 5, 0, 0, 0, 0, Target::FrameCounter, Global::None, 0, &glow_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    // 29 (the light re-check: XIris tests characters every frame; listed so the table keeps TrueFPS's order, never installed)
    {"light visibility counter call", kLocVis, 6, "25 03 00 00 80 79 05 48 83 C8 FC 40 3B C7 74", 5, Kind::CallToStub, 5, 0, 0, 0, 0, Target::FrameCounter, Global::None, 0, nullptr, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    // 30-34 the movement deadbands, 0.01 and 0.0001 a frame (walking would stop above about 140 frames a second)
    {"movement deadband", "D8 1D ?? ?? ?? ?? DF E0 F6 C4 05 7A 27 8B 16", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits001, 0, 0, Target::None, Global::None, 0, nullptr, &g_f001, nullptr, 0, Band::Exact, 0, nullptr},
    {"facing deadband length", "D8 1D ?? ?? ?? ?? DF E0 25 00 01 00 00 75 5E", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits001, 0, 0, Target::None, Global::None, 0, nullptr, &g_f001, nullptr, 0, Band::Exact, 0, nullptr},
    {"facing deadband z", "D8 1D ?? ?? ?? ?? DF E0 25 00 41 00 00 74 26 D9 44 24 18", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits001, 0, 0, Target::None, Global::None, 0, nullptr, &g_f001, nullptr, 0, Band::Exact, 0, nullptr},
    {"facing deadband x", "D8 1D ?? ?? ?? ?? DF E0 25 00 41 00 00 75 12 D9 44 24 20", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits001, 0, 0, Target::None, Global::None, 0, nullptr, &g_f001, nullptr, 0, Band::Exact, 0, nullptr},
    {"movement deadband fine", "D8 1D ?? ?? ?? ?? DF E0 F6 C4 05 7A 0D C7 44 24 04 00 00 00 00", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits00001, 0, 0, Target::None, Global::None, 0, nullptr, &g_f00001, nullptr, 0, Band::Exact, 0, nullptr},
    // 35-36 the camera's collision gates: 0 on frames shorter than native
    {"camera collision gate", "D8 1D ?? ?? ?? ?? 83 C4 08 5D DF E0 25 00 41 00 00 74 0D A1", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits001, 0, 0, Target::None, Global::None, 0, nullptr, &g_fc001, nullptr, 0, Band::Exact, 0, nullptr},
    {"camera settle gate", "D8 1D ?? ?? ?? ?? 83 C4 08 DF E0 F6 C4 05 7A 16 8D 84 24 D4", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits00001, 0, 0, Target::None, Global::None, 0, nullptr, &g_fc00001, nullptr, 0, Band::Exact, 0, nullptr},
    // 37 the network icon (0x20143C), 38 the camera's history (0x1FF3F), 39 the camera against walls (0x1FF29)
    {"network icon call", "8B 4C 24 18 E8 ?? ?? ?? ?? 8B 5C 24 24 8B 54 24 10 0F BF FD", 4, nullptr, 0, Kind::CallToStub, 5, 0, 0, 0, 0, Target::NetIconFn, Global::None, 0, &net_icon_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    {"camera history call", "6A 01 51 8D 8F BC 00 00 00 E8 ?? ?? ?? ?? E9 ?? ?? ?? ?? A1", 9, nullptr, 0, Kind::CallToStub, 5, 0, 0, 0, 0, Target::HistoryWriter, Global::None, 0, &history_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    {"camera obstruction test", "8B 0D ?? ?? ?? ?? 8D 94 24 8C 00 00 00 8D 6F 44 52 8D 44 24 60 55 50 E8 ?? ?? ?? ?? 84 C0 75 17", 23, nullptr, 0, Kind::CallToStub, 5, 0, 0, 0, 0, Target::SegmentTest, Global::None, 0, &obstruction_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    // 40-42 the zoom returning to its default (0x1F782 ...)
    {"zoom return factor", kLocZoomReturn, 11, nullptr, 0, Kind::SwapImm, 6, 2, kBits025, 0, 0, Target::None, Global::None, 0, nullptr, &g_fz025, nullptr, 0, Band::Exact, 0, nullptr},
    {"zoom return snap low", kLocZoomReturn, 21, nullptr, 0, Kind::SwapImm, 6, 2, kBitsM1, 0, 0, Target::None, Global::None, 0, nullptr, &g_fzlow, nullptr, 0, Band::Exact, 0, nullptr},
    {"zoom return snap high", kLocZoomReturn, 42, nullptr, 0, Kind::SwapImm, 6, 2, kBits1, 0, 0, Target::None, Global::None, 0, nullptr, &g_fzhigh, nullptr, 0, Band::Exact, 0, nullptr},
    // 43 the actor light blend, 44-45 the projected shadow's direction filters: min(k * step, 1) on native's clock
    {"actor light blend", kLocLightBlend, 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits04, 0, 0, Target::None, Global::None, 0, nullptr, &g_fl04, nullptr, 0, Band::Exact, 0, nullptr},
    {"shadow direction first", kLocShadowFirst, 12, nullptr, 0, Kind::SwapImm, 6, 2, kBits004, 0, 0, Target::None, Global::None, 0, nullptr, &g_fl004, nullptr, 0, Band::Exact, 0, nullptr},
    {"shadow direction second", kLocShadowSecond, 14, nullptr, 0, Kind::SwapImm, 6, 2, kBits004, 0, 0, Target::None, Global::None, 0, nullptr, &g_fl004, nullptr, 0, Band::Exact, 0, nullptr},
    // 46 weapon trails (0x1BC9C), 47 the sound start grace (0x3650A)
    {"weapon trail update", kLocTrail, 16, nullptr, 0, Kind::CallToStub, 5, 0, 0, 0, 0, Target::TrailStep, Global::None, 0, &trail_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    {"sound start grace", kLocSoundGrace, 6, nullptr, 0, Kind::SwapImm, 6, 2, kBits1, 0, 0, Target::None, Global::None, 0, nullptr, &g_fsound, nullptr, 0, Band::Exact, 0, nullptr},
    // 48-49 Help Desk polls trunc(step / 2) times; at 0 or 1 60ths its jle would return ECX as a record: to the EAX = 0 exit
    {"help desk poll A zero budget", "8B F8 33 F6 85 FF 7E 18 E8 ?? ?? ?? ?? 85 C0 89 44 24 08 75 11", 6, nullptr, 0, Kind::Disp8, 2, 0, 0, 0, 0x18, Target::None, Global::None, 0, nullptr, nullptr, nullptr, 0x12, Band::Exact, 0, nullptr},
    {"help desk poll B zero budget", "8B F8 33 F6 85 FF 7E 12 E8 ?? ?? ?? ?? 85 C0 75 0D 46 3B F7 7C F2", 6, nullptr, 0, Kind::Disp8, 2, 0, 0, 0, 0x12, Target::None, Global::None, 0, nullptr, nullptr, nullptr, 0x0E, Band::Exact, 0, nullptr},
    // 50 connection retries (0xF1116), 51-52 the mount and emote counters (0x8BA1D, 0x8BE8F)
    {"connection retry pacing", kLocJobWalk, 0x12, nullptr, 0, Kind::CallToStub, 5, 0, 0, 0, 0, Target::JobWalker, Global::None, 0, &retry_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    {"mount load wait", kLocMountWait, 0x1f, nullptr, 0, Kind::ReplaceCall, 7, 0, 0, 0, 0, Target::None, Global::None, 0, &mount_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    {"trust emote weapon hide", kLocEmoteHide, 6, nullptr, 0, Kind::ReplaceCall, 9, 0, 0, 0, 0, Target::None, Global::None, 0, &emote_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    // 53-56 the creation preview camera: 6 degrees on native frame boundaries, none between
    {"preview camera yaw away", kLocPreviewYaw, 0, nullptr, 0, Kind::SwapImm, 6, 2, kBitsSixDeg, 0, 0, Target::None, Global::None, 0, nullptr, &g_six_degree, nullptr, 0, Band::Exact, 0, nullptr},
    {"preview camera yaw towards", kLocPreviewYaw, 8, nullptr, 0, Kind::SwapImm, 6, 2, kBitsSixDeg, 0, 0, Target::None, Global::None, 0, nullptr, &g_six_degree, nullptr, 0, Band::Exact, 0, nullptr},
    {"preview camera pitch away", kLocPreviewPitch, 0, nullptr, 0, Kind::SwapImm, 6, 2, kBitsSixDeg, 0, 0, Target::None, Global::None, 0, nullptr, &g_six_degree, nullptr, 0, Band::Exact, 0, nullptr},
    {"preview camera pitch towards", kLocPreviewPitch, 8, nullptr, 0, Kind::SwapImm, 6, 2, kBitsSixDeg, 0, 0, Target::None, Global::None, 0, nullptr, &g_six_degree, nullptr, 0, Band::Exact, 0, nullptr},
    // 57 cloth wind gusts (0x188AA6; float2 pins the decay's 0.01)
    {"cloth wind gusts", kLocWindGust, 0, kCtxWindGust, -0x56, Kind::ReplaceCall, 10, 0, 0, 0x3B, kBits001, Target::None, Global::None, 0, &gust_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    // 58-60 your character: gravity's walk gate, the ground sweep, the moved flag
    {"player gravity walk gate", "D8 15 ?? ?? ?? ?? 83 C4 20 DF E0 25 00 41 00 00 75 15 D9 44 24 24 D8 D9", 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits001, 0, 0, Target::None, Global::None, 0, nullptr, &g_f001, nullptr, 0, Band::Exact, 0, nullptr},
    {"player gravity ground sweep", "51 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 74 07 C6 86 E0 05 00 00 01", 7, nullptr, 0, Kind::CallToStub, 5, 0, 0, 0, 0, Target::Sweep, Global::None, 0, &ground_sweep_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
    {"player moved flag", kLocMoved, 0, nullptr, 0, Kind::SwapImm, 6, 2, kBits002, 0, 0, Target::None, Global::None, 0, nullptr, &g_f002, nullptr, 0, Band::Exact, 0, nullptr},
    // 61 model actors' turn: the 1/8 a 60th factor call (0xC490B)
    {"model actor turn factor call", kLocModelFactor, 10, "68 ?? ?? ?? ?? 50", -6, Kind::CallToStub, 5, 0, 0, 0, 0, Target::Scale, Global::None, 0, &scale_stub_model, nullptr, nullptr, 0, Band::Exact, -5, &g_model_bits},
    // 62 characters' head turn: the 1/32 a 60th blend call (0x2AD84)
    {"head turn blend call", kLocHeadBlend, 19, nullptr, 0, Kind::CallToStub, 5, 0, 0, 0, 0, Target::Lerp, Global::None, 0, &lerp_stub_head, nullptr, nullptr, 0, Band::Exact, -18, &g_head_bits},
    // 63..68 a window's slide into place, x then y (0x117607, 0x117666): its 5/9 of the way and its least step of one pixel
    {"window slide x share", kLocSlideX, 4, nullptr, 0, Kind::SwapImm, 6, 2, kBitsFiveNinths, 0, 0, Target::None, Global::None, 0, nullptr, &g_slide_k, nullptr, 0, Band::Exact, 0, nullptr},
    {"window slide x least step back", kLocSlideX, 0x2F, nullptr, 0, Kind::SwapImm, 6, 2, kBitsM1, 0, 0, Target::None, Global::None, 0, nullptr, &g_slide_down, nullptr, 0, Band::Exact, 0, nullptr},
    {"window slide x least step on", kLocSlideX, 0x37, nullptr, 0, Kind::SwapImm, 6, 2, kBits1, 0, 0, Target::None, Global::None, 0, nullptr, &g_slide_up, nullptr, 0, Band::Exact, 0, nullptr},
    {"window slide y share", kLocSlideY, 4, nullptr, 0, Kind::SwapImm, 6, 2, kBitsFiveNinths, 0, 0, Target::None, Global::None, 0, nullptr, &g_slide_k, nullptr, 0, Band::Exact, 0, nullptr},
    {"window slide y least step back", kLocSlideY, 0x2F, nullptr, 0, Kind::SwapImm, 6, 2, kBitsM1, 0, 0, Target::None, Global::None, 0, nullptr, &g_slide_down, nullptr, 0, Band::Exact, 0, nullptr},
    {"window slide y least step on", kLocSlideY, 0x37, nullptr, 0, Kind::SwapImm, 6, 2, kBits1, 0, 0, Target::None, Global::None, 0, nullptr, &g_slide_up, nullptr, 0, Band::Exact, 0, nullptr},
    // 69 the map's fade step (0x1EF150)
    {"map fade step", kLocMapFade, 0, nullptr, 0, Kind::ReplaceCall, 6, 0, 0, 0, 0, Target::None, Global::None, 0, &map_fade_stub, nullptr, nullptr, 0, Band::Exact, 0, nullptr},
};
constexpr size_t kSiteCount = sizeof kSites / sizeof kSites[0];
constexpr size_t kSpringSite = 6;

struct EntrySpec { uint32_t rva; uint8_t kind; const char *use; };   // rva: TrueFPS's, relative to the anchor's
struct GroupSpec {
    const char *name;
    uint8_t first, count;
    const char *anchor;
    int8_t anchor_offset;
    uint32_t anchor_rva;
    EntrySpec entries[12];
    uint8_t entry_count;
    const char *marker;   // an optional routine (the hold bar, not in every client): absent when this text is absent too
    const char *skip;     // left out on purpose, and why
};
const GroupSpec kGroupSpecs[kGroups] = {
    {"camera orbit, pitch and zoom", 0, 0, kLocLookAt, 0, 0x1f5d9, {{0x1f024, S, "D8 4C 24 ?? 8B 06"}, {0x1f0f7, S, "D8 4C 24 ?? 8B 16"}, {0x1f834, S, "D8 0D ?? ?? ?? ?? D8 44 24 ??"}, {0x1f884, S, "D8 0D ?? ?? ?? ?? D8 6C 24 ??"}, {0x1f8da, S, "D8 0D ?? ?? ?? ?? D8 44 24 ??"}, {0x1f922, S, "D8 0D ?? ?? ?? ?? D8 6C 24 ??"}}, 6},
    {"camera look-at follow", 0, 1, kLocLookAt, 0, 0x1f5d9, {{0x1f5a7, N, "E8 ?? ?? ?? ?? 85 C0"}}, 1},
    {"camera recenter", 1, 1, "E8 ?? ?? ?? ?? 8D 44 24 34 8D 4C 24 34 50 55 51", 0, 0x1f6d1, {{0x1f670, N, "E8 ?? ?? ?? ?? 85 C0"}, {0x1f716, N, "E8 ?? ?? ?? ?? 3B E8"}}, 2},
    {"camera eye follow", 2, 8, "D8 25 ?? ?? ?? ?? D9 15 ?? ?? ?? ?? D8 1D ?? ?? ?? ?? DF E0", 0, 0x1fa55, {{0x1fa3d, N, "E8 ?? ?? ?? ?? 85 C0"}, {0x1fe81, N, "E8 ?? ?? ?? ?? 3B E8"}}, 2},
    {"camera reset key", 10, 2, "E8 ?? ?? ?? ?? 8D 94 24 C0 00 00 00 8D 84 24 80 00 00 00", 0, 0x2017c, {{0x2014d, Reset, "E8 ?? ?? ?? ?? 85 C0"}}, 1},
    {"camera lock-on distance", 12, 1, "D9 05 ?? ?? ?? ?? D8 C9 D9 C0 DE C3 DE E9 D9 CA", 0, 0x205cd, {{0x205b6, N, "D8 15 ?? ?? ?? ?? DF E0"}}, 1},
    {"first-person camera", 13, 2, "E8 ?? ?? ?? ?? 8D 54 24 14 52 56 E8 ?? ?? ?? ??", 0, 0x2119d, {{0x2118a, N, "E8 ?? ?? ?? ?? 85 C0"}, {0x211c6, N, "E8 ?? ?? ?? ?? 3B F8"}, {0x2120c, N, "E8 ?? ?? ?? ?? 85 C0"}, {0x21248, N, "E8 ?? ?? ?? ?? 3B F8"}}, 4},
    {"actor render position", 15, 3, kLocRenderX, 0, 0xc65ee, {{0xc65bf, N, "D9 54 24 ?? D8 1D ?? ?? ?? ??"}}, 1},
    {"actor heading", 18, 2, "FF 90 3C 01 00 00 89 44 24 14 DB 44 24 14 D8 0D ?? ?? ?? ?? D9 5C 24 14 E8 ?? ?? ?? ??", 24, 0xc6882, {{0xc6887, N, "D9 54 24 ?? D8 1D ?? ?? ?? ??"}, {0xc6c69, N, "D9 54 24 ?? D8 1D ?? ?? ?? ??"}}, 2},
    {"actor fades", 0, 0, kLocRenderX, 0, 0xc65ee, {{0xc76cf, S, "D8 0D ?? ?? ?? ?? D8 44 24 ??"}, {0xc7f18, S, "D8 0D ?? ?? ?? ?? D8 6C 24 ??"}}, 2},
    {"walk animation rate", 20, 2, "D8 0D ?? ?? ?? ?? D9 C9 D8 0D ?? ?? ?? ?? DE C1 D9 5C 24 04", 0, 0xc8b36, {{0xc8acd, S, "D8 4C 24 ?? EB ??"}, {0xc8aec, S, "D8 4C 24 ?? D9 54 24 ??"}}, 2},
    {"motion playback", 0, 0, "D8 05 ?? ?? ?? ?? EB 0C E8 ?? ?? ?? ?? D8 4C 24 10", 0, 0x1a9a3, {{0x1a9b0, S, "D8 4C 24 ?? D8 46 ??"}}, 1},
    {"effects engine", 22, 3, "E8 ?? ?? ?? ?? D9 9E B0 0E 00 00 5F 5E 83 C4 08", 0, 0x6a000, {{0x6a005, S, "D9 9E ?? ?? ?? ?? 5F"}}, 1},
    {"other actors' movement", 25, 3, "0F BF AE F0 00 00 00 89 6C 24 18 E8 ?? ?? ?? ??", 0, 0x8d340, {{0x8d350, EntArrive, "E8 ?? ?? ?? ?? 3B E8"}, {0x8d388, S, "D8 4E ?? D8 07"}, {0x8d394, S, "D8 4E ?? D8 46 ??"}, {0x8d3a2, S, "D8 4E ?? D8 46 ??"}, {0x8d3c3, EntDec, "E8 ?? ?? ?? ?? 66 29 86 ?? ?? ?? ??"}, {0x8d622, S, "D8 4E ?? D8 46 ??"}, {0x8d630, S, "D8 4E ?? D8 46 ??"}, {0x8d63e, S, "D8 4E ?? D8 46 ??"}, {0x8d64c, EntRot, "D8 4E ?? D8 46 ??"}, {0x8d65a, EntRot, "D8 4E ?? D8 46 ??"}, {0x8d668, EntRot, "D8 4E ?? D8 46 ??"}, {0x8d676, EntDec, "E8 ?? ?? ?? ?? 66 29 86 ?? ?? ?? ??"}}, 12},
    {"target name pulse", 28, 1, kLocGlow, 0, 0x83197, {}, 0},
    {"light visibility re-check", 29, 1, kLocVis, 0, 0xcc584, {}, 0, nullptr, "XIris tests characters every frame"},
    {"player movement", 0, 0, "81 EC 88 00 00 00 56 57 8B F1 E8 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? D9 5C 24 20", 0, 0xa7b80, {{0xa7b8f, S, "8B 0D ?? ?? ?? ?? D9 5C 24 ??"}}, 1},
    {"movement deadband", 30, 5, "D8 1D ?? ?? ?? ?? DF E0 F6 C4 05 7A 27 8B 16", 0, 0xc7100, {}, 0},
    {"motion transition fade", 0, 0, "E8 ?? ?? ?? ?? D9 5C 24 04 33 C0 B9 00 00 80 3F", 0, 0x1b5d4, {{0x1b5d9, S, "D9 5C 24 04 33 C0"}}, 1},
    {"camera collision gate", 35, 2, "D8 1D ?? ?? ?? ?? 83 C4 08 5D DF E0 25 00 41 00 00 74 0D A1", 0, 0x20796, {}, 0},
    {"network activity icon", 37, 1, "8B 4C 24 18 E8 ?? ?? ?? ?? 8B 5C 24 24 8B 54 24 10 0F BF FD", 4, 0x20143c, {}, 0},
    {"camera recovery history", 38, 1, "6A 01 51 8D 8F BC 00 00 00 E8 ?? ?? ?? ?? E9 ?? ?? ?? ?? A1", 9, 0x1ff3f, {}, 0},
    {"camera wall contact", 39, 1, "8B 0D ?? ?? ?? ?? 8D 94 24 8C 00 00 00 8D 6F 44 52 8D 44 24 60 55 50 E8 ?? ?? ?? ?? 84 C0 75 17", 23, 0x1ff29, {}, 0},
    {"zoom return", 40, 3, kLocZoomReturn, 11, 0x1f782, {}, 0},
    {"actor light blend and highlight pulse", 43, 1, kLocLightBlend, 0, 0xcb4f2, {{0xcb4f2, S, "D8 0D ?? ?? ?? ?? D9 54 24 ??"}, {0xcbc6d, S, "D8 AF ?? ?? ?? ?? D9 97 ?? ?? ?? ??"}}, 2},
    {"shadow direction", 44, 2, kLocShadowFirst, 12, 0x33ed6, {{0x33ed6, S, "D8 0D ?? ?? ?? ?? D9 54 24 ??"}, {0x33fb0, S, "D8 0D ?? ?? ?? ?? D9 54 24 ??"}}, 2},
    {"cast bar", 0, 0, "E8 ?? ?? ?? ?? D8 6E 18 D9 56 18 D8 1D ?? ?? ?? ?? DF E0 F6 C4", 5, 0x12c17e, {{0x12c17e, S, "D8 6E ?? D9 56 ??"}}, 1},
    {"actor state timer", 0, 0, "E8 ?? ?? ?? ?? D8 6C 24 08 D9 96 20 08 00 00 D8 1D", 5, 0xcaeef, {{0xcaeef, S, "D8 6C 24 ?? D9 96 ?? ?? ?? ??"}}, 1},
    {"world deformation phase", 0, 0, "E8 ?? ?? ?? ?? D8 44 24 10 D8 15 ?? ?? ?? ?? DF E0 25 00 41 00 00", 5, 0x17a4c0, {{0x17a4c0, S, "D8 44 24 ?? D8 15 ?? ?? ?? ??"}}, 1},
    {"weapon trails", 46, 1, kLocTrail, 16, 0x1bc9c, {{0x1c5b4, Trail, "D8 AE C8 14 00 00 8B 86 ?? ?? ?? ??"}}, 1},
    {"cutscene walking", 0, 0, "D9 5C 24 10 0F 84 ?? ?? ?? ?? 8B 96 60 02 00 00 8B 82 68 01 00 00 89 44 24 14 E8 ?? ?? ?? ?? D8 4C 24 14 D8 0D ?? ?? ?? ?? D8 5C 24 10 DF E0 25 00 01 00 00 0F 84 ?? ?? ?? ?? D9 05 ?? ?? ?? ?? D8 74 24 10 8B 86 60 02 00 00 D9 54 24 10",
     0, 0xb2f34, {{0xb2f53, EventMoveKind, "D8 4C 24 14 D8 0D ?? ?? ?? ?? D8 5C 24 10"}, {0xb2fa3, EventMoveKind, "D8 4C 24 14 8B 86 60 02 00 00 D8 0D"}, {0xb2fe6, EventMoveKind, "D8 4C 24 18 8B 86 60 02 00 00 D8 0D"}}, 3},
    {"cutscene moves", 0, 0, "D9 5C 24 10 0F 84 ?? ?? ?? ?? 8B 96 60 02 00 00 8B 82 68 01 00 00 89 44 24 14 E8 ?? ?? ?? ?? D8 4C 24 14 D8 0D ?? ?? ?? ?? D8 5C 24 10 DF E0 25 00 01 00 00 0F 84 ?? ?? ?? ?? D9 05 ?? ?? ?? ?? D8 74 24 10 8B 86 60 02 00 00 8B 88 40 01 00 00",
     0, 0xb328e, {{0xb32ad, EventMoveKind, "D8 4C 24 14 D8 0D ?? ?? ?? ?? D8 5C 24 10"}, {0xb32f5, EventMoveKind, "D8 4C 24 14 8B 86 60 02 00 00 D8 0D"}, {0xb3338, EventMoveKind, "D8 4C 24 18 8B 86 60 02 00 00 D8 0D"}, {0xb337b, EventMoveKind, "D8 4C 24 18 8B 86 60 02 00 00 D8 0D"}}, 4},
    {"cutscene timed moves", 0, 0, "D9 5C 24 10 0F 8E ?? ?? ?? ?? 8B 96 60 02 00 00 8B 82 68 01 00 00 89 44 24 14 E8 ?? ?? ?? ?? D8 4C 24 14 D8 0D ?? ?? ?? ?? D8 5C 24 10 DF E0 25 00 01 00 00 0F 85",
     0, 0xb56d8, {{0xb56f7, EventMoveKind, "D8 4C 24 14 D8 0D ?? ?? ?? ?? D8 5C 24 10"}, {0xb5790, EventTimer, "D8 6C 24 18 E8 ?? ?? ?? ??"}, {0xb5802, EventMoveKind, "D8 4C 24 14 8B 86 60 02 00 00 D8 0D"}, {0xb5845, EventMoveKind, "D8 4C 24 18 8B 86 60 02 00 00 D8 0D"}, {0xb5882, EventMoveKind, "D8 4C 24 18 8B 86 60 02 00 00 D8 0D"}}, 5},
    {"sound start grace", 47, 1, kLocSoundGrace, 6, 0x3650a, {}, 0},
    {"held mouse button repeat", 0, 0, "81 7E 70 00 C0 79 C4 75 0B C7 46 70 00 00 C0 41 5F 5E 59 C3 E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 0F BF C8", 0, 0x1248c8, {{0x1248e1, NativeReal, "E8 ?? ?? ?? ?? 0F BF C8"}}, 1},
    {"help desk polling", 48, 2, "51 56 57 E8 ?? ?? ?? ?? D8 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B F8 33 F6 85 FF 7E 18", 8, 0x2160a8, {{0x2160a8, NativeReal, "D8 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B F8 33 F6 85 FF 7E ??"}, {0x2164c8, NativeReal, "D8 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B F8 33 F6 85 FF 7E ??"}}, 2},
    {"connection retry pacing", 50, 1, kLocJobWalk, 0x12, 0xf1116, {}, 0},
    {"mount and emote counters", 51, 2, kLocMountWait, 0x1f, 0x8ba1d, {}, 0},
    {"creation preview camera", 53, 4, kLocPreviewCamera, 11, 0x24de9d, {{0x24de9d, NativeReal, "D8 0D ?? ?? ?? ?? DC 5C 24 14 DF E0 F6 C4 05 7A 26"}, {0x24df53, NativeReal, "D8 0D ?? ?? ?? ?? DC 5C 24 14 DF E0 F6 C4 05 7A 26"}}, 2},
    {"cloth wind gusts", 57, 1, kLocWindGust, 0, 0x188aa6, {}, 0},
    {"hold bar", 0, 0, "E8 ?? ?? ?? ?? D8 6E 1C D9 56 1C D8 1D ?? ?? ?? ?? DF E0 F6 C4", 5, 0x12cbd4, {{0x12cbd4, S, "D8 6E ?? D9 56 ??"}}, 1, "6D 65 6E 75 20 20 20 20 68 6F 6C 64 74 69 6D 65"},
    {"player gravity", 58, 1, kLocGravity, 0, 0xa5194, {{0xa5199, MoveS, "D8 0D ?? ?? ?? ?? 8D 54 24 20"}}, 1},
    {"effects sound lifetime", 0, 0, kLocSoundFloor, 0, 0x368b6, {{0x368bb, EffectsKind, "D8 AE 10 01 00 00"}, {0x368d3, EffectsKind, "D8 05 ?? ?? ?? ?? D9 9E 10 01 00 00"}}, 2},
    {"effects skeleton lifetime", 0, 0, kLocSkeletonFloor, 0, 0x478bf, {{0x478c4, EffectsKind, "D8 AB 10 01 00 00"}, {0x478dc, EffectsKind, "D8 05 ?? ?? ?? ?? D9 9B 10 01 00 00"}}, 2},
    {"player moved flag", 60, 1, kLocMoved, 0, 0xa5ba9, {}, 0},
    {"player ground sweep", 59, 1, "51 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 74 07 C6 86 E0 05 00 00 01", 7, 0xa52a1, {}, 0},
    // Beyond TrueFPS. A weapon skill's or ability's dash to its target and move to a point (the scheduler's moves; its knockback
    // and slide step a whole 60th a loop, left on whole 60ths).
    {"weapon skill and ability moves", 0, 0, kLocApproach, 12, 0xa9fcc, {{0xa9fcc, S, "D9 5C 24 08 D9 86 08 01 00 00"}, {0xaa1fc, S, "D9 5C 24 08 D9 86 08 01 00 00"}}, 2},
    // The map: opening, zoom (eased and by key), glide and a glide's start (its pan by stick or mouse tests fixed per-frame
    // distances, left on whole 60ths).
    {"map window", 0, 0, kLocMapOpen, 17, 0x1edf51, {{0x1edf51, S, "D8 8E D4 00 00 00 33 C0"}, {0x1ef1b1, S, "D8 0D ?? ?? ?? ?? D8 4C 24 14"},
     {0x1ef1d7, S, "D8 0D ?? ?? ?? ?? D8 0D ?? ?? ?? ??"}, {0x1ef287, S, "D8 0D ?? ?? ?? ?? D9 44 24 14"}, {0x1ef339, S, "D8 0D ?? ?? ?? ?? D8 15 ?? ?? ?? ??"},
     {0x1ef3e3, S, "D8 0D ?? ?? ?? ?? D8 0D ?? ?? ?? ??"}, {0x1efa2c, S, "D8 0D ?? ?? ?? ?? D8 0D ?? ?? ?? ??"}}, 7},
    {"model actors turning", 61, 1, kLocModelTick, 5, 0xc487d, {{0xc487d, N, "D9 54 24 0C D8 1D ?? ?? ?? ?? DF E0"}}, 1},
    {"characters' head turning", 62, 1, kLocHeadTick, 5, 0x2ad5a, {{0x2ad5a, N, "D9 54 24 10 D8 1D ?? ?? ?? ?? DF E0"}}, 1},
    {"window slide", 63, 6, kLocSlideX, 0, 0x117607, {}, 0},
    {"map fade", 69, 1, kLocMapFade, 0, 0x1ef150, {}, 0},
};

constexpr const char *kFtol = "55 8B EC 83 C4 F4 9B D9 7D FE 9B 66 8B 45 FE 80 CC 0C 66 89 45 FC D9 6D FC DF 7D F4 D9 6D FE 8B 45 F4 8B 55 F8 C9 C3";
constexpr const char *kTrailPrologue = "81 EC A4 00 00 00 53 55 56 8B F1 57 8B 86 C0 14 00 00";
constexpr const char *kTrailTail = "8B 86 AC 14 00 00 8B 8E B0 14 00 00 3B C1 7E 06 89 86 B0 14 00 00 85 C0 74 4E";
constexpr const char *kNetIconFn =
    "57 8B 7C 24 08 85 FF 75 06 33 C0 5F C2 08 00 8B 54 24 0C B8 67 66 66 66 F7 EA C1 FA 02 8B C2 53 56 "
    "8B 35 ?? ?? ?? ?? C1 E8 1F 03 D0 BB 0B 00 00 00 8B C6 2B DA 99 F7 FB 46 89 35 ?? ?? ?? ?? 5E 5B 85 D2 75 15 "
    "8B 51 34 42 8B C2 89 51 34 83 F8 04 7C 07 C7 41 34 00 00 00 00 8B 41 34 03 C7 5F C2 08 00";
constexpr const char *kJobWalkerFn =
    "53 56 8B 74 24 0C 57 33 DB 33 FF 8B 46 24 83 F8 03 0F 87 E4 00 00 00 FF 24 85 ?? ?? ?? ?? 8B 46 08 "
    "50 E8 ?? ?? ?? ?? 83 C4 04 84 C0 0F 85 C9 00 00 00 8B 4E 08 51 E8 ?? ?? ?? ?? 8B 46 24 83 C4 04 40 "
    "89 46 24 8B 46 0C 3B C3 75 1F FF 46 24 8B 56 18 52 FF 56 10 83 C4 04 3B C3 89 46 20 7D 49 3D 34 EB "
    "FF FF 75 1B 8B F8 EB 7B FF D0 85 C0 0F 84 86 00 00 00 8B 46 24 40 89 46 24 8B C7 5F 5E 5B C3 3D 01 "
    "F8 FF FF 7C 1B 8B 4E 28 83 F9 32 7D 13 41 50 89 4E 28 E8 ?? ?? ?? ?? 83 C4 04 8B C7 5F 5E 5B C3 8B "
    "F8 50 EB 31 8B 46 24 89 5E 28 40 89 46 24 8B C7 5F 5E 5B C3 8B 46 1C 8B 4E 20 50 51 FF 56 14 8B F8 "
    "83 C4 08 3B FB 74 2E 81 FF 34 EB FF FF 74 0D 3B FB 7D 0B 57 E8 ?? ?? ?? ?? 83 C4 04 3B FB 74 15 8B "
    "56 08 89 5E 28 52 89 5E 24 89 5E 20 E8 ?? ?? ?? ?? 83 C4 04 8B C7 5F 5E 5B C3";
constexpr const char *kSegmentTestFn = "81 C1 78 01 00 00 E9";
constexpr const char *kSweepFn = "8B 44 24 0C 8B 54 24 08 50 8B 44 24 08 52 50 81 C1 78 01 00 00 E8";
constexpr const char *kHistoryFn =
    "55 8B 6C 24 08 57 8B F9 57 55 E8 ?? ?? ?? ?? D8 1D ?? ?? ?? ?? 83 C4 08 DF E0 F6 C4 05 7B 30 53 56 8D 47 24 "
    "BB 03 00 00 00 8D 70 F4 56 50 E8 ?? ?? ?? ?? 83 C4 08 4B 8B C6 75 EE 55 57 E8 ?? ?? ?? ?? 8A 47 34 83 C4 08 FE C0 5E 88 47 34 5B 5F 5D C2 08 00";
constexpr const char *kScaleFn = "8B 44 24 04 D9 44 24 08 D8 08 D9 18 D9 44 24 08 D8 48 04 D9 58 04 D9 44 24 08 D8 48 08 D9 58 08 C3";
constexpr const char *kScaleOutFn = "8B 44 24 08 8B 4C 24 04 D9 44 24 0C D8 08 D9 19 D9 44 24 0C D8 48 04 D9 59 04 D9 44 24 0C D8 48 08 D9 59 08 C3";
// out = a * (1 - t) + b * t, cdecl (out, b, a, t).
constexpr const char *kLerpFn = "D9 05 ?? ?? ?? ?? D8 64 24 10 8B 44 24 0C 8B 4C 24 08 8B 54 24 04 D9 C0 D8 08 D9 44 24 10 D8 09 DE C1 D9 1A "
                                "D9 C0 D8 48 04 D9 44 24 10 D8 49 04 DE C1 D9 5A 04 D8 48 08 D9 44 24 10 D8 49 08 DE C1 D9 5A 08 C3";
constexpr const char *kObstructionHit = "A1 ?? ?? ?? ?? 85 C0 75 22 80 BF F0 00 00 00 04 7C 19";
constexpr const char *kSpringFarTest = "D9 44 24 10 D8 1D ?? ?? ?? ?? DF E0 25 00 41 00 00 75 ??";

// The client image: its code (`text`) and the whole module, which the constants and globals lie in.
struct Image {
    ClientText text;
    uintptr_t lo = 0, hi = 0;
    bool has(uintptr_t a, size_t n) const { return a >= lo && n <= hi - lo && a - lo <= hi - lo - n; }
    bool at(uintptr_t a, const char *pattern) const { return text.matches(a, pattern); }
    uint32_t word(uintptr_t a) const { return native::word(a); }
    bool float_is(uintptr_t imm, uint32_t bits) const { return has(imm, 4) && has(word(imm), 4) && word(word(imm)) == bits; }
};
Image image_of(ClientText text) {
    Image im{text};
    MEMORY_BASIC_INFORMATION m{};
    const uintptr_t base = VirtualQuery(reinterpret_cast<const void *>(text.start), &m, sizeof m) ? reinterpret_cast<uintptr_t>(m.AllocationBase) : 0;
    const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
    if (base && dos->e_magic == IMAGE_DOS_SIGNATURE) {
        const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS32 *>(base + dos->e_lfanew);
        if (nt->Signature == IMAGE_NT_SIGNATURE) { im.lo = base; im.hi = base + nt->OptionalHeader.SizeOfImage; }
    }
    return im;
}

struct Site { uintptr_t at = 0, factor_imm = 0, constant = 0; uint8_t original[16] = {}, patch[16] = {}; bool ok = false; };
struct Found {
    Site sites[kSiteCount];
    bool group[kGroups] = {}, absent[kGroups] = {};
    std::string why[kGroups];
    std::vector<Entry> entries;
    uintptr_t scale = 0, scale_out = 0, accessor = 0, d8c = 0, d88 = 0, effects = 0, counter_fn = 0, net_icon = 0, history = 0,
        segment = 0, sweep = 0, recovery_hold = 0, trail_tail = 0, job_walker = 0, eb0_ret = 0, lerp = 0;
    uint32_t bits[kSiteCount] = {};
    float spring_far = 0;
};

// find_all's searches of the game's code: each pattern once (several sites and routines share one; find_all writes nothing,
// so a second search of it would give the same answer).
using Searched = std::map<std::string, uintptr_t>;
uintptr_t find_once(const ClientText &text, Searched &searched, const char *pattern) {
    const auto [it, fresh] = searched.try_emplace(pattern, 0);
    if (fresh) it->second = text.find(pattern);
    return it->second;
}

bool locate(const Image &im, Searched &searched, const SiteSpec &spec, const uintptr_t (&ticks)[2], Found &f, size_t index, std::string &why) {
    Site &out = f.sites[index];
    const uintptr_t hit = find_once(im.text, searched, spec.locator);
    if (!hit) { why = std::string(spec.name) + " not found (or found more than once)"; return false; }
    const uintptr_t at = hit + uintptr_t(intptr_t(spec.locator_offset));
    if (!im.has(at, spec.length) || spec.length > sizeof out.original) { why = std::string(spec.name) + " is outside the image"; return false; }
    if (spec.context && !im.at(at + uintptr_t(intptr_t(spec.context_offset)), spec.context)) { why = std::string(spec.name) + ": the code around it is not the expected code"; return false; }
    uint32_t bits = 0;
    if (spec.float_at) {
        const uintptr_t imm = at + uintptr_t(intptr_t(spec.float_at));
        if (!im.has(imm, 4) || !im.has(im.word(imm), 4)) { why = std::string(spec.name) + ": its constant is outside the image"; return false; }
        bits = im.word(im.word(imm));
        const float k = fb(bits);
        const bool in = spec.band == Band::UnitPositive ? k > 0 && k <= 1 : spec.band == Band::UnitNegative ? k >= -1 && k < 0 : bits == spec.float_bits;
        if (!in) { why = std::string(spec.name) + ": its constant is not the expected value"; return false; }
        out.constant = im.word(imm);
    }
    if (spec.context_float_at) {
        const uintptr_t imm = at + uintptr_t(intptr_t(spec.context_float_at));
        bits = im.has(imm, 4) ? im.word(imm) : 0;
        const float k = fb(bits);
        if (!(k > 0 && k <= 1)) { why = std::string(spec.name) + ": the factor it passes is not a fraction"; return false; }
        out.factor_imm = imm;
    }
    if (spec.float2_at && spec.kind != Kind::Disp8 && !im.float_is(at + uintptr_t(intptr_t(spec.float2_at)), spec.float2_bits)) {
        why = std::string(spec.name) + ": a nearby constant is not the expected value"; return false;
    }
    const auto *p = reinterpret_cast<const uint8_t *>(at);
    const bool shape = spec.kind == Kind::SwapImm ? (p[0] == 0xD8 || p[0] == 0xD9) && (p[1] == 0x0D || p[1] == 0x25 || p[1] == 0x05 || p[1] == 0x1D || p[1] == 0x15)
        : spec.kind == Kind::CallToStub ? p[0] == 0xE8 : spec.kind == Kind::ReplaceFld ? p[0] == 0xD9 && (p[1] == 0x80 || p[1] == 0x81)
        : spec.kind == Kind::Byte ? p[0] == 0xDB : spec.kind == Kind::Disp8 ? p[0] == 0x7E && p[1] == uint8_t(spec.float2_bits) : true;
    if (!shape) { why = std::string(spec.name) + " is not the expected instruction"; return false; }
    if (spec.kind == Kind::CallToStub) {
        const uintptr_t target = im.text.branch(at);
        const auto known = [&](uintptr_t &slot, bool ok, const char *what) {
            if (!ok || (slot && slot != target)) { why = std::string(spec.name) + " does not call " + what; return false; }
            slot = target;
            return true;
        };
        bool ok = target != 0;
        switch (spec.target) {
        case Target::FrameCounter:   // `mov eax,[app]; mov eax,[eax+34h]; ret`, on the tick functions' app object
            ok = ok && im.at(target, "A1 ?? ?? ?? ?? 8B 40 34 C3") && im.word(target + 1) == im.word(ticks[0] + 2) && known(f.counter_fn, true, "the frame counter");
            break;
        case Target::TrailStep: {
            const uintptr_t tail = at + 0x54C, jump = at + 0x310;
            ok = ok && (target == ticks[0] || target == ticks[1]) && im.at(at - 0x1C, kTrailPrologue) && im.at(tail, kTrailTail) &&
                 im.has(jump, 6) && p[0x310] == 0x0F && p[0x311] == 0x84 && jump + 6 + int32_t(im.word(jump + 2)) == tail &&
                 known(f.accessor, true, "the expected trail update");
            if (ok) f.trail_tail = tail;
            break;
        }
        case Target::StepAccessor: ok = ok && (target == ticks[0] || target == ticks[1]) && known(f.accessor, true, "the game's tick"); break;
        case Target::SegmentTest: {
            const uintptr_t hold = im.at(at + 0x20, kObstructionHit) ? im.word(at + 0x21) : 0;
            ok = ok && im.at(target, kSegmentTestFn) && hold && im.has(hold, 4) && known(f.segment, true, "the world's segment test");
            if (ok) f.recovery_hold = hold;
            break;
        }
        case Target::Sweep: ok = ok && im.at(target, kSweepFn) && known(f.sweep, true, "the ground sweep"); break;
        case Target::HistoryWriter: ok = ok && im.at(target, kHistoryFn) && known(f.history, true, "the camera's history writer"); break;
        case Target::JobWalker: ok = ok && im.at(target, kJobWalkerFn) && known(f.job_walker, true, "the job walker"); break;
        case Target::NetIconFn: ok = ok && im.at(target, kNetIconFn) && known(f.net_icon, true, "the network icon"); break;
        case Target::Scale: ok = ok && im.at(target, kScaleFn) && known(f.scale, true, "the vector helper"); break;
        case Target::ScaleOut: ok = ok && im.at(target, kScaleOutFn) && known(f.scale_out, true, "the vector helper"); break;
        case Target::Lerp: ok = ok && im.at(target, kLerpFn) && known(f.lerp, true, "the vector blend"); break;
        case Target::None: break;
        }
        if (!ok) { if (why.empty()) why = std::string(spec.name) + ": its call is not the expected one"; return false; }
    }
    if (spec.global != Global::None) {
        const uintptr_t addr = im.has(at + spec.global_at, 4) ? im.word(at + spec.global_at) : 0;
        uintptr_t &known = spec.global == Global::D8C ? f.d8c : spec.global == Global::D88 ? f.d88 : f.effects;
        bool ok = im.has(addr, 4) && (!known || known == addr);
        if (spec.global == Global::D8C) ok = ok && im.word(at + 7) == addr && im.word(at + 15) == addr;
        if (!ok) { why = std::string(spec.name) + ": its global is not consistent"; return false; }
        known = addr;
    }
    out.at = at;
    std::memcpy(out.original, p, spec.length);
    f.bits[index] = bits;
    out.ok = true;
    return true;
}
bool entry_use(const Image &im, uintptr_t ret, const char *use) {
    if (!im.at(ret, use)) return false;
    if (*reinterpret_cast<const uint8_t *>(ret) != 0xE8) return true;
    return im.at(im.text.branch(ret), kFtol);   // a call among the step's users must be the game's __ftol
}

Found find_all(ClientText text, const uintptr_t (&ticks)[2]) {
    const Image im = image_of(text);
    Found f;
    std::string site_why[kSiteCount];
    Searched searched;
    for (size_t i = 0; i < kSiteCount; ++i) locate(im, searched, kSites[i], ticks, f, i, site_why[i]);
    // Calls sharing a stub must pass the same factor (the stub compares with one).
    for (size_t i = 0; i < kSiteCount; ++i)
        for (size_t j = i + 1; j < kSiteCount; ++j)
            if (f.sites[i].ok && f.sites[j].ok && kSites[i].context_bits && kSites[i].stub == kSites[j].stub && f.bits[i] != f.bits[j]) {
                f.sites[i].ok = f.sites[j].ok = false;
                site_why[i] = site_why[j] = std::string(kSites[i].name) + ": it and another call on the same stub pass different factors";
            }
    // The spring's far-distance test, 0x53 bytes before its site; its threshold copied for the stub.
    if (f.sites[kSpringSite].ok) {
        const uintptr_t test = f.sites[kSpringSite].at - 0x53, imm = f.sites[kSpringSite].at - 0x4D;
        const float threshold = im.at(test, kSpringFarTest) && im.has(imm, 4) && im.has(im.word(imm), 4) ? fb(im.word(im.word(imm))) : 0;
        if (threshold > 0) f.spring_far = threshold;
        else { f.sites[kSpringSite].ok = false; site_why[kSpringSite] = "eye spring: the loop's far-distance test is not the expected code"; }
    }
    for (uint8_t g = 0; g < kGroups; ++g) {
        const GroupSpec &gs = kGroupSpecs[g];
        if (gs.skip) { f.why[g] = gs.skip; continue; }
        const uintptr_t anchor_hit = find_once(text, searched, gs.anchor);
        if (gs.marker && !anchor_hit && !game::find_unique(text.rdata_start, text.rdata_size, gs.marker) &&
            !game::find_unique(text.data_start, text.data_size, gs.marker)) {
            f.absent[g] = true; f.why[g] = "not in this client"; continue;
        }
        bool ok = true;
        for (uint8_t k = 0; k < gs.count && ok; ++k)
            if (!f.sites[gs.first + k].ok) { ok = false; f.why[g] = site_why[gs.first + k]; }
        if (ok && !anchor_hit) { ok = false; f.why[g] = "its call sites were not found"; }
        const uintptr_t anchor = anchor_hit + uintptr_t(intptr_t(gs.anchor_offset));
        std::vector<Entry> mine;
        for (uint8_t e = 0; e < gs.entry_count && ok; ++e) {
            const uintptr_t ret = anchor + uintptr_t(intptr_t(int64_t(gs.entries[e].rva) - int64_t(gs.anchor_rva)));
            const uintptr_t target = im.has(ret - 5, 5) ? text.branch(ret - 5) : 0;
            char b[128];
            if (target != ticks[0] && target != ticks[1]) {
                std::snprintf(b, sizeof b, "its tick call at RVA 0x%05X does not call the tick", gs.entries[e].rva); f.why[g] = b; ok = false; break;
            }
            if (!entry_use(im, ret, gs.entries[e].use)) {
                std::snprintf(b, sizeof b, "the code using its tick at RVA 0x%05X is not the expected code", gs.entries[e].rva); f.why[g] = b; ok = false; break;
            }
            mine.push_back({ret, gs.entries[e].kind, g});
            if (g == Effects) f.eb0_ret = ret;
        }
        if (!ok) { if (g == Effects) f.eb0_ret = 0; continue; }
        f.entries.insert(f.entries.end(), mine.begin(), mine.end());
        f.group[g] = true;
    }
    std::sort(f.entries.begin(), f.entries.end(), [](const Entry &a, const Entry &b) { return a.ret < b.ret; });
    return f;
}

// The bytes a site gets.
void build_patch(const SiteSpec &spec, Site &s) {
    std::memcpy(s.patch, s.original, spec.length);
    const auto rel = [&](void (*stub)()) { return uint32_t(reinterpret_cast<uintptr_t>(stub) - (s.at + 5)); };
    switch (spec.kind) {
    case Kind::SwapImm: { const auto slot = uint32_t(reinterpret_cast<uintptr_t>(spec.slot)); std::memcpy(s.patch + 2, &slot, 4); break; }
    case Kind::CallToStub: { const auto r = rel(spec.stub); std::memcpy(s.patch + 1, &r, 4); break; }
    case Kind::ReplaceCall: {
        s.patch[0] = 0xE8;
        const auto r = rel(spec.stub);
        std::memcpy(s.patch + 1, &r, 4);
        std::memset(s.patch + 5, 0x90, size_t(spec.length) - 5);
        break;
    }
    case Kind::ReplaceFld: { s.patch[0] = 0xD9; s.patch[1] = 0x05; const auto slot = uint32_t(reinterpret_cast<uintptr_t>(spec.slot)); std::memcpy(s.patch + 2, &slot, 4); break; }
    case Kind::Byte: s.patch[0] = spec.new_byte; break;
    case Kind::Disp8: s.patch[1] = spec.new_byte; break;
    }
}
// One site in: four-byte operands and call targets swapped atomically (a thread on another core sees the old or the new),
// the rest written whole (only the game's thread runs them, and this is that thread).
bool write_site(const SiteSpec &spec, const Site &s) {
    if (std::memcmp(reinterpret_cast<const void *>(s.at), s.original, spec.length)) return false;   // changed since it was found
    DWORD old;
    if (!VirtualProtect(reinterpret_cast<void *>(s.at), spec.length, PAGE_EXECUTE_READWRITE, &old)) return false;
    bool ok = true;
    if (spec.kind == Kind::SwapImm || spec.kind == Kind::CallToStub) {
        const size_t off = spec.kind == Kind::SwapImm ? 2 : 1;
        long from, to;
        std::memcpy(&from, s.original + off, 4);
        std::memcpy(&to, s.patch + off, 4);
        ok = InterlockedCompareExchange(reinterpret_cast<volatile long *>(s.at + off), to, from) == from;
    } else std::memcpy(reinterpret_cast<void *>(s.at), s.patch, spec.length);
    VirtualProtect(reinterpret_cast<void *>(s.at), spec.length, old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void *>(s.at), spec.length);
    return ok;
}

Found g_found_all;
unsigned g_installed = 0;
ULONGLONG g_refreshed = 0;
// A camera constant or pushed factor another tool retunes in the game's own code or data is followed (about once a second).
void follow_constants() {
    for (size_t i = 0; i < kSiteCount; ++i) {
        const Site &s = g_found_all.sites[i];
        if (!s.ok) continue;
        if (kSites[i].context_bits && s.factor_imm) {
            const uint32_t bits = word(s.factor_imm);
            const float k = fb(bits);
            if (k > 0 && k <= 1) *kSites[i].context_bits = bits;
        }
        if (kSites[i].constant_copy && kSites[i].band != Band::Exact && s.constant) {
            const float k = fb(word(s.constant));
            if (kSites[i].band == Band::UnitPositive ? k > 0 && k <= 1 : k >= -1 && k < 0) *kSites[i].constant_copy = k;
        }
    }
    if (g_found_all.sites[kSpringSite].ok) {
        const uintptr_t imm = g_found_all.sites[kSpringSite].at - 0x4D;
        const float threshold = fb(word(word(imm)));
        if (threshold > 0) g_spring_far = threshold;
    }
}
}   // namespace

unsigned smooth_find(ClientText text, const uintptr_t (&ticks)[2], unsigned &present, std::string &report) {
    const Found f = find_all(text, ticks);
    unsigned found = 0;
    present = 0;
    report.clear();
    for (uint8_t g = 0; g < kGroups; ++g) {
        if (f.absent[g] || kGroupSpecs[g].skip) continue;
        ++present;
        if (f.group[g]) ++found;
        else report += std::string(report.empty() ? "" : "; ") + kGroupSpecs[g].name + ": " + f.why[g];
    }
    return found;
}

unsigned smooth_install(ClientText text, uintptr_t app_slot, const uintptr_t (&ticks)[2], unsigned &present, std::string &report) {
    present = 0;
    if (g_thread) return g_installed;   // once for the process
    g_thread = GetCurrentThreadId();
    g_app_slot = app_slot;
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&smooth_tick), &self);
    if (self) {
        const auto base = reinterpret_cast<uintptr_t>(self);
        const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS32 *>(base + reinterpret_cast<const IMAGE_DOS_HEADER *>(base)->e_lfanew);
        g_self_lo = base; g_self_hi = base + nt->OptionalHeader.SizeOfImage;
    }
    g_found_all = find_all(text, ticks);
    Found &f = g_found_all;
    // What the stubs need, before any patch goes in.
    g_scale = f.scale; g_scale_out = f.scale_out; g_accessor = f.accessor; g_d8c = f.d8c; g_d88 = f.d88; g_effects = f.effects;
    g_counter_fn = f.counter_fn; g_net_icon = f.net_icon; g_history = f.history; g_segment = f.segment; g_sweep = f.sweep;
    g_recovery_hold = f.recovery_hold; g_trail_tail = f.trail_tail; g_job_walker = f.job_walker; g_eb0_ret = f.eb0_ret; g_lerp = f.lerp;
    if (f.spring_far > 0) g_spring_far = f.spring_far;
    for (size_t i = 0; i < kSiteCount; ++i)
        if (f.sites[i].ok && f.bits[i]) {
            if (kSites[i].constant_copy) *kSites[i].constant_copy = fb(f.bits[i]);
            if (kSites[i].context_bits) *kSites[i].context_bits = f.bits[i];
        }
    if (g_effects && word(g_effects)) g_web0 = fb(word(word(g_effects) + 0xEB0));   // the engine's cached step as it is now
    // The policy table first (the tick functions answer through it), then each routine's sites, all or none.
    g_entries = f.entries;
    report.clear();
    g_installed = 0;
    for (uint8_t g = 0; g < kGroups; ++g) {
        const GroupSpec &gs = kGroupSpecs[g];
        if (f.absent[g] || gs.skip) continue;
        ++present;
        bool ok = f.group[g];
        uint8_t written = 0;
        for (; ok && written < gs.count; ++written) {
            Site &s = f.sites[gs.first + written];
            build_patch(kSites[gs.first + written], s);
            ok = write_site(kSites[gs.first + written], s);
        }
        if (ok) { g_found[g] = true; ++g_installed; continue; }
        if (f.group[g]) f.why[g] = "its patches could not be written";
        while (written--) {   // a routine half in goes back out
            const Site &s = f.sites[gs.first + written];
            DWORD old;
            if (VirtualProtect(reinterpret_cast<void *>(s.at), kSites[gs.first + written].length, PAGE_EXECUTE_READWRITE, &old)) {
                std::memcpy(reinterpret_cast<void *>(s.at), s.original, kSites[gs.first + written].length);
                VirtualProtect(reinterpret_cast<void *>(s.at), kSites[gs.first + written].length, old, &old);
            }
        }
        report += std::string(report.empty() ? "" : "; ") + gs.name + ": " + f.why[g];
    }
    return g_installed;
}

void smooth_frame(double s, double whole, double carry_before, double real, bool on, long player) {
    ++g_ent_frame;
    g_player = player;
    const ULONGLONG ms = GetTickCount64();
    if (g_installed && ms - g_refreshed >= 1000) { g_refreshed = ms; follow_constants(); }
    {   // what the game moves once a drawn frame, by the frame's whole 60ths whether smooth motion is on or not
        const int w = (std::min)(int(whole), 4);
        const double share = fb(kBitsFiveNinths);
        g_slide_k = w == 1 ? float(share) : float(1 - std::pow(1 - share, w));
        g_slide_up = w ? 1.f : 0.f;
        g_slide_down = -g_slide_up;
        g_fade_w = int32_t(whole);
    }
    if (!on || !g_installed) {   // the game's own constants everywhere; every reader on whole 60ths
        if (g_was_on) {
            for (auto &x : g_on) x = 0;
            g_one = 1; g_sig = 1; g_f025 = .25f; g_f0125 = .125f; g_f05 = .5f; g_sigma = 1; g_q075 = .75f; g_p025 = .25f;
            g_f001 = g_fc001 = fb(kBits001); g_f002 = fb(kBits002); g_f00001 = g_fc00001 = fb(kBits00001); g_fz025 = .25f; g_fzlow = -1; g_fzhigh = 1;
            g_fl04 = fb(kBits04); g_fl004 = fb(kBits004); g_fsound = 1; g_call_step = 1; g_six_degree = fb(kBitsSixDeg);
            g_lookat_k = fb(g_lookat_bits); g_recenter_k = fb(g_recenter_bits); g_reset_k = g_reset_f = fb(g_reset_bits); g_first_k = fb(g_first_bits);
            g_model_k = fb(g_model_bits); g_head_k = fb(g_head_bits);
            g_glow_on = g_net_icon_on = g_history_on = g_obstruction_on = g_trail_on = g_counter_on = g_gust_on = 0;
            g_move_real = false;
            g_was_on = false;
        }
        g_frame.w = int32_t(whole);
        return;
    }
    if (!g_was_on) {   // a new run: the cutscene pace afresh, the name pulse and the clocks from the game's own frame counter
        g_event_pace = EventPace{};
        const uintptr_t app = g_app_slot ? word(g_app_slot) : 0;
        if (app) g_glow_ticks = double(((16LL * int32_t(word(app + 0x34))) % 360 + 360) % 360) / 16;
        for (uint8_t g = 0; g < kGroups; ++g) g_on[g] = g_found[g] ? 1 : 0;
        g_was_on = true;
    }
    Frame v;
    v.s = (std::clamp)(s, 0.0, 120.0);   // (20 60ths at most, times a cutscene's speed-up)
    v.w = int32_t(whole);
    v.phi = float(carry_before);
    v.n = v.s > 0 ? int32_t(std::ceil(v.s / 1.05 - 1e-9)) : 0;
    v.sig = v.n ? v.s / v.n : 0;
    v.one = v.sig == 1;
    v.move = float((std::clamp)(real, 0.0, 20.0));
    g_frame = v;
    g_one = v.one ? 1 : 0;
    g_sig = v.one ? 1 : v.sig;
    if (!v.one) {
        g_f025 = float(1 - std::pow(0.75, v.sig)); g_f0125 = float(1 - std::pow(0.875, v.sig)); g_f05 = float(1 - std::pow(0.5, v.sig));
        g_sigma = float(v.sig);
    } else { g_f025 = .25f; g_f0125 = .125f; g_f05 = .5f; g_sigma = 1; }
    const bool short_frame = v.s < kNative;   // shorter than a native frame
    g_fc001 = short_frame ? 0 : fb(kBits001);
    g_fc00001 = short_frame ? 0 : fb(kBits00001);
    g_fl04 = native_ease(kBits04, v.s);
    g_fl004 = native_ease(kBits004, v.s);
    const double quarter = 1 - std::pow(0.75, v.s / kNative);
    g_fz025 = v.s == kNative ? .25f : float(quarter);
    g_fzhigh = v.s == kNative ? 1.f : float(quarter * 4);
    g_fzlow = -g_fzhigh;
    g_q075 = v.s == kNative ? .75f : float(std::pow(0.75, v.s / kNative));
    g_p025 = v.s == kNative ? .25f : float(1 - std::pow(0.75, v.s / kNative));
    const double walk = short_frame ? v.s / kNative : 1;   // per-frame thresholds, never above the game's own
    g_f001 = float(fb(kBits001) * walk); g_f002 = float(fb(kBits002) * walk); g_f00001 = float(fb(kBits00001) * walk);
    g_fsound = float((std::min)(1.0, v.s / kNative));
    g_lookat_k = per_iteration(g_lookat_bits, v.one, v.sig);
    g_recenter_k = per_iteration(g_recenter_bits, v.one, v.sig);
    g_reset_k = g_reset_f = per_iteration(g_reset_bits, v.one, v.sig);
    g_first_k = per_iteration(g_first_bits, v.one, v.sig);
    g_model_k = per_iteration(g_model_bits, v.one, v.sig);
    g_head_k = per_iteration(g_head_bits, v.one, v.sig);
    g_call_step = float(v.s / kNative);
    // Native frames from real 60ths: the name pulse, the whole native frames (counters, the icon, the history, trails, the
    // cutscene clocks), the cutscene step, mouse repeat and Help Desk, the preview camera's 6 degrees.
    g_glow_ticks = std::fmod(g_glow_ticks + v.move / kNative, 22.5);
    g_glow_counter = glow_counter_for(g_glow_ticks);
    g_ui_carry += v.move / kNative;
    g_event_step = event_move_step(g_event_pace, v.s, v.move);
    const double native = std::floor(g_ui_carry + 1e-9);
    g_ui_total += uint64_t(native);
    g_native_real = float((std::min)(native, 10.0) * kNative);
    g_six_degree = fb(kBitsSixDeg) * g_native_real / float(kNative);
    g_ui_carry = (std::max)(0.0, g_ui_carry - native);
    g_glow_on = g_on[Glow]; g_net_icon_on = g_on[NetIcon]; g_history_on = g_on[History];
    g_obstruction_on = g_on[Obstruction] && short_frame; g_trail_on = g_on[Trails]; g_counter_on = g_on[ActorCounters];
    g_gust_on = g_on[WindGusts];
    g_move_real = g_on[LookAt] && g_on[Eye];   // your character moves smoothly only while the camera follows smoothly
}

unsigned smooth_routines_on() {
    unsigned n = 0;
    for (uint8_t g = 0; g < kGroups; ++g) n += g_on[g] ? 1 : 0;
    return n;
}
}
