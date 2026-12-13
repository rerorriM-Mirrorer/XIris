#pragma once

#include "native.hpp"
#include "client_discovery.hpp"
#include <array>

namespace xi12::native {

// The game publishes this sample before its first scenery draw. The D3D light
// includes the game's tint (its gamma emulation for dim lights), and its direction is in world space.
struct ZoneLight {
    D3DLIGHT8 light{};
    DWORD ambient = 0;
    uintptr_t renderer = 0;
    uintptr_t player = 0;
    std::array<float, 3> position{};
    bool position_ready = false;
};

// The game's arc calls this frame (the sun and moon's clock): the last call's clock as the game pushed it (`in`)
// and as the arc routine got it (`used`); how many calls, how many smoothed, how many passed through while smoothing
// was on (the guard failed: not the ordinary clock, or the zone's fixed time).
struct CelestialFrame {
    int in = 0, used = 0;
    int fixed = -1;   // A's fork: the zone's fixed time, which the routine uses instead (-1: none; Escha zones: 10:00)
    uint32_t calls = 0, smoothed = 0, passed = 0;
};

class ZoneEnvironment {
public:
    using PublishLight = void (*)(IDirect3DDevice8 &, const ZoneLight &);
    bool init(IDirect3DDevice8 &device, PublishLight publish, WorldCasterLayout &casters, TransportCasterLayout *transport);
    void shutdown();
    void end_frame();
    void log_stats() const;

    // Smooth sun and moon, switched at Present once per change: the first wish patches the game's arc call (only
    // while it still points at the stock routine); afterwards only the wish changes, and the hook applies it on a call in
    // a game minute's first 60 ms (celestial_switch_allowed). A session that never wants it never patches (the first
    // frames use the start key, native.rt_sun_smooth; the options window's remembered off comes later).
    void set_continuous_time(bool want);
    bool continuous_wanted() const { return celestial_want_; }
    bool continuous_pending() const { return celestial_want_ != celestial_on_; }
    // Why smoothing cannot run (not found, the call changed, the patch failed), or nullptr.
    const char *continuous_unavailable() const;
    // 1 smoothing applied (the hook substitutes where the guard passes), 0 off, -1 unavailable.
    int continuous_state() const;
    // True once after the hook applied a change; `on` is the state it switched to.
    bool take_continuous_switch(bool &on);
    // A held time of day, for staging and tests: `ticks` in the arc's units (216000 an hour, 0 to 5183999; -1 the game's
    // clock). The sun and moon (the arc call) and the zone's light colours, fog, sky and weather look (the time-of-day
    // reader) take it in place of the game's clock, at once, and so do the lamps that go by the hour (the effects' share
    // of the day, written after the clock's producer: their clock tracks, lit at night, out by day); the shared clock, a
    // cutscene's time and a zone's fixed time are untouched. The first wish patches all three; afterwards only the wish
    // changes.
    void set_staged_time(int ticks);
    int staged_wanted() const { return staged_want_; }
    int staged_time() const { return staged_; }
    // Why staging cannot run (either patch not found, changed or refused), or nullptr.
    const char *staged_unavailable() const;
    const CelestialFrame &celestial_frame() const { return celestial_frame_; }
    // The calls made while smoothing was on (smoothed + passed) and those passed through, over the last 64 frames.
    void continuous_recent(uint32_t &calls, uint32_t &passed) const { calls = recent_.smoothed + recent_.passed; passed = recent_.passed; }

    // The game's own word on the zone's light (a cave's fixed light or the sun and moon, and a weather blend between
    // them), read now; not `known` where the game's marker was not found (the log says why) or between zones.
    ZoneLightKind zone_kind() const { return sets_.zone && active_ == this ? zone_light_kind(*reinterpret_cast<const uint32_t *>(sets_.zone), sets_.number) : ZoneLightKind{}; }

    const ZoneLight *light() const { return fresh_ ? &light_ : nullptr; }
    const PlayerPresence &players() const { return player_; }
    // Your character's entity (0: none) and its index (local_player): the light's centre, Invisible, smooth motion's
    // cutscene help and the spell lights all go by it. `local_index`: the last found, UINT32_MAX before any.
    uintptr_t local_entity(uint32_t *index = nullptr);
    uint32_t local_index() const { return local_id_ ? local_index_ : UINT32_MAX; }
    uint32_t local_id() const { return local_id_; }   // (A's fork: the personal light's fallback)
    bool enable_position();

private:
    using SetTransform = HRESULT (__thiscall *)(uintptr_t, DWORD, const D3DMATRIX *);
    static HRESULT __fastcall projection_hook(uintptr_t wrapper, void *, DWORD state, const D3DMATRIX *matrix);
    static void __fastcall celestial_hook(uintptr_t self, void *, int clock);
    static bool fork_clock(ZoneEnvironment &env, uint32_t seconds, uint32_t milliseconds, int clock, int &result);
    static void __fastcall clock_reader_hook(uintptr_t self, void *, int *out);
    static void producer_hook();

    uint32_t celestial_relative() const;   // our hook as the arc call's rel32
    bool install_arc();                    // the arc call through ours (smoothing and staging both need it)

    static ZoneEnvironment *active_;
    static uintptr_t celestial_stock_;     // the stock arc routine, for a call that reaches the hook while no environment holds it
    IDirect3DDevice8 *device_ = nullptr;
    PublishLight publish_ = nullptr;
    EnvironmentHooks hooks_{};
    CelestialClockHooks celestial_{};
    const char *celestial_reason_ = "the zone environment did not start";
    bool celestial_installed_ = false, celestial_want_ = false, celestial_on_ = false, celestial_switched_ = false;
    const char *reader_reason_ = "the zone environment did not start";
    ZoneLightSets sets_{};
    const char *sets_reason_ = "the zone environment did not start";
    int staged_want_ = -1, staged_ = -1;
    CelestialFrame celestial_frame_{}, window_{}, recent_{};
    unsigned window_frames_ = 0;
    uint64_t celestial_calls_ = 0, celestial_smoothed_ = 0, celestial_passed_ = 0;
    // A's fork: a zone whose clock is not the stock conversion's but keeps a steady distance from it, or from the minute's
    // start (fork_clock in zone_environment.cpp): each guess's distance, the game minute it was first seen in, and
    // whether it has held across a minute's turn; how many of these the log has had.
    struct ForkClock { int distance = 0x7fffffff; uint32_t minute = 0; bool held = false; };
    ForkClock fork_stock_{}, fork_minute_{};
    int fork_said_ = 0, fork_state_ = -1;   // (lines logged; last: 0 passed, 1 smoothed)
    PlayerPresence player_{};
    uint32_t local_id_ = 0, local_index_ = 0;
    uint32_t position_slot_ = 0;
    uintptr_t position_getter_ = 0;
    ZoneLight light_{};
    uint64_t samples_ = 0, frames_without_light_ = 0, second_light_ = 0;
    bool fresh_ = false;
};

} // namespace xi12::native
