#include "zone_environment.hpp"
#include "celestial_time.hpp"
#include "game.hpp"
#include "xi.hpp"

namespace xi12::native {

ZoneEnvironment *ZoneEnvironment::active_ = nullptr;
uintptr_t ZoneEnvironment::celestial_stock_ = 0;
namespace {
// The time-of-day reader and its detour: kept for the module's life, so a call that reaches the hook after the environment
// shut down (a patch chained over ours) still runs the game's routine.
ZoneClockReader reader{};
game::Detour reader_detour;
// The effects' share of the day and the clock producer's detour, the same way: the lamps' clock tracks.
uintptr_t effect_day = 0;
game::Detour producer_detour;
}

bool ZoneEnvironment::init(IDirect3DDevice8 &device, PublishLight publish, WorldCasterLayout &casters,
    TransportCasterLayout *transport) {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"));
    if (sizeof(void *) != 4 || !base || active_)
        return false;
    const auto text = ClientText::loaded(base);
    if (const auto *reason = discover_environment_hooks(text, hooks_)) {
        log("native: zone environment unavailable (%s)", reason);
        return false;
    }
    if (const auto *reason = discover_world_caster_layout(text, hooks_, casters))
        log("native: sun/moon casters unavailable (%s)", reason);
    else if (transport) {
        if (const auto *reason = discover_transport_caster(text, casters, *transport))
            log("native: sun/moon transport casters unavailable (%s)", reason);
        else
            log("native: sun/moon transport actor draw +0x%X", unsigned(transport->draw - base));
    }
    if (const auto *reason = discover_player_presence(text, player_))
        log("native: zone environment player lookup unavailable (%s)", reason);
    // The player's position is read only for a consumer that asks for it (enable_position): our light's grids and
    // lamps, the inspection camera. The ordinary scene does not need it.
    const uint32_t relative = uint32_t(reinterpret_cast<uintptr_t>(&projection_hook) - hooks_.projection_call - 5);
    device_ = &device;
    publish_ = publish;
    active_ = this;
    if (!game::write_code(hooks_.projection_call + 1, &relative, sizeof relative)) {
        active_ = nullptr;
        log("native: zone environment unavailable (projection call patch failed)");
        return false;
    }
    log("native: zone environment call +0x%X, light slot +0x%X, second light slot +0x%X, ambient +0x%X",
        unsigned(hooks_.projection_call - base), hooks_.light_slot_offset, hooks_.second_slot_offset, hooks_.ambient_offset);
    // The sun and moon's clock: found once, always; the call is patched only when smoothing is first wanted
    // (set_continuous_time). A missed or ambiguous match keeps the game's stepped light and says why.
    celestial_reason_ = discover_celestial_clock(text, celestial_);
    if (celestial_reason_) {
        log("native: sun and moon clock unavailable (%s); the game's stepped light stays", celestial_reason_);
    } else {
        celestial_stock_ = celestial_.update;
        log("native: sun and moon clock found at +0x%X (the arc call; smoothing switches live, the shared game clock "
            "unchanged)", unsigned(celestial_.call - base));
    }
    // The game's marker of a fixed light (caves and indoor zones) and its weather blend: read each frame, never patched.
    // Without it XIris judges a cave by the light it is handed, as before.
    sets_reason_ = celestial_reason_ ? "the sun and moon clock was not found" : discover_zone_light_sets(text, celestial_, sets_);
    if (sets_reason_)
        log("native: the game's cave marker unavailable (%s); caves are judged by the light, as before", sets_reason_);
    else
        log("native: the game's cave marker found (the zone's light record and its weather blend, read each frame)%s",
            sets_.number ? "" : "; the zone's number not found: Al'Taieu is lit as a cave too");
    // The time-of-day reader, for a held hour (set_staged_time): found once, patched only when first wanted.
    ZoneClockReader found{};
    reader_reason_ = celestial_reason_ ? "the sun and moon clock was not found" : discover_zone_clock_reader(text, celestial_, found);
    if (reader_reason_)
        log("native: time-of-day reader unavailable (%s); no held time of day", reader_reason_);
    else {
        reader = found;
        log("native: time-of-day reader found at +0x%X (a held time of day: patched when first wanted)", unsigned(found.entry - base));
        if (const char *why = discover_effect_day(text, celestial_, effect_day))
            log("native: the effects' time of day unavailable (%s); the lamps keep the game's clock", why);
    }
    return true;
}

uint32_t ZoneEnvironment::celestial_relative() const {
    return uint32_t(reinterpret_cast<uintptr_t>(&celestial_hook) - celestial_.call - 5);
}

void ZoneEnvironment::set_continuous_time(bool want) {
    celestial_want_ = want;
    if (want)
        install_arc();
}

bool ZoneEnvironment::install_arc() {
    if (celestial_installed_)
        return true;
    if (celestial_reason_ || active_ != this)
        return false;
    // The first wish: our call target, written only over the stock one (as the game's other switches do).
    const uint32_t stock = uint32_t(celestial_.update - celestial_.call - 5);
    if (*reinterpret_cast<const uint8_t *>(celestial_.call) != 0xe8 ||
        *reinterpret_cast<const uint32_t *>(celestial_.call + 1) != stock) {
        celestial_reason_ = "the game's arc call changed since start; left alone";
        log("native: sun and moon clock: the game's arc call changed since start; left alone");
        return false;
    }
    const uint32_t target = celestial_relative();
    celestial_installed_ = true;   // before the write, as init's active_: the first call through it finds this layout
    if (!game::write_code(celestial_.call + 1, &target, sizeof target)) {
        celestial_installed_ = false;
        celestial_reason_ = "the arc call could not be patched";
        log("native: sun and moon clock: the arc call could not be patched; the game's stepped light stays");
        return false;
    }
    log("native: sun and moon clock: our arc call installed; it passes the game's value through whenever smoothing is off");
    return true;
}

void ZoneEnvironment::set_staged_time(int ticks) {
    staged_want_ = ticks;
    staged_ = -1;
    if (ticks < 0 || active_ != this || reader_reason_ || !install_arc())
        return;
    if (!reader_detour.installed) {
        // Only over the stock entry (its camera load), never over another tool's patch.
        if (*reinterpret_cast<const uint8_t *>(reader.entry) != 0xa1 ||
            *reinterpret_cast<const uint32_t *>(reader.entry + 1) != reader.camera) {
            reader_reason_ = "the time-of-day reader changed since start; left alone";
            log("native: held time of day: %s", reader_reason_);
            return;
        }
        if (!game::install(reader_detour, reader.entry, reinterpret_cast<void *>(&clock_reader_hook))) {
            reader_reason_ = "the time-of-day reader could not be patched";
            log("native: held time of day: %s", reader_reason_);
            return;
        }
        log("native: held time of day: the time-of-day reader goes through ours; the game's clock itself is untouched");
        // The lamps that go by the hour too, where the producer is still stock (its first instruction).
        if (effect_day && (producer_detour.installed || *reinterpret_cast<const uint8_t *>(celestial_.producer) == 0xa0) &&
            game::install(producer_detour, celestial_.producer, reinterpret_cast<void *>(&producer_hook)))
            log("native: held time of day: the effects' share of the day follows it (the lamps that go by the hour)");
        else if (effect_day)
            log("native: held time of day: the clock producer could not be patched; the lamps keep the game's clock");
    }
    staged_ = ticks;
}

const char *ZoneEnvironment::staged_unavailable() const {
    if (const char *why = continuous_unavailable())
        return why;
    if (reader_reason_)
        return reader_reason_;
    if (reader_detour.installed && !game::is_jump_to(reader_detour.target, reader_detour.hook))
        return "another tool changed the time-of-day reader";
    return nullptr;
}

const char *ZoneEnvironment::continuous_unavailable() const {
    if (celestial_reason_)
        return celestial_reason_;
    if (celestial_installed_ && *reinterpret_cast<const uint32_t *>(celestial_.call + 1) != celestial_relative())
        return "another tool changed the game's arc call";
    return nullptr;
}

int ZoneEnvironment::continuous_state() const {
    return continuous_unavailable() ? -1 : celestial_on_ ? 1 : 0;
}

bool ZoneEnvironment::take_continuous_switch(bool &on) {
    if (!celestial_switched_)
        return false;
    celestial_switched_ = false;
    on = celestial_on_;
    return true;
}

bool ZoneEnvironment::enable_position() {
    if (position_slot_) return true;
    return discover_world_position_slot(ClientText::loaded(reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"))), position_slot_);
}

void ZoneEnvironment::shutdown() {
    if (active_ != this)
        return;
    if (celestial_installed_) {
        if (*reinterpret_cast<const uint32_t *>(celestial_.call + 1) == celestial_relative()) {
            const uint32_t original = uint32_t(celestial_.update - celestial_.call - 5);
            game::write_code(celestial_.call + 1, &original, sizeof original);
        }
        celestial_installed_ = false;
    }
    celestial_want_ = celestial_on_ = celestial_switched_ = false;
    game::remove(reader_detour);   // (left as a pass-through when another tool hooked on top)
    game::remove(producer_detour);
    staged_want_ = staged_ = -1;
    const uint32_t original = uint32_t(hooks_.set_transform - hooks_.projection_call - 5);
    game::write_code(hooks_.projection_call + 1, &original, sizeof original);
    active_ = nullptr;
}

// A's fork: the zone's clock against two guesses: the stock conversion's value (minute and its 60 ms steps) and the
// minute's start alone, each plus a steady distance. A guess counts once the same distance has held from one game minute
// into the next; then the clock is the continuous one (day_ms x 3/2) plus that distance, within the day (5184000).
bool ZoneEnvironment::fork_clock(ZoneEnvironment &env, uint32_t seconds, uint32_t milliseconds, int clock, int &result) {
    if (milliseconds >= 1000 || clock < 0)
        return false;
    const uint32_t day_ms = (seconds % 3456) * 1000 + milliseconds, minute = day_ms / 2400;
    const int start = int(minute * 3600), stock = start + int(((day_ms % 2400) / 60) * 60);
    const auto check = [&](ForkClock &g, int distance) {
        if (distance != g.distance) { g.distance = distance; g.minute = minute; g.held = false; }
        else if (minute != g.minute) g.held = true;
        return g.held;
    };
    const bool by_stock = check(env.fork_stock_, clock - stock), by_minute = check(env.fork_minute_, clock - start);
    const int distance = by_minute ? env.fork_minute_.distance : env.fork_stock_.distance;
    const int state = by_stock || by_minute ? 1 : 0;
    if (state != env.fork_state_ && env.fork_said_ < 8) {   // (each change, the first eight)
        env.fork_state_ = state, ++env.fork_said_;
        log("native: sun and moon clock (fork): the zone's clock %d, the stock value %d (%+d), the minute's start %d (%+d): %s",
            clock, stock, clock - stock, start, clock - start, by_minute ? "smoothed by the minute's distance" :
            by_stock ? "smoothed by the stock distance" : "passed through (no steady distance yet)");
    }
    if (!by_stock && !by_minute)
        return false;
    result = (int(day_ms * 3 / 2) + distance) % 5184000;
    if (result < 0) result += 5184000;
    return true;
}

void __fastcall ZoneEnvironment::celestial_hook(uintptr_t self, void *, int clock) {
    using Update = void (__thiscall *)(uintptr_t, int);
    auto *env = active_;
    // Reached through a patch chained over ours after the environment that installed it shut down (its restore left
    // the call alone): no environment, or a later one that did not install it (its clock layout may be empty).
    if (!env || !env->celestial_installed_) {
        reinterpret_cast<Update>(celestial_stock_)(self, clock);
        return;
    }
    const auto &c = env->celestial_;
    auto &f = env->celestial_frame_;
    ++f.calls;
    f.in = clock;
    int used = clock;
    // The same seconds (with the server offset) and milliseconds the game's own conversion reads, read once (no timer:
    // 1000 ms, which neither switches nor converts).
    const auto timer = *reinterpret_cast<const uintptr_t *>(c.timer);
    const uint32_t seconds = timer ? *reinterpret_cast<const uint32_t *>(timer + c.seconds) +
        *reinterpret_cast<const uint32_t *>(c.server_offset) : 0;
    const uint32_t milliseconds = timer ? *reinterpret_cast<const uint32_t *>(timer + c.milliseconds) : 1000;
    // A changed wish takes effect only near a game minute's start, where the stepped and continuous values agree.
    if (env->celestial_on_ != env->celestial_want_ && milliseconds < 1000 &&
        celestial_switch_allowed((seconds % 3456) * 1000 + milliseconds)) {
        env->celestial_on_ = env->celestial_want_;
        env->celestial_switched_ = true;
    }
    if (env->celestial_on_ || env->staged_ >= 0) {
        // Only the ordinary clock is replaced (by the held hour, else the smooth one); a custom clock, or the zone's fixed
        // time (which the routine uses instead of its argument), keeps the game's value.
        const auto zone = *reinterpret_cast<const uintptr_t *>(c.zone);
        int corrected;
        if (zone && *reinterpret_cast<const int32_t *>(zone + c.fixed) < 0 &&
            continuous_celestial_time(seconds, milliseconds, clock, corrected)) {
            used = env->staged_ >= 0 ? env->staged_ : corrected;
            if (env->celestial_on_) ++f.smoothed;
        } else if (env->celestial_on_) {
            // A's fork: smoothed too where the zone's clock keeps a steady distance from the stock value (seen in Escha
            // Zi'Tah, where every call passed through and its trees' shadows stepped each game minute); a cutscene's held
            // time drifts from both and passes.
            int smooth = 0;
            const int32_t fixed = zone ? *reinterpret_cast<const int32_t *>(zone + c.fixed) : 0;
            if ((!zone || fixed >= 0) && env->fork_said_ < 8 && env->fork_state_ != 2) {   // (why, once a run of them)
                env->fork_state_ = 2, ++env->fork_said_;
                log("native: sun and moon clock (fork): passed through: %s (the zone's clock %d, its fixed time %d)",
                    zone ? "the zone has a fixed time" : "no zone record", clock, int(fixed));
            }
            if (zone && fixed < 0 && fork_clock(*env, seconds, milliseconds, clock, smooth)) {
                used = env->staged_ >= 0 ? env->staged_ : smooth;
                ++f.smoothed;
            } else {
                ++f.passed;
            }
        }
    }
    f.used = used;
    {   // A's fork: the zone's fixed time, for XIris's own clock (darker nights, the moon, seasons: look_helper.inl)
        const auto zone = *reinterpret_cast<const uintptr_t *>(c.zone);
        f.fixed = zone ? *reinterpret_cast<const int32_t *>(zone + c.fixed) : -1;
        if (f.fixed < 0) f.fixed = -1;
    }
    // The stock routine still owns orbit, sun/moon choice, tilt, cutscene
    // overrides and directional-light interpolation. No global time is written.
    reinterpret_cast<Update>(c.update)(self, used);
}

void __fastcall ZoneEnvironment::clock_reader_hook(uintptr_t self, void *, int *out) {
    // The game's answer first; only the ordinary clock becomes the held hour, never a cutscene's or a zone's fixed time.
    reinterpret_cast<void (__thiscall *)(uintptr_t, int *)>(reader_detour.trampoline)(self, out);
    const auto *env = active_;
    if (!env || env->staged_ < 0 || *out != *reinterpret_cast<const int32_t *>(reader.clock))
        return;
    const auto zone = *reinterpret_cast<const uintptr_t *>(reader.zone);
    if (zone && *reinterpret_cast<const int32_t *>(zone + reader.fixed) < 0)
        *out = env->staged_;
}

void ZoneEnvironment::producer_hook() {
    // The game's clock and share of the day first; then, as the reader, the held hour's share in place of the clock's,
    // never a cutscene's or a zone's fixed time.
    reinterpret_cast<void (*)()>(producer_detour.trampoline)();
    const auto *env = active_;
    if (!env || env->staged_ < 0)
        return;
    const auto zone = *reinterpret_cast<const uintptr_t *>(reader.zone);
    if (zone && *reinterpret_cast<const int32_t *>(zone + reader.fixed) < 0)
        *reinterpret_cast<float *>(effect_day) = float(env->staged_) * (1.f / 5184000.f);
}

HRESULT __fastcall ZoneEnvironment::projection_hook(uintptr_t wrapper, void *, DWORD state, const D3DMATRIX *matrix) {
    auto &env = *active_;
    const HRESULT hr = reinterpret_cast<SetTransform>(env.hooks_.set_transform)(wrapper, state, matrix);
    const auto renderer = reinterpret_cast<uintptr_t>(matrix) - env.hooks_.projection_offset;
    const auto slot = *reinterpret_cast<const DWORD *>(renderer + env.hooks_.light_slot_offset);
    ZoneLight sample{};
    env.fresh_ = SUCCEEDED(hr) && SUCCEEDED(env.device_->GetLight(slot, &sample.light)) &&
        sample.light.Type == D3DLIGHT_DIRECTIONAL;
    if (env.fresh_ && sample.light.Direction.y < 0) {
        // Lit from below: the sun at night when the game lights with two. Its moon is then the second light; take it
        // when it is on and from above, the game's own pick when it lights with one.
        const auto second = *reinterpret_cast<const DWORD *>(renderer + env.hooks_.second_slot_offset);
        D3DLIGHT8 moon{};
        BOOL on = FALSE;
        if (second != slot && SUCCEEDED(env.device_->GetLightEnable(second, &on)) && on &&
            SUCCEEDED(env.device_->GetLight(second, &moon)) && moon.Type == D3DLIGHT_DIRECTIONAL && moon.Direction.y >= 0) {
            sample.light = moon;
            ++env.second_light_;
        }
    }
    if (env.fresh_) {
        sample.ambient = *reinterpret_cast<const DWORD *>(renderer + env.hooks_.ambient_offset);
        sample.renderer = renderer;
        if (env.player_.user_handle) {
            const auto &p = env.player_;
            for (const auto handle : {p.user_handle, p.control_handle}) {
                const auto id = *reinterpret_cast<const uint32_t *>(handle + p.handle_id);
                const auto index = *reinterpret_cast<const uint32_t *>(handle + p.handle_index);
                if (id && index < p.limit) {
                    const auto entity = reinterpret_cast<const uintptr_t *>(p.entries)[index];
                    if (entity && *reinterpret_cast<const uint32_t *>(entity + p.entity_id) == id &&
                        (*reinterpret_cast<const uint32_t *>(entity + p.entity_flags) & p.valid_bit)) {
                        sample.player = *reinterpret_cast<const uintptr_t *>(entity + p.actor);
                        if (sample.player)
                            break;
                    }
                }
            }
        }
        if (sample.player && env.position_slot_) {
            const auto table = *reinterpret_cast<const uintptr_t *>(sample.player);
            const auto getter = *reinterpret_cast<const uintptr_t *>(table + env.position_slot_);
            if (!env.position_getter_) {
                // Resolve once when the real local actor is available. Verify
                // LEA [ECX+member]; RET: pointer return, no arguments or writes.
                // Call the actual getter, so neither member offset nor RVA is
                // fixed, and appearance/model/caster discovery is unnecessary.
                const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"));
                if (ClientText::loaded(base).matches(getter, "8D 81 ?? ?? ?? ?? C3")) {
                    env.position_getter_ = getter;
                    log("native: zone environment player position getter +0x%X slot +0x%X",
                        unsigned(getter - base), env.position_slot_);
                } else {
                    env.position_slot_ = 0;
                    log("native: zone environment player position unavailable (unverified local position getter)");
                }
            }
            if (getter && getter == env.position_getter_) {
                using Position = const float *(__thiscall *)(uintptr_t);
                std::memcpy(sample.position.data(), reinterpret_cast<Position>(getter)(sample.player), sizeof sample.position);
                sample.position_ready = true;
            }
        }
        env.light_ = sample;
        ++env.samples_;
        env.publish_(*env.device_, sample);
    }
    return hr;
}

void ZoneEnvironment::end_frame() {
    if (active_ == this && !fresh_)
        ++frames_without_light_;
    fresh_ = false;
    // This frame's arc calls (already handed to the frame recorder): into the session's totals and the recent window
    // the state line reads, then a new frame.
    const auto &f = celestial_frame_;
    celestial_calls_ += f.calls; celestial_smoothed_ += f.smoothed; celestial_passed_ += f.passed;
    window_.smoothed += f.smoothed; window_.passed += f.passed;
    if (++window_frames_ >= 64) {
        recent_ = window_;
        window_ = {};
        window_frames_ = 0;
    }
    celestial_frame_ = {};
}

void ZoneEnvironment::log_stats() const {
    if (active_ != this)
        return;
    if (celestial_installed_)
        log("native: sun and moon clock: %llu arc calls, %llu smoothed, %llu passed through while smoothing was on (now %s)",
            celestial_calls_, celestial_smoothed_, celestial_passed_, celestial_on_ ? "on" : "off");
    const auto &d = light_.light.Direction;
    const auto &c = light_.light.Diffuse;
    log("native: zone environment samples=%llu frames_without_light=%llu second_light=%llu last_direction=(%.6f,%.6f,%.6f) last_diffuse=(%.6f,%.6f,%.6f) ambient=%08lX in_world=%u",
        samples_, frames_without_light_, second_light_, d.x, d.y, d.z, c.r, c.g, c.b, light_.ambient, light_.player != 0);
}

} // namespace xi12::native
