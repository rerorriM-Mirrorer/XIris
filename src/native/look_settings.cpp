#include "look_settings.hpp"
#include "command_file.hpp"
#include "vr/vr_settings.hpp"
#include <psapi.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <mutex>

namespace xi12 { void log(const char *fmt, ...); }   // the renderer's log (src/front/host.cpp)
namespace xi12::native {
namespace {
std::mutex mutex;
std::atomic<uint32_t> revision{0};
bool ready = false;
LookOptions current, start;   // start: the values at start (look_start, then xiris.ini's), for "defaults"
LookOptions base;   // start with the last quality preset picked: what one setting goes back to (default_<key>)
std::string report, state;
CommandFile commands;

// The headset's own settings (vr_settings.cpp), where XIris VR is configured, under the panels' keys (headset_...): the
// Windower panel reads them here, as it cannot call xi12_vr_settings.
std::string headset_values() {
    VrOptions o;
    if (!xi12_vr_settings(&o, sizeof o)) return {};
    char s[512];
    snprintf(s, sizeof s, "headset_ready=1\nheadset_ui_dist=%g\nheadset_ui_size=%g\nheadset_ui_down=%g\nheadset_labelscale=%g\n"
             "headset_cursorscale=%g\nheadset_level=%g\nheadset_follow=%g\nheadset_scale=%g\nheadset_menu_width=%g\nheadset_menu_height=%g\n",
             o.ui_dist, o.ui_size, o.ui_down, o.labelscale, o.cursorscale, o.level, o.follow, o.scale, o.menu_width, o.menu_height);
    return s;
}
// The start values where they differ from the current ones, as default_<key>=<value> lines: the panels put one setting
// back from them. What a quality preset sets goes back to the last preset picked. A key not listed is at that value. (The
// two lists have the same keys in the same order.)
std::string changed_defaults() {
    const std::string now = look_values(current), was = look_values(base);
    std::string out;
    for (size_t a = 0, b = 0; a < now.size() && b < was.size();) {
        const size_t ea = now.find('\n', a), eb = was.find('\n', b);
        if (ea == std::string::npos || eb == std::string::npos) break;
        if (now.compare(a, ea - a, was, b, eb - b) != 0) out += "default_" + was.substr(b, eb - b + 1);
        a = ea + 1, b = eb + 1;
    }
    return out;
}
// Every value, as xi12_look_values and look-command.txt.values give them; the caller holds the mutex.
std::string values_text() {
    return "format=1\nready=" + std::string(ready ? "1" : "0") + "\nrevision=" + std::to_string(current.revision) + "\n" +
        (ready ? look_values(current) + changed_defaults() + state + headset_values() : std::string());
}

bool is(const char *a, const char *b) { return std::strcmp(a, b) == 0; }
bool flag(const char *word, const char *off, const char *on, uint32_t &value) {
    if (is(word, off)) { value = 0; return true; }
    if (is(word, on)) { value = 1; return true; }
    if (is(word, "toggle")) { value = !value; return true; }
    return false;
}
bool number(const char *text, float lo, float hi, float &out) {
    char *end = nullptr;
    const float v = std::strtof(text, &end);
    if (!*text || *end || !(v >= lo && v <= hi)) return false;
    out = v;
    return true;
}
}

bool look_parse_world(const char *text, uint32_t &world) {
    if (is(text, "game")) { world = 0; return true; }
    if (is(text, "screen")) { world = 100; return true; }
    char *end = nullptr;
    const long percent = std::strtol(text, &end, 10);
    if (!*text || *end || percent < 25 || percent > 200) return false;
    world = uint32_t(percent);
    return true;
}

bool look_parse_fps(const char *text, uint32_t lowest, uint32_t &fps) {
    if (is(text, "off")) { fps = 0; return true; }
    if (lowest >= 20 && is(text, "screen")) { fps = 1; return true; }   // (the limit's; behind other windows a number)
    char *end = nullptr;
    const long rate = std::strtol(text, &end, 10);
    if (!*text || *end || rate < long(lowest) || rate > 1000) return false;
    fps = uint32_t(rate);
    return true;
}

// Quality presets (the panel's "Quality Preset"): what costs the graphics card most, in four steps, Ultra everything at its
// fullest. They leave DLSS, path tracing's switch, the frame limit and every look dial (strengths, colours, darkness)
// alone. The fields here are the ones `preset_keys` names in the values (the panels forget their own saved copies of
// them when a preset is picked). `vr_edge` 0 is every pixel in full; above 0, beyond that angle the rays trace a quarter.
namespace {
struct LookPreset {
    const char *name;
    uint32_t detail, sun_cutouts, sun_soft, sun_bounce, lamps_own, lamps_all, ao, ao_bodies, shafts, traced_bounces, traced_lamps;
    float lamp_size, lamps_far, vr_edge;
};
constexpr LookPreset kPresets[LookPresets] = {
    {"low", 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0.f, 1.f, 25.f},
    {"medium", 1, 1, 1, 1, 1, 0, 1, 0, 0, 1, 1, 0.f, 2.f, 35.f},
    {"high", 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 1, 0.21f, 3.f, 45.f},
    {"ultra", 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 2, 0.21f, 5.f, 0.f},
};
}
const char *look_preset_keys() {
    return "sun,detail,sun_cutouts,sun_soft,sun_bounce,lamps_own,lamps_all,ao,ao_bodies,shafts,traced_bounces,traced_lamps,lamp_size,lamps_far,vr_edge";
}
// Off (LookPresetOff): none of XIris's added light, the game's own lighting (the sun's switch off, which takes everything
// built on it along); the other presets' values stay for the next one. Low to Ultra switch the sun on again.
bool look_preset(LookOptions &o, unsigned preset) {
    if (preset == LookPresetOff) { o.sun = 0; return true; }
    if (preset < 1 || preset > LookPresets) return false;
    o.sun = 1;
    const LookPreset &p = kPresets[preset - 1];
    o.detail = p.detail, o.sun_cutouts = p.sun_cutouts, o.sun_soft = p.sun_soft, o.sun_bounce = p.sun_bounce;
    o.lamps_own = p.lamps_own, o.lamps_all = p.lamps_all, o.ao = p.ao, o.ao_bodies = p.ao_bodies, o.shafts = p.shafts;
    o.traced_bounces = p.traced_bounces, o.traced_lamps = p.traced_lamps, o.lamp_size = p.lamp_size, o.lamps_far = p.lamps_far;
    o.vr_edge = p.vr_edge;
    return true;
}
unsigned look_preset_of(const LookOptions &o) {
    for (unsigned i = 0; i < LookPresets; ++i) {
        const LookPreset &p = kPresets[i];
        if (o.detail == p.detail && o.sun_cutouts == p.sun_cutouts && o.sun_soft == p.sun_soft && o.sun_bounce == p.sun_bounce &&
            o.lamps_own == p.lamps_own && o.lamps_all == p.lamps_all && o.ao == p.ao && o.ao_bodies == p.ao_bodies &&
            o.shafts == p.shafts && o.traced_bounces == p.traced_bounces && o.traced_lamps == p.traced_lamps &&
            o.lamp_size == p.lamp_size && o.lamps_far == p.lamps_far && o.vr_edge == p.vr_edge)
            return i + 1;
    }
    return 0;   // (custom: something changed since a preset)
}

LookOptions look_start() {
    LookOptions o;
    o.look = 1;
    o.dlss = DlssOff, o.dlss_last = DlssDlaa;   // (DLSS off until the player picks a mode; "dlss toggle" switches DLAA on)
    o.traced_dlss = DlssQuality;   // (path tracing's own: about twice as fast as DLAA)
    o.vr_dlss = DlssBalanced;
    o.detail = 1;
    o.aniso = 1;
    o.sharpen = 0.1f;
    o.sun = o.sun_own = 1;
    o.rock_soft = 0.1f;
    o.sun_soft = 1, o.sun_size = 0.65f;
    o.sun_horizon = 1, o.sun_horizon_height = 20.f;
    o.sun_path = 0.9f, o.sun_lowest = 20.f, o.sun_tilt = 15.f, o.night = 0.5f;
    o.sun_darkness = 0.3f, o.sun_characters_shade = 0.2f;
    o.sun_bounce = 1;
    o.bounce_strength = 0.75f, o.bounce_colour = 0.75f, o.bounce_floor = 0.35f, o.bounce_lamp_strength = 1.5f;
    o.bounce_caves = 1, o.min_light = 0.75f, o.glow_light = 0.5f;
    o.lamps_own = 1;
    o.lamp_strength = 1.75f, o.lamp_reach = 3.f, o.lamp_size = 0.21f;
    o.lamps_place = o.lamps_add = o.lamps_body = o.lamps_single = o.lamps_models = o.lamps_all = 1;
    o.ao = 1, o.ao_strength = 1.f, o.ao_radius = 2.5f, o.ao_bodies = 1;
    o.bodies_pixel = 1;
    o.dlss_effects = 1;
    o.shafts = 1;
    o.glows = 0, o.glows_still = 1;   // the big far glows hidden; held still if shown
    o.lamp_halos = 0;   // the game's glow cards at lamps hidden: the lamps' own light instead
    look_preset(o, 2);   // Medium's values, for when the lighting is switched on without a preset picked
    look_preset(o, LookPresetOff);   // starting with the game's own lighting: the player picks a preset to add ours
    return o;
}

void look_read_ini(LookOptions &o, const std::function<std::string(const char *key)> &get,
                   const std::function<void(const std::string &line)> &complain) {
    const auto bad = [&](const char *key, const std::string &text, const char *takes) {
        complain(std::string(key) + " = " + text + " not understood (" + takes + "); the start value stays");
    };
    // Two words each: the first is 0, the second 1.
    static const struct { const char *key, *off, *on; uint32_t LookOptions::*field; } words[] = {
        {"native.look", "off", "on", &LookOptions::look}, {"native.scene_resize", "game", "sharp", &LookOptions::resize},
        {"native.names_after", "off", "on", &LookOptions::names_after}, {"native.motion", "off", "on", &LookOptions::motion},
        {"native.jitter", "off", "on", &LookOptions::jitter}, {"native.mip_bias", "off", "on", &LookOptions::mip_bias},
        {"native.aniso", "off", "on", &LookOptions::aniso},
        {"native.rt_sun", "off", "on", &LookOptions::sun}, {"native.rt_sun_cutouts", "off", "on", &LookOptions::sun_cutouts},
        {"native.rt_sun_characters", "off", "on", &LookOptions::sun_characters},
        {"native.rt_sun_turned", "off", "on", &LookOptions::sun_turned}, {"native.rt_sun_own", "off", "on", &LookOptions::sun_own},
        {"native.rt_sun_rock", "round", "flat", &LookOptions::sun_rock}, {"native.rt_sun_layers", "off", "on", &LookOptions::sun_layers},
        {"native.rt_sun_layers_drawn", "off", "on", &LookOptions::sun_layers_drawn},
        {"native.rt_sun_all", "off", "on", &LookOptions::sun_all}, {"native.rt_sun_soft", "off", "on", &LookOptions::sun_soft},
        {"native.rt_sun_maps", "off", "on", &LookOptions::sun_maps},
        {"native.rt_sun_horizon", "off", "on", &LookOptions::sun_horizon}, {"native.rt_sun_hold", "off", "on", &LookOptions::sun_hold},
        {"native.rt_sun_smooth", "off", "on", &LookOptions::sun_smooth}, {"native.rt_bounce", "off", "on", &LookOptions::sun_bounce},
        {"native.rt_bounce_lamps", "off", "on", &LookOptions::bounce_lamps},
        {"native.rt_bounce_caves", "off", "on", &LookOptions::bounce_caves},
        {"native.rt_bounce_ours", "off", "on", &LookOptions::bounce_ours}, {"native.rt_lamps", "off", "on", &LookOptions::lamps_own},
        {"native.rt_lamps_characters", "off", "on", &LookOptions::lamps_marked},
        {"native.rt_lamps_place", "off", "on", &LookOptions::lamps_place}, {"native.rt_lamps_add", "off", "on", &LookOptions::lamps_add},
        {"native.rt_lamps_balls", "off", "on", &LookOptions::lamps_balls}, {"native.rt_lamps_all", "off", "on", &LookOptions::lamps_all},
        {"native.rt_lamps_single", "off", "on", &LookOptions::lamps_single},
        {"native.rt_lamps_models", "off", "on", &LookOptions::lamps_models},
        {"native.rt_lamps_flames", "off", "on", &LookOptions::lamps_flames},
        {"native.rt_lamps_plants", "off", "on", &LookOptions::lamps_plants},
        {"native.rt_lamps_crystals", "off", "on", &LookOptions::lamps_crystals},
        {"native.rt_lamps_windows", "off", "on", &LookOptions::lamps_windows},
        {"native.rt_lamps_body", "off", "on", &LookOptions::lamps_body},
        {"native.rt_lamps_enclosed", "off", "on", &LookOptions::lamps_enclosed}, {"native.rt_ao", "off", "on", &LookOptions::ao},
        {"native.rt_ao_characters", "off", "on", &LookOptions::ao_bodies},
        {"native.rt_characters_pixel", "off", "on", &LookOptions::bodies_pixel},
        {"native.dlss_effects", "off", "on", &LookOptions::dlss_effects},
        {"native.rt_traced", "off", "on", &LookOptions::traced}, {"native.rt_traced_dome", "off", "on", &LookOptions::traced_dome},
        {"native.rt_traced_regen", "off", "on", &LookOptions::traced_regen},
        {"native.rt_traced_surfaces", "off", "on", &LookOptions::traced_surfaces},
        {"native.rt_traced_screen", "off", "on", &LookOptions::traced_screen},
        {"native.gear_shine", "off", "on", &LookOptions::gear_shine}, {"native.cel", "off", "on", &LookOptions::cel},
        {"native.rt_shafts", "off", "on", &LookOptions::shafts}, {"native.glows", "off", "on", &LookOptions::glows},
        {"native.glows_still", "off", "on", &LookOptions::glows_still}, {"native.lamp_halos", "off", "on", &LookOptions::lamp_halos}, {"native.eyes", "off", "on", &LookOptions::eyes},
    };
    for (const auto &w : words) {
        const std::string text = get(w.key);
        if (text.empty()) continue;
        if (text == w.off || text == w.on) o.*w.field = text == w.on ? 1 : 0;
        else bad(w.key, text, (std::string(w.off) + " or " + w.on).c_str());
    }
    static const struct { const char *key; float lo, hi; float LookOptions::*field; } numbers[] = {
        {"native.rt_sun_strength", 0, 1, &LookOptions::sun_strength}, {"native.rt_sun_turned_gate", 0.25f, 20, &LookOptions::sun_turned_gate},
        {"native.rt_sun_size", 0.1f, 2, &LookOptions::sun_size}, {"native.vr_edge", 0, 60, &LookOptions::vr_edge},
        {"native.rt_sun_rocksoft", 0, 1, &LookOptions::rock_soft}, {"native.rt_sun_plantself", 0, 1, &LookOptions::plant_self},
        {"native.rt_sun_horizon_height", 2, 30, &LookOptions::sun_horizon_height}, {"native.rt_sun_path", 0.3f, 1, &LookOptions::sun_path},
        {"native.rt_sun_tilt", -45, 45, &LookOptions::sun_tilt}, {"native.night", 0, 1, &LookOptions::night}, {"native.mist", 0, 1, &LookOptions::mist}, {"native.sharpen", 0, 1, &LookOptions::sharpen},
        {"native.cel_outline", 0, 1, &LookOptions::cel_outline}, {"native.cel_width", 0.5f, 4, &LookOptions::cel_width},
        {"native.cel_detail", 0, 1, &LookOptions::cel_detail}, {"native.cel_fade", 0, 200, &LookOptions::cel_fade},
        {"native.cel_shade", 0, 1, &LookOptions::cel_shade}, {"native.cel_tones", 2, 8, &LookOptions::cel_tones},
        {"native.rt_sun_lowest", 0, 40, &LookOptions::sun_lowest}, {"native.rt_sun_darkness", -1, 1, &LookOptions::sun_darkness},
        {"native.rt_sun_characters_shade", 0, 1, &LookOptions::sun_characters_shade},
        {"native.rt_paint_shade", 0, 1, &LookOptions::paint_shade}, {"native.air_fog", 0, 1, &LookOptions::air_fog},
        {"native.rt_streaks", 0, 1, &LookOptions::streaks}, {"native.rt_halos", 0, 1, &LookOptions::halos},
        {"native.rt_traced_water", 0, 1, &LookOptions::traced_water}, {"native.material_maps", 0, 3, &LookOptions::material_maps},
        {"native.rt_traced_bodies", 0.5f, 3, &LookOptions::traced_characters},
        {"native.rt_traced_shine", 0, 1, &LookOptions::traced_shine}, {"native.rt_traced_rough", 0.05f, 1, &LookOptions::traced_rough},
        {"native.rt_traced_sky", 0, 1, &LookOptions::traced_sky},
        {"native.rt_spell_light", 0, 3, &LookOptions::spell_light}, {"native.rt_spell_reach", 3, 15, &LookOptions::spell_reach},
        {"native.rt_personal_strength", 0, 3, &LookOptions::personal_strength},   // (A's fork: a light of your own)
        {"native.rt_personal_reach", 2, 15, &LookOptions::personal_reach}, {"native.rt_personal_height", 0.5f, 4, &LookOptions::personal_height},
        {"native.rt_target_strength", 0, 3, &LookOptions::target_strength}, {"native.rt_target_reach", 2, 15, &LookOptions::target_reach},
        {"native.rt_target_height", 0, 3, &LookOptions::target_height}, {"native.rt_spell_fade", 0, 5, &LookOptions::spell_fade}, {"native.rt_personal_flicker", 0, 1, &LookOptions::personal_flicker},
        {"native.rt_bounce_strength", 0, 3, &LookOptions::bounce_strength}, {"native.rt_bounce_sky", 0, 3, &LookOptions::bounce_sky},
        {"native.rt_bounce_back", 0, 1, &LookOptions::bounce_back}, {"native.rt_bounce_colour", 0, 1, &LookOptions::bounce_colour},
        {"native.rt_bounce_floor", 0, 1, &LookOptions::bounce_floor}, {"native.rt_bounce_speed", 0.05f, 1, &LookOptions::bounce_speed},
        {"native.rt_bounce_lamp_strength", 0, 3, &LookOptions::bounce_lamp_strength},
        {"native.rt_cave_light", 0, 2, &LookOptions::cave_light}, {"native.rt_min_light", 0, 3, &LookOptions::min_light}, {"native.rt_glow_light", 0, 1, &LookOptions::glow_light}, {"native.rt_lamps_strength", 0, 3, &LookOptions::lamp_strength},
        {"native.rt_lamps_reach", 1, 4, &LookOptions::lamp_reach}, {"native.rt_lamps_size", 0, 1, &LookOptions::lamp_size}, {"native.rt_lamps_far", 1, 5, &LookOptions::lamps_far},
        {"native.rt_ao_strength", 0, 1, &LookOptions::ao_strength}, {"native.rt_ao_radius", 0.25f, 4, &LookOptions::ao_radius},
        {"native.rt_shafts_strength", 0, 2, &LookOptions::shaft_strength}, {"native.eyes_strength", 0, 1, &LookOptions::eyes_strength},
        {"native.eyes_speed", 0.5f, 10, &LookOptions::eyes_speed},
    };
    for (const auto &n : numbers) {
        const std::string text = get(n.key);
        if (text.empty()) continue;
        if (!number(text.c_str(), n.lo, n.hi, o.*n.field)) {
            char takes[48];
            std::snprintf(takes, sizeof takes, "%g to %g", double(n.lo), double(n.hi));
            bad(n.key, text, takes);
        }
    }
    // Path tracing's Character Brightness by its older name, from before it took in the sun's share: that 1.3 is today's 1.
    if (const std::string text = get("native.rt_traced_characters"); !text.empty() && get("native.rt_traced_bodies").empty()) {
        float old = 0;
        if (number(text.c_str(), 0.5f, 3, old)) o.traced_characters = std::clamp(old / 1.3f, 0.5f, 3.f);
        else bad("native.rt_traced_characters", text, "0.5 to 3");
    }
    // Whole numbers, 0 off and anything else on (as the renderer's other integer keys).
    static const struct { const char *key; uint32_t LookOptions::*field; } whole[] = {
        {"native.vsync", &LookOptions::vsync}, {"native.legacy_shadows", &LookOptions::game_shadows},
        {"native.full_detail", &LookOptions::detail}, {"native.vr_spacewarp", &LookOptions::vr_spacewarp},
        {"native.rt_personal", &LookOptions::personal},   // (A's fork: a light of your own)
        {"native.rt_named", &LookOptions::named},         // (A's fork: lights on named things)
    };
    for (const auto &w : whole) {
        const std::string text = get(w.key);
        if (text.empty()) continue;
        char *end = nullptr;
        const long v = std::strtol(text.c_str(), &end, 10);
        if (*end) bad(w.key, text, "0 or 1");
        else o.*w.field = v != 0;
    }
    // The frame limit; the test aid it replaces (native.max_fps, a number, 0 none) still read where it is the only one.
    if (const std::string text = get("native.fps_limit"); !text.empty()) {
        if (!look_parse_fps(text.c_str(), 20, o.fps_limit)) bad("native.fps_limit", text, "off, screen or 20 to 1000");
    } else if (const std::string old = get("native.max_fps"); !old.empty()) {
        if (!look_parse_fps(old == "0" ? "off" : old.c_str(), 20, o.fps_limit)) bad("native.max_fps", old, "0 or 20 to 1000");
    }
    if (const std::string text = get("native.fps_background"); !text.empty() && !look_parse_fps(text.c_str(), 5, o.fps_background))
        bad("native.fps_background", text, "off or 5 to 1000");
    if (const std::string text = get("native.cutscene_speed"); !text.empty()) {
        char *end = nullptr;
        const long speed = text == "off" ? 1 : std::strtol(text.c_str(), &end, 10);
        if ((text != "off" && *end) || speed < 1 || speed > 6) bad("native.cutscene_speed", text, "off or 1 to 6");
        else o.cutscene_speed = uint32_t(speed);
    }
    if (const std::string text = get("native.framegen"); !text.empty()) {
        if (text == "off" || text == "2x" || text == "3x" || text == "4x") o.framegen = text == "off" ? 0 : uint32_t(text[0] - '1');
        else bad("native.framegen", text, "off, 2x, 3x or 4x");
    }
    if (const std::string text = get("native.framegen_by"); !text.empty()) {   // who makes those frames
        if (text == "auto" || text == "dlss" || text == "fsr") o.framegen_by = text == "auto" ? UpscalerAuto : text == "dlss" ? UpscalerDlss : UpscalerFsr;
        else bad("native.framegen_by", text, "auto, dlss or fsr");
    }
    if (const std::string text = get("native.world_size"); !text.empty() && !look_parse_world(text.c_str(), o.world))
        bad("native.world_size", text, "game, screen or 25 to 200");
    if (const std::string text = get("native.look_helper"); !text.empty()) {
        if (text == "mark") o.helper = HelperMark;
        else if (text == "on" || text == "off") o.helper = text == "on" ? HelperOn : HelperOff;
        else bad("native.look_helper", text, "off, on or mark");
    }
    static const char *modes[DlssModes] = {"off", "dlaa", "quality", "balanced", "performance"};
    if (const std::string text = get("native.rt_traced_dlss"); !text.empty()) {   // DLSS's mode while path tracing is on
        static const char *own[DlssModes] = {"same", "dlaa", "quality", "balanced", "performance"};
        const auto m = std::find_if(std::begin(own), std::end(own), [&](const char *w) { return text == w; });
        if (m == std::end(own)) bad("native.rt_traced_dlss", text, "same, dlaa, quality, balanced or performance");
        else o.traced_dlss = uint32_t(m - std::begin(own));
    }
    for (const auto &[key, field] : {std::pair{"native.dlss", &LookOptions::dlss}, std::pair{"native.vr_dlss", &LookOptions::vr_dlss}}) {
        const std::string text = get(key);
        if (text.empty()) continue;
        const auto m = std::find_if(std::begin(modes), std::end(modes), [&](const char *w) { return text == w; });
        if (m == std::end(modes)) { bad(key, text, "off, dlaa, quality, balanced or performance"); continue; }
        o.*field = uint32_t(m - std::begin(modes));
    }
    if (o.dlss) o.dlss_last = o.dlss;
    if (const std::string text = get("native.upscaler"); !text.empty()) {   // which upscaler runs those modes
        static const char *names[Upscalers] = {"auto", "dlss", "fsr"};
        const auto m = std::find_if(std::begin(names), std::end(names), [&](const char *w) { return text == w; });
        if (m == std::end(names)) bad("native.upscaler", text, "auto, dlss or fsr");
        else o.upscaler = uint32_t(m - std::begin(names));
    }
}
// A's fork: its own words, apart from upstream's chain (one chain too long for MSVC: C1061). True when the line was one of
// them, with `ok` whether it was right.
bool fork_option(int n, const char *verb, const char *word, const char *count, LookOptions &next, bool &ok) {
    if (false) {
    // A's fork: a light of your own, following the character (effect_lights.inl's personal_light_slot)
    } else if (n == 3 && is(verb, "lamps") && is(word, "personal")) {   // on, off or toggle
        ok = flag(count, "off", "on", next.personal);
    } else if (n == 3 && is(verb, "lamps") && is(word, "personalstrength")) {   // ... its strength, 0 to 3
        ok = number(count, 0, 3, next.personal_strength);
    } else if (n == 3 && is(verb, "lamps") && is(word, "personalreach")) {   // ... how far it carries, 2 to 15 units
        ok = number(count, 2, 15, next.personal_reach);
    } else if (n == 3 && is(verb, "lamps") && is(word, "personalheight")) {   // ... units above the character's feet, 0.5 to 4
        ok = number(count, 0.5f, 4, next.personal_height);
    } else if (n == 3 && is(verb, "lamps") && is(word, "personalcolour")) {   // ... its colour, 0 to PersonalColours - 1
        float colour = 0;
        ok = number(count, 0, float(PersonalColours - 1), colour);
        if (ok) next.personal_colour = uint32_t(colour + 0.5f);
    } else if (n == 3 && is(verb, "lamps") && is(word, "personalwhen")) {   // ... 0 always, 1 night and dark zones, 2 night
        float when = 0;
        ok = number(count, 0, 2, when);
        if (ok) next.personal_when = uint32_t(when + 0.5f);
    // A's fork: a light at your target's feet (effect_lights.inl's target_light_slot)
    } else if (n == 3 && is(verb, "lamps") && is(word, "target")) {   // on, off or toggle
        ok = flag(count, "off", "on", next.target);
    } else if (n == 3 && is(verb, "lamps") && is(word, "targetstrength")) {   // ... its strength, 0 to 3
        ok = number(count, 0, 3, next.target_strength);
    } else if (n == 3 && is(verb, "lamps") && is(word, "targetreach")) {   // ... how far it carries, 2 to 15 units
        ok = number(count, 2, 15, next.target_reach);
    } else if (n == 3 && is(verb, "lamps") && is(word, "targetheight")) {   // ... units over the target's feet, 0 to 3
        ok = number(count, 0, 3, next.target_height);
    } else if (n == 3 && is(verb, "lamps") && is(word, "targetcolour")) {   // ... its colour, 0 to PersonalColours - 1
        float colour = 0;
        ok = number(count, 0, float(PersonalColours - 1), colour);
        if (ok) next.target_colour = uint32_t(colour + 0.5f);
    } else if (n == 3 && is(verb, "lamps") && is(word, "targetmove")) {   // ... to a new target: fade (or 0), glide (or 1)
        if (is(count, "fade")) next.target_glide = 0, ok = true;
        else if (is(count, "glide")) next.target_glide = 1, ok = true;
        else { float glide = 0; ok = number(count, 0, 1, glide); if (ok) next.target_glide = glide >= 0.5f; }
    } else if (n == 3 && is(verb, "lamps") && is(word, "spellfade")) {   // spells' light fading after them, 0 to 5 seconds
        ok = number(count, 0, 5, next.spell_fade);
    } else if (n == 3 && is(verb, "lamps") && is(word, "targetglide")) {   // the target light's glide, 0.04 to 0.4 a frame
        ok = number(count, 0.04f, 0.4f, next.target_glide_speed);
    } else if (n == 3 && is(verb, "sun") && is(word, "seasons")) {   // seasons by the Vana'diel calendar: on, off
        ok = flag(count, "off", "on", next.seasons);
    } else if (n == 3 && is(verb, "sun") && is(word, "seasontilt")) {   // ... the midwinter tilt, 0 to 45 degrees
        ok = number(count, 0, 45, next.season_tilt);
    } else if (n == 3 && is(verb, "sun") && is(word, "smallsoft")) {   // small shadows' softness, 0 to 0.5 units wide
        ok = number(count, 0, 0.5f, next.small_soft);
    } else if (n == 3 && is(verb, "lamps") && is(word, "personaltoward")) {   // toward the camera, -4 to 4 units
        ok = number(count, -4, 4, next.personal_toward);
    } else if (n == 3 && is(verb, "lamps") && is(word, "targettoward")) {
        ok = number(count, -4, 4, next.target_toward);
    } else if (n == 3 && is(verb, "lamps") && is(word, "casttoward")) {
        ok = number(count, -4, 4, next.cast_toward);
    } else if (n == 3 && is(verb, "sun") && is(word, "moonphase")) {   // the moon's phases in its light, 0 to 1
        ok = number(count, 0, 1, next.moon_phase);
    } else if (n == 3 && is(verb, "lamps") && is(word, "cast")) {   // casting glows' strength, 0 to 3
        ok = number(count, 0, 3, next.cast_light);
    } else if (n == 3 && is(verb, "lamps") && is(word, "castreach")) {   // ... how far they carry, 2 to 10 units
        ok = number(count, 2, 10, next.cast_reach);
    } else if (n == 3 && is(verb, "lamps") && is(word, "castself")) {
        ok = flag(count, "off", "on", next.cast_self);
    } else if (n == 3 && is(verb, "lamps") && is(word, "castparty")) {
        ok = flag(count, "off", "on", next.cast_party);
    } else if (n == 3 && is(verb, "lamps") && is(word, "castothers")) {
        ok = flag(count, "off", "on", next.cast_others);
    } else if (n == 3 && is(verb, "lamps") && is(word, "castmobs")) {
        ok = flag(count, "off", "on", next.cast_mobs_ours);
    } else if (n == 3 && is(verb, "lamps") && is(word, "castothermobs")) {
        ok = flag(count, "off", "on", next.cast_mobs_others);
    } else if (n == 3 && is(verb, "lamps") && is(word, "named")) {   // lights on named things (named_lights.inl): on, off
        ok = flag(count, "off", "on", next.named);
    } else if (n == 3 && is(verb, "lamps") && is(word, "personalflicker")) {   // the personal light wavering, 0 to 1
        ok = number(count, 0, 1, next.personal_flicker);
    } else return false;
    return true;
}


bool look_apply_command(LookOptions &o, const char *line) {
    if (!line || strnlen(line, 256) == 256) return false;
    // (A's fork: 32 wide: "personalstrength", 16 letters, was cut to 15 and never matched)
    char verb[32]{}, word[32]{}, count[32]{}, value[32]{}, extra[2]{};
    const int n = std::sscanf(line, "%31s %31s %31s %31s %1s", verb, word, count, value, extra);
    LookOptions next = o;
    bool ok = false;
    if (fork_option(n, verb, word, count, next, ok)) {   // (A's fork's words first)
    } else if (n == 1) {
        ok = is(verb, "status") || flag(verb, "off", "on", next.look);   // "on", "off", "toggle" switch the master
    } else if (n == 2) {
        if (is(verb, "look")) ok = flag(word, "off", "on", next.look);
        else if (is(verb, "resize")) ok = flag(word, "game", "sharp", next.resize);
        else if (is(verb, "names")) ok = flag(word, "before", "after", next.names_after);
        else if (is(verb, "motion")) ok = flag(word, "off", "on", next.motion);
        else if (is(verb, "aniso")) ok = flag(word, "off", "on", next.aniso);   // 16x filtering of the world's textures
        else if (is(verb, "sharpen")) ok = number(word, 0, 1, next.sharpen);   // sharpening after DLSS, 0 to 1
        else if (is(verb, "cel")) ok = flag(word, "off", "on", next.cel);   // Cel Shading: its outlines and flat tones
        else if (is(verb, "night")) ok = number(word, 0, 1, next.night);   // darker nights, 0 to 1
        else if (is(verb, "mist")) ok = number(word, 0, 1, next.mist);   // ground mist, 0 to 1
        else if (is(verb, "traced")) ok = flag(word, "off", "on", next.traced);   // path tracing
        else if (is(verb, "preset")) {   // a quality preset: off, low, medium, high or ultra (look_preset)
            if (is(word, "off")) ok = look_preset(next, LookPresetOff);
            for (unsigned i = 0; i < LookPresets && !ok; ++i)
                if (is(word, kPresets[i].name)) ok = look_preset(next, i + 1);
        }
        else if (is(verb, "jitter")) {   // "toggle" from big is off
            ok = flag(word, "off", "on", next.jitter);
            if (ok) next.jitter_frames = 0;
        } else if (is(verb, "mipbias")) ok = flag(word, "off", "on", next.mip_bias);
        else if (is(verb, "helper")) {   // "toggle": off to on, on or mark to off
            if (is(word, "mark")) { next.helper = HelperMark; ok = true; }
            else if (is(word, "toggle")) { next.helper = next.helper ? HelperOff : HelperOn; ok = true; }
            else ok = flag(word, "off", "on", next.helper);
            if (ok && next.helper) ++next.helper_serial;   // asking for it again is a new try after a failure
        } else if (is(verb, "sun")) {   // the ray-traced sun and moon shadows
            ok = flag(word, "off", "on", next.sun);
        } else if (is(verb, "eyes")) {   // eyes that adapt to brightness (the helper's last step)
            ok = flag(word, "off", "on", next.eyes);
            if (ok && next.eyes) ++next.helper_serial;   // it needs the helper: a new try after a failure too
        } else if (is(verb, "lamps")) {   // lamps and torches as our own lights (with our own sun light)
            ok = flag(word, "off", "on", next.lamps_own);
        } else if (is(verb, "ao")) {   // contact shading (ambient occlusion; with our own sun light)
            ok = flag(word, "off", "on", next.ao);
        } else if (is(verb, "shafts")) {   // light shafts (with the sun and moon shadows)
            ok = flag(word, "off", "on", next.shafts);
        } else if (is(verb, "glows")) {   // the game's big far glow cards: drawn, or not
            ok = flag(word, "off", "on", next.glows);
        } else if (is(verb, "vsync")) {   // vertical sync, live (outside the master)
            ok = flag(word, "off", "on", next.vsync);
        } else if (is(verb, "spacewarp")) {   // VR: the headset program's warp of the eyes, live
            ok = flag(word, "off", "on", next.vr_spacewarp);
        } else if (is(verb, "cutscene")) {   // cutscenes played faster: off (1) or 2 to 6 times, live
            char *end = nullptr;
            const long speed = is(word, "off") ? 1 : std::strtol(word, &end, 10);
            if ((is(word, "off") || !*end) && speed >= 1 && speed <= 6) { next.cutscene_speed = uint32_t(speed); ok = true; }
        } else if (is(verb, "framegen")) {   // frame generation: off, 2x, 3x, 4x or toggle
            if (is(word, "2x") || is(word, "3x") || is(word, "4x")) { next.framegen = uint32_t(word[0] - '1'); ok = true; }
            else ok = flag(word, "off", "on", next.framegen);   // ("on" as 2x)
            if (ok && next.framegen) ++next.helper_serial;      // it needs the helper: a new try after a failure too
        } else if (is(verb, "fps")) {   // the frame limit, live (outside the master): off, screen or 20 to 1000
            ok = look_parse_fps(word, 20, next.fps_limit);
        } else if (is(verb, "gameshadows")) {   // the game's own character shadows, live (outside the master)
            ok = flag(word, "off", "on", next.game_shadows);
        } else if (is(verb, "detail")) {   // full detail at every distance, ours and the game's, live (outside the master)
            ok = flag(word, "off", "on", next.detail);
        } else if (is(verb, "dlss")) {   // off, a mode, next (DLAA, Quality, Balanced, Performance, round), or toggle
            static const char *modes[DlssModes] = {"off", "dlaa", "quality", "balanced", "performance"};
            for (uint32_t m = 0; m < DlssModes; ++m)
                if (is(word, modes[m])) { next.dlss = m; ok = true; }
            if (ok && next.dlss) next.dlss_last = next.dlss;
            if (is(word, "next")) { next.dlss = next.dlss_last = next.dlss ? next.dlss % DlssPerformance + 1 : next.dlss_last; ok = true; }
            if (is(word, "toggle")) { next.dlss = next.dlss ? DlssOff : next.dlss_last; ok = true; }
            if (ok && next.dlss) ++next.helper_serial;   // a new try after a failure too
        } else if (is(verb, "upscaler")) {   // which upscaler runs the modes: auto, dlss or fsr (a new try too)
            static const char *names[Upscalers] = {"auto", "dlss", "fsr"};
            for (uint32_t u = 0; u < Upscalers; ++u)
                if (is(word, names[u])) { next.upscaler = u; ++next.helper_serial; ok = true; }
        }
        else if (is(verb, "view")) {   // the check views; "next" cycles them on the add-on's key
            static const char *names[ViewCount] = {"off", "motion", "error", "depth", "kind", "sun", "sunonly", "nosun", "bounce", "meters", "rays", "closed", "truth", "between"};
            if (is(word, "next")) { next.view = (next.view + 1) % ViewCount; ok = true; }
            else for (uint32_t v = 0; v < ViewCount; ++v) if (is(word, names[v])) { next.view = v; ok = true; }
            if (ok) next.traced_view = next.ao_view = 0;   // one view at a time (what each holds can clash)
        } else if (is(verb, "stats")) {
            char *end = nullptr;
            const long frames = std::strtol(word, &end, 10);
            if (*end == 0 && frames >= 1 && frames <= 3600) { next.stats_frames = uint32_t(frames); ++next.stats_serial; ok = true; }
        } else if (is(verb, "world")) {
            if (is(word, "next")) {   // the cycle on the add-on's key: game, screen, 75 %, 50 %, game
                next.world = next.world == 0 ? 100 : next.world == 100 ? 75 : next.world == 75 ? 50 : 0;
                ok = true;
            } else ok = look_parse_world(word, next.world);
        }
    } else if (n == 3 && is(verb, "cel")) {   // Cel Shading's values (they show only while "cel on")
        if (is(word, "outline")) ok = number(count, 0, 1, next.cel_outline);   // the outlines, 0 (none) to 1
        else if (is(word, "width")) ok = number(count, 0.5f, 4, next.cel_width);   // their width, 1080-line pixels
        else if (is(word, "detail")) ok = number(count, 0, 1, next.cel_detail);   // lines at folds, 0 to 1
        else if (is(word, "fade")) ok = number(count, 0, 200, next.cel_fade);   // lines thin out from this distance
        else if (is(word, "shade")) ok = number(count, 0, 1, next.cel_shade);   // the flat tones, 0 (none) to 1
        else if (is(word, "tones")) ok = number(count, 2, 8, next.cel_tones);   // how many
    } else if (n == 3 && is(verb, "sun") && is(word, "strength")) {   // 0 to 1: how much of the sun's share a shadow takes
        ok = number(count, 0, 1, next.sun_strength);
    } else if (n == 3 && is(verb, "sun") && is(word, "cutouts")) {   // trees, bushes, grass, fences and grilles cast too
        ok = flag(count, "off", "on", next.sun_cutouts);
    } else if (n == 3 && is(verb, "sun") && is(word, "characters")) {   // players, NPCs and monsters in the shadows too
        ok = flag(count, "off", "on", next.sun_characters);
    } else if (n == 3 && is(verb, "sun") && is(word, "smooth")) {   // the sun and moon move smoothly (at the next game minute)
        ok = flag(count, "off", "on", next.sun_smooth);
    } else if (n == 3 && is(verb, "sun") && is(word, "stage")) {   // the sun and moon held at sun_hour, not the game's clock
        ok = flag(count, "off", "on", next.sun_stage);
    } else if (n == 3 && is(verb, "sun") && is(word, "run")) {   // ... or the day sped up from sun_hour, until off
        ok = flag(count, "off", "on", next.sun_run);
    } else if (n == 3 && is(verb, "sun") && is(word, "daylength")) {   // ... a whole day in this many real minutes
        ok = number(count, 0.25f, 10, next.sun_day_minutes);
    } else if (n == 3 && is(verb, "sun") && is(word, "hour")) {   // ... which hour: 0 to 24, as 18.5 or 18:30
        int h = 0, m = 0;
        char tail = 0;
        if (std::sscanf(count, "%d:%d%c", &h, &m, &tail) == 2 && h >= 0 && h <= 24 && m >= 0 && m < 60 && h * 60 + m <= 1440) {
            next.sun_hour = h + m / 60.f;
            ok = true;
        } else ok = !std::strchr(count, ':') && number(count, 0, 24, next.sun_hour);
    } else if (n == 3 && is(verb, "sun") && is(word, "turned")) {   // faces turned from the sun take other objects' shadows
        ok = flag(count, "off", "on", next.sun_turned);
    } else if (n == 4 && is(verb, "sun") && is(word, "turned") && is(count, "gate")) {   // the units their own rock is passed over
        ok = number(value, 0.25f, 20.f, next.sun_turned_gate);
    } else if (n == 3 && is(verb, "sun") && is(word, "own")) {   // our own sun and moon light, from the true faces
        ok = flag(count, "off", "on", next.sun_own);
    } else if (n == 3 && is(verb, "sun") && is(word, "rock")) {   // its rounded-rock mode: round, flat, or toggle
        ok = flag(count, "round", "flat", next.sun_rock);
    } else if (n == 3 && is(verb, "sun") && is(word, "layers")) {   // with it: the game's sun-lit layers take our light too
        ok = flag(count, "off", "on", next.sun_layers);
    } else if (n == 3 && is(verb, "sun") && is(word, "gamelayers")) {   // those layers drawn at all (shadow maps: look_always_on)
        ok = flag(count, "off", "on", next.sun_layers_drawn);
    } else if (n == 3 && is(verb, "sun") && is(word, "everything")) {   // with it: pieces and characters lit by another light add ours
        ok = flag(count, "off", "on", next.sun_all);
    } else if (n == 3 && is(verb, "eyes")) {   // their dials: how strong the passing effect is, the seconds the eye takes
        ok = is(word, "strength") ? number(count, 0, 1, next.eyes_strength) : is(word, "speed") && number(count, 0.5f, 10, next.eyes_speed);
    } else if (n == 3 && is(verb, "sun") && is(word, "soft")) {   // with it: soft shadow edges
        ok = flag(count, "off", "on", next.sun_soft);
    } else if (n == 3 && is(verb, "sun") && is(word, "maps")) {   // shadow maps in place of rays
        ok = flag(count, "off", "on", next.sun_maps);
        if (ok && next.sun) ++next.helper_serial;   // changing method can recover from a failed ray or map pass
    } else if (n == 3 && is(verb, "sun") && is(word, "size")) {   // ... by the light's size in degrees
        ok = number(count, 0.1f, 2, next.sun_size);
    } else if (n == 3 && is(verb, "lamps") && is(word, "strength")) {   // lamps and torches as our own lights: how strong
        ok = number(count, 0, 3, next.lamp_strength);
    } else if (n == 3 && is(verb, "lamps") && is(word, "reach")) {   // ... and how far, in the game's reaches
        ok = number(count, 1, 4, next.lamp_reach);
    } else if (n == 3 && is(verb, "lamps") && is(word, "size")) {   // ... and how wide a lamp is (soft shadow edges; 0: hard)
        ok = number(count, 0, 1, next.lamp_size);
    } else if (n == 3 && is(verb, "lamps") && is(word, "place")) {   // ... each lit from the lamp you see
        ok = flag(count, "off", "on", next.lamps_place);
    } else if (n == 3 && is(verb, "lamps") && is(word, "add")) {   // ... lamps without a light given one
        ok = flag(count, "off", "on", next.lamps_add);
    } else if (n == 3 && is(verb, "lamps") && is(word, "balls")) {   // ... each shown as a ball of its colour (a check)
        ok = flag(count, "off", "on", next.lamps_balls);
    } else if (n == 3 && is(verb, "lamps") && is(word, "body")) {   // ... a lamp's glass lit from inside
        ok = flag(count, "off", "on", next.lamps_body);
    } else if (n == 3 && is(verb, "lamps") && is(word, "far")) {   // the zone's lamps stay in sight this many times farther away
        ok = number(count, 1, 5, next.lamps_far);
    } else if (n == 3 && is(verb, "lamps") && is(word, "single")) {   // ... none for a lamp with a game light near
        ok = flag(count, "off", "on", next.lamps_single);
    } else if (n == 3 && is(verb, "lamps") && is(word, "models")) {   // ... lanterns the game leaves dark lit as their lit copies
        ok = flag(count, "off", "on", next.lamps_models);
    } else if (n == 3 && is(verb, "lamps") && is(word, "flames")) {   // ... every flame and lamp lit from its own picture (a trial)
        ok = flag(count, "off", "on", next.lamps_flames);
    } else if (n == 3 && is(verb, "lamps") && is(word, "plants")) {   // ... glowing plants and mushrooms are lamps too
        ok = flag(count, "off", "on", next.lamps_plants);
    } else if (n == 3 && is(verb, "lamps") && is(word, "crystals")) {   // ... crystals are lamps
        ok = flag(count, "off", "on", next.lamps_crystals);
    } else if (n == 3 && is(verb, "lamps") && is(word, "windows")) {   // ... lit windows are lamps
        ok = flag(count, "off", "on", next.lamps_windows);
    } else if (n == 3 && is(verb, "lamps") && is(word, "all")) {   // every lamp in view lit, not only the nearest 32
        ok = flag(count, "off", "on", next.lamps_all);
    } else if (n == 3 && is(verb, "cave") && is(word, "light")) {   // Cave Brightness: caves, rooms and covered places
        ok = number(count, 0, 2, next.cave_light);
    } else if (n == 3 && is(verb, "lamps") && is(word, "enclosed")) {   // where no sky is seen: lit as in a cave
        ok = flag(count, "off", "on", next.lamps_enclosed);
    } else if (n == 3 && is(verb, "lamps") && is(word, "characters")) {   // ... on characters, trees and fences too
        ok = flag(count, "off", "on", next.lamps_marked);
    } else if (n == 3 && is(verb, "ao") && is(word, "strength")) {   // contact shading: how dark
        ok = number(count, 0, 1, next.ao_strength);
    } else if (n == 3 && is(verb, "ao") && is(word, "radius")) {   // ... how far a blocker counts, in units
        ok = number(count, 0.25f, 4, next.ao_radius);
    } else if (n == 3 && is(verb, "ao") && is(word, "view")) {   // ... the shading alone (a check)
        ok = flag(count, "off", "on", next.ao_view);
        if (ok && next.ao_view) next.view = next.traced_view = 0;   // (one view at a time)
    } else if (n == 3 && is(verb, "traced") && is(word, "bounces")) {   // path tracing: bounces traced before the meters, 1 to 3
        float bounces = 0;
        ok = number(count, 1, 3, bounces);
        if (ok) next.traced_bounces = uint32_t(bounces + 0.5f);
    } else if (n == 3 && is(verb, "traced") && is(word, "characters")) {   // ... the dial on characters' light, 0.5 to 3
        ok = number(count, 0.5f, 3, next.traced_characters);
    } else if (n == 3 && is(verb, "lamps") && is(word, "spells")) {   // light from spells and abilities: its strength, 0 to 3
        ok = number(count, 0, 3, next.spell_light);
    } else if (n == 3 && is(verb, "lamps") && is(word, "spellreach")) {   // ... how far it carries, 3 to 15 units
        ok = number(count, 3, 15, next.spell_reach);
    } else if (n == 3 && is(verb, "traced") && is(word, "shine")) {   // ... surface shine on our scenery, 0 to 1
        ok = number(count, 0, 1, next.traced_shine);
    } else if (n == 3 && is(verb, "traced") && is(word, "rough")) {   // ... and its roughness, 0.05 to 1
        ok = number(count, 0.05f, 1, next.traced_rough);
    } else if (n == 3 && is(verb, "traced") && is(word, "maps")) {   // ... the material maps' tilt, 0 (none) to 3
        ok = number(count, 0, 3, next.material_maps);
    } else if (n == 3 && is(verb, "traced") && is(word, "mapscheck")) {   // ... and their check: which textures have them
        ok = flag(count, "off", "on", next.material_check);
    } else if (n == 3 && is(verb, "traced") && is(word, "sky")) {   // ... the sky by direction, 0 to 1
        ok = number(count, 0, 1, next.traced_sky);
    } else if (n == 3 && is(verb, "traced") && is(word, "lamps")) {   // ... lamps picked at random a pixel (0: every lamp)
        float lamps = 0;
        ok = number(count, 0, 2, lamps);
        if (ok) next.traced_lamps = uint32_t(lamps + 0.5f);
    } else if (n == 3 && is(verb, "traced") && is(word, "preset")) {   // ... Ray Reconstruction's model
        static const char *presets[] = {"default", "d", "e", "f"};
        for (uint32_t i = 0; i < sizeof presets / sizeof *presets; ++i)
            if (is(count, presets[i])) { next.traced_preset = i; ok = true; }
    } else if (n == 3 && is(verb, "traced") && is(word, "view")) {   // ... a check view of its light
        static const char *views[] = {"off", "direct", "bounced", "least", "meters", "albedo", "normal"};
        for (uint32_t i = 0; i < sizeof views / sizeof *views; ++i)   // (look_protocol.hpp's TracedView...)
            if (is(count, views[i])) { next.traced_view = i; ok = true; }
        if (ok && next.traced_view) next.view = next.ao_view = 0;   // (one view at a time)
    } else if (n == 3 && is(verb, "fps") && is(word, "background")) {   // behind other windows: off or 5 to 1000
        ok = look_parse_fps(count, 5, next.fps_background);
    } else if (n == 3 && is(verb, "dlss") && is(word, "effects")) {   // DLSS's effects mask
        ok = flag(count, "off", "on", next.dlss_effects);
    } else if (n == 3 && is(verb, "sun") && is(word, "pixel")) {   // characters' sun and moon per pixel
        ok = flag(count, "off", "on", next.bodies_pixel);
    } else if (n == 3 && is(verb, "ao") && is(word, "bodies")) {   // ... on characters too
        ok = flag(count, "off", "on", next.ao_bodies);
    } else if (n == 3 && is(verb, "glows") && is(word, "lamps")) {   // the game's glow cards at lamps: drawn, or not
        ok = flag(count, "off", "on", next.lamp_halos);
    } else if (n == 3 && is(verb, "glows") && is(word, "still")) {   // ... held still, or turning with the camera as the game draws them
        ok = flag(count, "off", "on", next.glows_still);
    } else if (n == 3 && is(verb, "shafts") && is(word, "strength")) {   // light shafts: how strong
        ok = number(count, 0, 2, next.shaft_strength);
    } else if (n == 3 && is(verb, "sun") && is(word, "horizon")) {   // with it: the light fades at the horizon (dawn and dusk)
        ok = flag(count, "off", "on", next.sun_horizon);
    } else if (n == 3 && is(verb, "sun") && is(word, "fadeheight")) {   // ... below this many degrees
        ok = number(count, 2, 30, next.sun_horizon_height);
    } else if (n == 3 && is(verb, "sun") && is(word, "path")) {   // the crawl's try-outs: the path squeezed toward overhead
        ok = number(count, 0.3f, 1, next.sun_path);
    } else if (n == 3 && is(verb, "sun") && is(word, "lowest")) {   // ... the light never lower than this
        ok = number(count, 0, 40, next.sun_lowest);
    } else if (n == 3 && is(verb, "sun") && is(word, "tilt")) {   // the path turned toward the south
        ok = number(count, -45, 45, next.sun_tilt);
    } else if (n == 3 && is(verb, "sun") && is(word, "hold")) {   // ... waiting while the camera is still
        ok = flag(count, "off", "on", next.sun_hold);
    } else if (n == 3 && is(verb, "sun") && is(word, "bounce")) {   // with it: bounce light from the light meters
        ok = flag(count, "off", "on", next.sun_bounce);
    } else if (n == 3 && is(verb, "bounce")) {   // its dials
        ok = is(word, "strength") ? number(count, 0, 3, next.bounce_strength) : is(word, "sky") ? number(count, 0, 3, next.bounce_sky) :
             is(word, "back") ? number(count, 0, 1, next.bounce_back) : is(word, "colour") ? number(count, 0, 1, next.bounce_colour) :
             is(word, "floor") ? number(count, 0, 1, next.bounce_floor) : is(word, "speed") ? number(count, 0.05f, 1, next.bounce_speed) :
             is(word, "lamps") ? flag(count, "off", "on", next.bounce_lamps) : is(word, "caves") ? flag(count, "off", "on", next.bounce_caves) : is(word, "ours") ? flag(count, "off", "on", next.bounce_ours) :
             is(word, "minimum") ? number(count, 0, 3, next.min_light) :
             is(word, "glowing") ? number(count, 0, 1, next.glow_light) :
             is(word, "lampstrength") && number(count, 0, 3, next.bounce_lamp_strength);
    } else if (n == 3 && is(verb, "sun") && is(word, "rocksoft")) {   // round rock's cut: 0 by the true face, to 1 by the smooth normal
        ok = number(count, 0, 1, next.rock_soft);
        if (ok && next.rock_soft < 0.005f) next.rock_soft = 0.f;   // a slider's 0 is 0
    } else if (n == 3 && is(verb, "sun") && is(word, "plantself")) {   // a plant's shadow on its own cards: 1 whole, to 0 none
        ok = number(count, 0, 1, next.plant_self);
    } else if (n == 3 && is(verb, "sun") && is(word, "darkness")) {   // the tuning tab: -1 lighter shade to 1 darker
        ok = number(count, -1, 1, next.sun_darkness);
        if (ok && next.sun_darkness > -0.005f && next.sun_darkness < 0.005f) next.sun_darkness = 0.f;   // a slider's 0 is 0
    } else if (n == 4 && is(verb, "sun") && is(word, "characters") && is(count, "shade")) {   // 0 to 1: characters darker in shade
        ok = number(value, 0, 1, next.sun_characters_shade);
        if (ok && next.sun_characters_shade < 0.005f) next.sun_characters_shade = 0.f;
    } else if (n == 3 && is(verb, "sun") && is(word, "tuning")) {   // off: the start, for comparing (the picks are kept)
        ok = flag(count, "off", "on", next.sun_tuning);
    } else if (n == 3 && is(verb, "sun") && is(word, "gamelight")) {   // checks: the game's own light on our scenery
        ok = flag(count, "off", "on", next.game_light);
    } else if (n == 3 && is(verb, "sun") && is(word, "paint")) {   // ... our scenery's painted vertex colours
        ok = flag(count, "off", "on", next.scenery_paint);
    } else if (n == 3 && is(verb, "sun") && is(word, "gearshine")) {   // reflective gear's shine as the PS2 drew it
        ok = flag(count, "off", "on", next.gear_shine);
    } else if (n == 3 && is(verb, "traced") && is(word, "water")) {   // still water's mirror, 0 to 1
        ok = number(count, 0, 1, next.traced_water);
    } else if (n == 3 && is(verb, "traced") && is(word, "screen")) {   // a mirror shows what is in the picture as the game drew it
        ok = flag(count, "off", "on", next.traced_screen);
    } else if (n == 3 && is(verb, "traced") && is(word, "surfaces")) {   // surface shine by the surface, or every surface alike
        ok = flag(count, "off", "on", next.traced_surfaces);
    } else if (n == 3 && is(verb, "traced") && is(word, "dome")) {   // path tracing's sky from the game's own sky dome
        ok = flag(count, "off", "on", next.traced_dome);
    } else if (n == 3 && is(verb, "traced") && is(word, "regen")) {   // with FSR: AMD's Ray Regeneration for its grain
        ok = flag(count, "off", "on", next.traced_regen);
    } else if (n == 3 && is(verb, "sun") && is(word, "paintshade")) {   // the painted colours' dial: 1 their shade kept, to 0 none
        ok = number(count, 0, 1, next.paint_shade);
    } else if (n == 3 && is(verb, "lamps") && is(word, "halos")) {   // halos round lamps and torches, 0 to 1
        ok = number(count, 0, 1, next.halos);
    } else if (n == 3 && is(verb, "shafts") && is(word, "streaks")) {   // screen streaks from the sun, 0 to 1
        ok = number(count, 0, 1, next.streaks);
    } else if (n == 3 && is(verb, "shafts") && is(word, "fog")) {   // the air's thickness by the game's fog range, 0 to 1
        ok = number(count, 0, 1, next.air_fog);
    } else if (n == 3 && is(verb, "sun") && is(word, "charambient")) {   // ... characters' ambient light
        ok = flag(count, "off", "on", next.characters_ambient);
    } else if (n == 3 && is(verb, "framegen") && is(word, "by")) {   // who makes frame generation's frames (a new try too)
        static const char *names[Upscalers] = {"auto", "dlss", "fsr"};
        for (uint32_t u = 0; u < Upscalers; ++u)
            if (is(count, names[u])) { next.framegen_by = u; ++next.helper_serial; ok = true; }
    } else if (n == 3 && is(verb, "dlss") && is(word, "traced")) {   // DLSS's mode while path tracing is on (same: as `dlss`)
        static const char *modes[DlssModes] = {"same", "dlaa", "quality", "balanced", "performance"};
        for (uint32_t m = 0; m < DlssModes; ++m)
            if (is(count, modes[m])) { next.traced_dlss = m; ok = true; }
    } else if (n == 3 && is(verb, "dlss") && is(word, "vr")) {   // VR: DLSS's mode in the headset's eyes (its own choice)
        static const char *modes[DlssModes] = {"off", "dlaa", "quality", "balanced", "performance"};
        for (uint32_t m = 0; m < DlssModes; ++m)
            if (is(count, modes[m])) { next.vr_dlss = m; ok = true; }
        // (No new try of the helper here: flat would take it too. A new mode in the headset makes its DLSS anew.)
    } else if (n == 3 && is(verb, "vr") && is(word, "edge")) {   // VR: lens-edge lighting from this angle (0: off)
        float v = 0;
        if (number(count, 0, 60, v)) { next.vr_edge = v; ok = true; }
    } else if (n == 3 && is(verb, "dlss") && is(word, "flip")) {   // a test aid: the shift's sign as DLSS gets it
        float v = 0;
        if (number(count, 0, 3, v) && v == float(int(v))) { next.dlss_flip = uint32_t(v); ok = true; }
    } else if (n == 3 && is(verb, "jitter") && is(word, "big")) {   // the test shift, for N frames
        char *end = nullptr;
        const long frames = std::strtol(count, &end, 10);
        if (*end == 0 && frames >= 1 && frames <= 600) { next.jitter = JitterBig; next.jitter_frames = uint32_t(frames); ok = true; }
    }
    if (ok) o = next;
    return ok;
}

std::string look_describe(const LookOptions &o) {
    std::string s = o.look ? "XIris look ON:" : "XIris look OFF (the game's picture). Ctrl+Alt+F1 shows:";
    s += o.world == 0 ? " world picture at the game's size" : o.world == 100 ? " world picture at the screen's size"
        : " world picture at " + std::to_string(o.world) + "% of the screen";
    s += o.resize ? ", our sharp copy" : ", the game's copy";
    s += o.names_after ? ", names after the copy" : ", names in the world picture";
    s += o.motion ? ", motion on" : ", motion off";
    s += o.jitter == JitterBig ? ", the big test shift" : o.jitter ? ", camera shift on" : ", camera shift off";
    s += o.mip_bias ? ", sharper textures" : ", textures as the game's";
    s += o.aniso ? ", 16x texture filtering" : ", the game's texture filtering";
    if (o.gear_shine) s += ", gear shine as on the PS2";
    if (o.mist > 0.f) {
        char mist[48];
        snprintf(mist, sizeof mist, ", ground mist %.0f %%", 100 * o.mist);
        s += mist;
    }
    if (o.sharpen > 0.f) {
        char sharp[48];
        snprintf(sharp, sizeof sharp, ", sharpened %.0f %%", 100 * o.sharpen);
        s += sharp;
    }
    if (o.cel && o.cel_shade > 0.f) {
        char line[64];
        snprintf(line, sizeof line, ", cel shading tones %.0f %% (%.0f)", 100 * o.cel_shade, o.cel_tones);
        s += line;
    }
    if (o.cel && o.cel_outline > 0.f) {
        char line[64];
        snprintf(line, sizeof line, ", cel shading outlines %.0f %% (width %.1f)", 100 * o.cel_outline, o.cel_width);
        s += line;
    }
    static const char *dlss[DlssModes] = {"off", "DLAA", "Quality", "Balanced", "Performance"};
    static const char *upscaler[Upscalers] = {"DLSS or FSR (automatic)", "DLSS", "FSR"};
    static const char *native[Upscalers] = {"DLAA or Native AA", "DLAA", "Native AA"};   // (mode 1 as each upscaler names it)
    const uint32_t up = o.upscaler < Upscalers ? o.upscaler : 0;
    auto mode = [&](uint32_t m) { return m == DlssDlaa ? native[up] : dlss[m < DlssModes ? m : 0]; };
    s += std::string(", upscaling ") + mode(o.dlss) + " (in the headset " + mode(o.vr_dlss) + ") by " + upscaler[up];
    if (o.vr_edge > 0) {
        char text[96];
        snprintf(text, sizeof text, ", in the headset a quarter of the light's rays beyond %.0f degrees from the lens centre", o.vr_edge);
        s += text;
    }
    s += o.vr_spacewarp ? ", spacewarp in the headset" : ", no spacewarp in the headset";
    if (o.dlss_flip) s += ", DLSS shift flipped (test " + std::to_string(o.dlss_flip) + ")";
    if (o.sun && o.sun_strength < 1.f) {
        char text[64];
        snprintf(text, sizeof text, ", sun shadows on (strength %.2f)", o.sun_strength);
        s += text;
    } else s += o.sun ? ", sun shadows on" : ", sun shadows off";
    if (o.sun && o.sun_maps) s += ", from shadow maps (not ray-traced)";
    if (o.sun) s += o.sun_cutouts ? ", trees and fences cast" : ", trees and fences do not cast";
    if (o.sun) s += o.sun_characters ? ", characters in the shadows" : ", characters not in the shadows";
    if (o.sun && o.sun_own) {
        s += o.sun_rock == RockFlat ? ", our own sun and moon light (each face by its own facing)"
                                    : ", our own sun and moon light (the game's rounded light, gone where a face turns from it)";
        if (!o.sun_layers) s += ", the game's painted daylight under roofs left as the game lit it";
        if (o.sun_layers_drawn) s += ", the game's daylight layers drawn";
        if (!o.sun_all) s += ", covered and indoor-lit places and the characters in them without our sun and moon";
        char text[200];
        if (o.sun_soft) {
            snprintf(text, sizeof text, ", soft shadow edges (the light %.2f degrees wide)", o.sun_size);
            s += text;
        }
        if (o.sun_horizon) {
            snprintf(text, sizeof text, ", the sun and moon fading at the horizon (below %.0f degrees)", o.sun_horizon_height);
            s += text;
        }
        if (o.lamps_own) {
            snprintf(text, sizeof text, ", lamps and torches as our own lights (%.2f, reach x%.2f%s)", o.lamp_strength, o.lamp_reach,
                     o.lamps_marked ? "" : ", not on characters, trees and fences");
            s += text;
            if (o.lamp_size > 0.f) {
                snprintf(text, sizeof text, ", their shadows soft (lamps %.2f units wide)", o.lamp_size);
                s += text;
            }
        }
        if (o.sun_path < 1.f || o.sun_lowest > 0.f || o.sun_hold) {
            snprintf(text, sizeof text, ", the shadow crawl's try-outs (path %.0f %%, never lower than %.0f degrees, %s)", 100 * o.sun_path,
                     o.sun_lowest, o.sun_hold ? "waiting while you stand still" : "not waiting");
            s += text;
        }
        if (o.bodies_pixel) s += ", characters lit per pixel";
        if (o.night > 0.f) {
            snprintf(text, sizeof text, ", darker nights outdoors (%.0f %%)", 100 * o.night);
            s += text;
        }
        if (o.sun_tilt != 0.f) {
            snprintf(text, sizeof text, ", the sun's path turned %.0f degrees toward the %s", fabsf(o.sun_tilt), o.sun_tilt > 0 ? "south" : "north");
            s += text;
        }
        if (o.sun_bounce) {
            snprintf(text, sizeof text, ", bounce light (strength %.2f, sky %.2f, further bounces %.2f, colour %.2f, least light %.2f of the "
                     "game's ambient, speed %.2f)", o.bounce_strength, o.bounce_sky, o.bounce_back, o.bounce_colour, o.bounce_floor, o.bounce_speed);
            s += text;
            if (o.bounce_lamps) {
                snprintf(text, sizeof text, ", lamps and torches bouncing (%.2f)", o.bounce_lamp_strength);
                s += text;
            }
            if (o.bounce_caves) s += ", bounce light in caves and indoor zones too (a try-out)";
            if (o.glow_light > 0) {
                snprintf(text, sizeof text, ", glowing bodies keep %.0f %% of their own light", 100 * o.glow_light);
                s += text;
            }
            if (o.bounce_ours) {
                snprintf(text, sizeof text, ", the game's own light made ours (caves and covered places %.0f %%)", 100 * o.cave_light);
                s += text;
                if (o.min_light > 0) {
                    snprintf(text, sizeof text, ", nowhere below %.0f %% of the zone's ambient", 100 * o.min_light);
                    s += text;
                }
            }
        }
        if (o.sun_darkness != 0.f) {
            snprintf(text, sizeof text, ", shade %.0f %% %s", 100 * std::fabs(o.sun_darkness), o.sun_darkness > 0 ? "darker" : "lighter");
            s += text;
        }
        if (o.sun_characters && o.sun_characters_shade != 0.f) {
            snprintf(text, sizeof text, ", characters in shade %.0f %% darker", 100 * o.sun_characters_shade);
            s += text;
        }
        if (!o.sun_tuning && (o.sun_darkness != 0.f || o.sun_characters_shade != 0.f)) s += " (the tuning off: the start shown)";
        if (!o.game_light) s += ", FFXI's own light off on our scenery";
        if (!o.scenery_paint) s += ", the scenery's painted colours off";
        else if (o.paint_shade < 1.f) {
            char paint[64];
            snprintf(paint, sizeof paint, ", the scenery's painted shade at %.0f %%", 100 * o.paint_shade);
            s += paint;
        }
        if (o.traced) s += o.traced_bounces > 1 ? ", path tracing (more bounces traced)" : ", path tracing";
        if (!o.characters_ambient) s += ", characters' ambient light off";
    }
    else if (o.sun && o.sun_turned) {
        char text[96];
        snprintf(text, sizeof text, ", faces turned from the sun take shadows (gate %.2f units)", o.sun_turned_gate);
        s += text;
    } else if (o.sun) s += ", faces turned from the sun as the game lit them";
    s += o.sun_smooth ? ", the sun and moon moving smoothly" : ", the sun and moon in the game's 2.4-second steps";
    if (o.sun_stage || o.sun_run) {
        char text[64];
        const int minute = int(o.sun_hour * 60 + 0.5f) % 1440;
        if (o.sun_run)
            snprintf(text, sizeof text, ", a whole day in %.2f minutes from %02d:%02d", o.sun_day_minutes, minute / 60, minute % 60);
        else snprintf(text, sizeof text, ", the sun and moon held at %02d:%02d", minute / 60, minute % 60);
        s += text;
    }
    if (o.ao) {
        char text[96];
        snprintf(text, sizeof text, ", contact shading (%.0f %%, within %.2f units%s)", 100 * o.ao_strength, o.ao_radius,
                 o.ao_bodies ? (o.ao_view ? ", characters too, shown alone" : ", characters too") : o.ao_view ? ", shown alone" : "");
        s += text;
    }
    if (o.shafts && o.sun) {
        char text[96];
        snprintf(text, sizeof text, ", light shafts (%.0f %%)", 100 * o.shaft_strength);
        s += text;
    }
    if (o.sun && o.sun_own && o.sun_rock == RockRound && o.rock_soft > 0) {
        char text[96];
        snprintf(text, sizeof text, ", rounded rock's cut softened (%.0f %%)", 100 * o.rock_soft);
        s += text;
    }
    if (o.sun && o.sun_own && o.sun_cutouts && o.plant_self < 1) {
        char text[96];
        if (o.plant_self > 0) snprintf(text, sizeof text, ", plants shading their own twigs by %.0f %%", 100 * o.plant_self);
        else snprintf(text, sizeof text, ", plants not shading their own twigs");
        s += text;
    }
    if (o.sun && o.sun_own && o.lamps_own) {
        if (o.lamps_place) s += ", each lamp's light at the lamp you see";
        if (o.lamps_add) s += o.lamps_single ? ", lamps without a light given one (one light a lamp)" : ", lamps without a light given one";
        if (o.lamps_models) s += ", lanterns the game leaves dark lit as their lit copies";
        if (o.lamps_flames) s += ", every flame and lamp lit from its own picture (a trial)";
        if (o.lamps_balls) s += ", lamp lights shown as balls (a check)";
        if (o.lamps_body) s += ", lamps lighting their own lantern";
        if (o.personal) {   // (A's fork)
            char text[160];
            static const char *const when[] = {"always", "at night and in dark zones", "at night"};
            snprintf(text, sizeof text, ", a light of your own (%.2f, reach %.1f, %.1f units up, colour %u, %s)", double(o.personal_strength),
                     double(o.personal_reach), double(o.personal_height), o.personal_colour, when[o.personal_when < 3 ? o.personal_when : 0]);
            s += text;
        }
        if (o.target) {   // (A's fork)
            char text[160];
            snprintf(text, sizeof text, ", a light at your target (%.2f, reach %.1f, %.1f units up, colour %u, %s)", double(o.target_strength),
                     double(o.target_reach), double(o.target_height), o.target_colour, o.target_glide ? "gliding" : "fading");
            s += text;
        }
        if (o.spell_fade > 0) {   // (A's fork)
            char text[64];
            snprintf(text, sizeof text, ", spells' light fading over %.2f s", double(o.spell_fade));
            s += text;
        }
        if (o.small_soft > 0) {   // (A's fork)
            char text[64];
            snprintf(text, sizeof text, ", small shadows softened (%.2f units)", double(o.small_soft));
            s += text;
        }
        if (o.lamps_place || o.lamps_add) {   // which glowing things count as lamps
            if (o.lamps_plants) s += ", glowing plants and mushrooms as lamps";
            if (!o.lamps_crystals) s += ", crystals not as lamps";
            if (!o.lamps_windows) s += ", windows not as lamps";
        }
    }
    if (o.lamps_all && ((o.sun && o.sun_own && o.lamps_own) || (o.sun_bounce && o.bounce_lamps))) s += ", every lamp in view lit";
    if (const LookOptions e = look_effective(o); e.sun && e.sun_own && !e.bounce_ours) {   // (without GI)
        s += ", in caves the game's own light (our lamps)";
        if (o.cave_light != 1.f) {
            char text[32];
            snprintf(text, sizeof text, " at %.0f %%", 100 * o.cave_light);
            s += text;
        }
    }
    if (o.lamps_enclosed && o.sun && o.sun_own && o.sun_bounce) s += ", where no sky is seen the game's own light (our lamps)";
    if (!o.lamp_halos) s += ", the game's glow cards at lamps not drawn";
    if (!o.glows) s += ", the game's big far glows not drawn";
    else if (!o.glows_still) s += ", the game's big far glows turning with the camera as the game draws them";
    if (o.eyes) {
        char text[96];
        snprintf(text, sizeof text, ", eyes that adapt to brightness (strength %.2f, %.1f seconds)", o.eyes_strength, o.eyes_speed);
        s += text;
    }
    if (!o.dlss && !o.sun && !o.eyes)   // DLSS, the sun and the eyes run in the helper, whatever its own switch says
        s += o.helper == HelperMark ? ", the helper's round trip with its marked corner" : o.helper ? ", the helper's round trip" : ", no helper";
    // (Each view holds what it needs: look_hold_for_check.)
    const char *views[ViewCount] = {"", ", showing the motion view", ", showing the motion error view",
                                    ", showing the depth view", ", showing the motion kind view", ", showing the sun check view",
                                    ", showing our sun or moon light alone", ", showing everything but the sun or moon",
                                    ", showing the light meters' light alone on our scenery", ", showing the light meters as dots",
                                    ", showing the world as a meter's ray sees it", ", showing in violet where no sky is seen",
                                    ", showing the true picture", ", showing frame generation's made frames only"};
    if (o.view < ViewCount) s += views[o.view];
    std::string held_on, held_off;
    look_check_holds(o, held_on, held_off);
    if (!held_on.empty()) s += " (held on for it: " + held_on + ")";
    if (!held_off.empty()) s += " (held off for it: " + held_off + ")";
    s += o.vsync ? ". Vsync on" : ". Vsync off";
    char fps[96];
    if (o.fps_limit >= 20) std::snprintf(fps, sizeof fps, ", the frame rate held at %u", unsigned(o.fps_limit));
    else std::snprintf(fps, sizeof fps, "%s", o.fps_limit ? ", the frame rate held to the screen" : ", no frame limit");
    s += fps;
    if (o.fps_background) { std::snprintf(fps, sizeof fps, " (%u behind other windows)", unsigned(o.fps_background)); s += fps; }
    if (o.cutscene_speed > 1) { std::snprintf(fps, sizeof fps, ", cutscenes %u times as fast", unsigned(o.cutscene_speed)); s += fps; }
    if (o.framegen) {
        static const char *by[Upscalers] = {"", " by DLSS", " by FSR"};
        std::snprintf(fps, sizeof fps, ", frame generation %ux%s", unsigned(o.framegen) + 1, by[o.framegen_by < Upscalers ? o.framegen_by : 0]);
        s += fps;
    }
    s += o.game_shadows ? ", the game's character shadows on" : ", the game's character shadows off";
    s += o.detail ? ", full detail at every distance" : ", the game's detail levels";
    return s;
}

void look_dlss_render_size(uint32_t mode, uint32_t window_w, uint32_t window_h, uint32_t &w, uint32_t &h) {
    const double scale = mode == DlssQuality ? 2.0 / 3.0 : mode == DlssBalanced ? 0.58 : mode == DlssPerformance ? 0.5 : 1.0;
    w = (std::max)(64u, uint32_t(window_w * scale + 0.5));
    h = (std::max)(64u, uint32_t(window_h * scale + 0.5));
}

float look_halton(uint32_t index, uint32_t base) {
    float f = 1, r = 0;
    for (; index; index /= base) { f /= float(base); r += f * float(index % base); }
    return r;
}

uint32_t look_jitter_phases(uint64_t window_pixels, uint64_t world_pixels, uint32_t least) {
    if (!world_pixels) return least;
    const uint64_t phases = (8 * window_pixels + world_pixels - 1) / world_pixels;
    return uint32_t((std::max)(uint64_t(least), (std::min)(phases, uint64_t(1024))));
}

void look_jitter_offset(uint32_t mode, uint64_t counter, uint32_t phases, float &x, float &y) {
    x = y = 0;
    if (mode == JitterBig) { const float s = counter & 1 ? -1.f : 1.f; x = 8 * s; y = 4 * s; }
    else if (mode == JitterOn) {
        const uint32_t i = uint32_t(counter % (phases ? phases : 32)) + 1;
        x = look_halton(i, 2) - 0.5f;
        y = look_halton(i, 3) - 0.5f;
    }
}

float look_mip_bias(uint64_t world_pixels, uint64_t window_pixels) {
    return world_pixels && window_pixels ? float(0.5 * std::log2(double(world_pixels) / double(window_pixels)) - 1.0) : -1.f;
}

// Each game also serves a file of its own beside the shared one, <name>-<process id>.txt, so several games started from one
// folder (multiboxing) never take each other's commands. The Windower panel learns the id from XIRIS_GAME (host.cpp). The
// files of games no longer running are removed when one is opened.
CommandFile game_commands;
std::wstring own_file(const std::wstring &shared) {
    return shared.substr(0, shared.size() - 4) + L"-" + std::to_wstring(GetCurrentProcessId()) + L".txt";   // (shared ends in .txt)
}
bool game_running(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return GetLastError() != ERROR_INVALID_PARAMETER;   // (no such process; refused: one running elevated)
    DWORD code = 0;
    const bool running = GetExitCodeProcess(process, &code) && code == STILL_ACTIVE;
    CloseHandle(process);
    return running;
}
void open_own(CommandFile &channel, const std::wstring &shared) {
    const std::wstring stem = shared.substr(0, shared.size() - 4) + L"-", folder = shared.substr(0, shared.find_last_of(L"\\/") + 1);
    WIN32_FIND_DATAW found;
    HANDLE find = FindFirstFileW((stem + L"*").c_str(), &found);
    if (find != INVALID_HANDLE_VALUE) {
        const size_t skip = stem.size() - folder.size();   // (the found name holds no folder)
        do {
            const DWORD pid = wcstoul(found.cFileName + skip, nullptr, 10);
            if (pid && pid != GetCurrentProcessId() && !game_running(pid)) DeleteFileW((folder + found.cFileName).c_str());
        } while (FindNextFileW(find, &found));
        FindClose(find);
    }
    channel.open(own_file(shared));
}

void look_settings_init(const LookOptions &defaults, const std::wstring &command_path) {
    std::lock_guard<std::mutex> lock(mutex);
    current = start = base = defaults;
    current.revision = revision.fetch_add(1, std::memory_order_release) + 1;
    if (commands.open(command_path)) log("native: look: a command left in look-command.txt from before this start was set aside");
    open_own(game_commands, command_path);
    ready = true;
}

// The Windower panel finds the command file beside d3d8.dll by XIRIS_DIR (host.cpp); panels from 1.0.7 and before look only
// in Windower's own folder. Where Windower runs in this game (its Hook.dll beside Windower.exe), the command file is served
// there too. Looked for every 2 s until Windower is found or known not to be there.
// shortcut: misses where another Hook.dll comes first or Windower.exe is renamed (KraturLabs/XIris#22); delete once
// panels from 1.0.7 and before are gone.
CommandFile windower_commands, windower_game_commands;
ULONGLONG windower_next_look = 0;
bool windower_looked = false;
ULONGLONG windower_first_look = 0;
void find_windower() {
    if (windower_looked || GetTickCount64() < windower_next_look) return;
    windower_next_look = GetTickCount64() + 2000;
    if (!windower_first_look) windower_first_look = GetTickCount64();
    if (GetTickCount64() - windower_first_look > 120000) { windower_looked = true; return; }   // (Windower hooks in at the start)
    // (by the module list: Windower's hook is in it, but GetModuleHandle("Hook.dll") does not find it)
    HMODULE mods[512], hook = nullptr;
    DWORD bytes = 0;
    if (K32EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &bytes))
        for (DWORD i = 0; i < bytes / sizeof(HMODULE) && i < 512 && !hook; ++i) {
            wchar_t name[64];
            if (K32GetModuleBaseNameW(GetCurrentProcess(), mods[i], name, 64) && _wcsicmp(name, L"Hook.dll") == 0) hook = mods[i];
        }
    if (!hook) return;
    windower_looked = true;
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(hook, path, MAX_PATH);
    std::wstring dir(path, n && n < MAX_PATH ? n : 0);
    const auto slash = dir.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    dir.resize(slash);
    if (GetFileAttributesW((dir + L"\\Windower.exe").c_str()) == INVALID_FILE_ATTRIBUTES) return;
    const std::wstring file = dir + L"\\look-command.txt";
    if (_wcsicmp(file.c_str(), commands.file.c_str()) == 0) return;   // (XIris sits in Windower's folder already)
    windower_commands.open(file);
    open_own(windower_game_commands, file);
    log("native: look: Windower runs in this game: its panel's command files are served in Windower's folder too");
}

bool look_settings_poll(LookOptions &cached) {
    find_windower();
    for (CommandFile *channel : {&commands, &game_commands, &windower_commands, &windower_game_commands}) {
        if (char line[256]; channel->claim(line)) {
            // "values" only asks for them (the Windower panel, which cannot call xi12_look_values).
            const bool ok = !std::strcmp(line, "values") || (line[0] && xi12_look_command(line) != 0);
            std::string values;
            { std::lock_guard<std::mutex> lock(mutex); values = values_text(); }
            channel->answer(ok, values.c_str());
        }
    }
    if (cached.revision == revision.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(mutex);
    cached = current;
    return true;
}

void look_settings_report(const std::string &what) {
    std::lock_guard<std::mutex> lock(mutex);
    report = what;
}

void look_settings_state(const std::string &values) {
    std::lock_guard<std::mutex> lock(mutex);
    state = values;
}

std::string look_values(const LookOptions &o) {
    char s[4096];
    snprintf(s, sizeof s,
             "look=%u\nworld=%u\nresize=%u\nnames=%u\ndlss=%u\nsun=%u\nsun_strength=%.3f\nsun_cutouts=%u\nsun_characters=%u\nsun_smooth=%u\n"
             "sun_turned=%u\nsun_turned_gate=%.3f\nsun_own=%u\nsun_rock=%u\nsun_layers=%u\nsun_all=%u\nsun_soft=%u\nsun_size=%.3f\nsun_bounce=%u\nbounce_strength=%.3f\n"
             "bounce_sky=%.3f\nbounce_back=%.3f\nbounce_colour=%.3f\nbounce_floor=%.3f\nbounce_speed=%.3f\neyes=%u\neyes_strength=%.3f\neyes_speed=%.3f\nsun_darkness=%.3f\nsun_characters_shade=%.3f\n"
             "sun_tuning=%u\nview=%u\ngame_light=%u\nscenery_paint=%u\ncharacters_ambient=%u\nvsync=%u\ngameshadows=%u\n"
             "detail=%u\naniso=%u\nsharpen=%.3f\n"
             "sun_horizon=%u\nsun_horizon_height=%.3f\nsun_path=%.3f\nsun_lowest=%.3f\nsun_hold=%u\nsun_tilt=%.3f\nnight=%.3f\nmist=%.3f\nbounce_lamps=%u\nbounce_lamp_strength=%.3f\nlamps_own=%u\nlamp_strength=%.3f\nlamp_reach=%.3f\nbounce_caves=%u\nlamps_marked=%u\nlamp_size=%.3f\nao=%u\nao_strength=%.3f\nao_radius=%.3f\nao_view=%u\nao_bodies=%u\nbodies_pixel=%u\ndlss_effects=%u\nshafts=%u\nshaft_strength=%.3f\nglows=%u\nglows_still=%u\nlamp_halos=%u\nrock_soft=%.3f\nplant_self=%.3f\nlamps_place=%u\nlamps_add=%u\nlamps_balls=%u\nlamps_all=%u\nlamps_single=%u\nlamps_plants=%u\nlamps_crystals=%u\nlamps_windows=%u\nlamps_body=%u\nlamps_enclosed=%u\nbounce_ours=%u\ncave_light=%.3f\nvr_dlss=%u\nvr_edge=%.3f\nmin_light=%.3f\nglow_light=%.3f\nsun_layers_drawn=%u\nlamps_models=%u\n",
             o.look, o.world, o.resize, o.names_after, o.dlss, o.sun, o.sun_strength, o.sun_cutouts, o.sun_characters, o.sun_smooth,
             o.sun_turned, o.sun_turned_gate, o.sun_own, o.sun_rock, o.sun_layers, o.sun_all, o.sun_soft, o.sun_size, o.sun_bounce, o.bounce_strength, o.bounce_sky,
             o.bounce_back, o.bounce_colour, o.bounce_floor, o.bounce_speed, o.eyes, o.eyes_strength, o.eyes_speed, o.sun_darkness,
             o.sun_characters_shade, o.sun_tuning, o.view,
             o.game_light, o.scenery_paint, o.characters_ambient,
             o.vsync, o.game_shadows, o.detail, o.aniso, o.sharpen,
             o.sun_horizon, o.sun_horizon_height, o.sun_path, o.sun_lowest, o.sun_hold, o.sun_tilt, o.night, o.mist, o.bounce_lamps, o.bounce_lamp_strength, o.lamps_own, o.lamp_strength, o.lamp_reach, o.bounce_caves, o.lamps_marked, o.lamp_size, o.ao, o.ao_strength, o.ao_radius, o.ao_view, o.ao_bodies, o.bodies_pixel, o.dlss_effects, o.shafts, o.shaft_strength, o.glows, o.glows_still, o.lamp_halos, o.rock_soft, o.plant_self, o.lamps_place, o.lamps_add, o.lamps_balls, o.lamps_all, o.lamps_single, o.lamps_plants, o.lamps_crystals, o.lamps_windows, o.lamps_body, o.lamps_enclosed, o.bounce_ours, o.cave_light, o.vr_dlss, o.vr_edge, o.min_light, o.glow_light, o.sun_layers_drawn, o.lamps_models);
    char more[768];
    snprintf(more, sizeof more, "traced=%u\ntraced_bounces=%u\ntraced_bodies=%.3f\ntraced_view=%u\ntraced_lamps=%u\ntraced_preset=%u\n"
             "spell_light=%.3f\nspell_reach=%.3f\ntraced_shine=%.3f\ntraced_rough=%.3f\ntraced_dlss=%u\ntraced_sky=%.3f\n"
             "paint_shade=%.3f\nair_fog=%.3f\ngear_shine=%u\ntraced_dome=%u\ntraced_surfaces=%u\nstreaks=%.3f\ntraced_screen=%u\nhalos=%.3f\ntraced_water=%.3f\nlamps_far=%.3f\ncel=%u\ncel_outline=%.3f\ncel_width=%.3f\ncel_detail=%.3f\ncel_fade=%.3f\ncel_shade=%.3f\ncel_tones=%.3f\n",
             o.traced, o.traced_bounces, o.traced_characters, o.traced_view, o.traced_lamps, o.traced_preset, o.spell_light, o.spell_reach,
             o.traced_shine, o.traced_rough, o.traced_dlss, o.traced_sky, o.paint_shade, o.air_fog, o.gear_shine, o.traced_dome,
             o.traced_surfaces, o.streaks, o.traced_screen, o.halos, o.traced_water, o.lamps_far, o.cel, o.cel_outline, o.cel_width, o.cel_detail, o.cel_fade, o.cel_shade, o.cel_tones);
    char maps[640];   // (the held time of day added: room to spare)
    snprintf(maps, sizeof maps, "material_maps=%.3f\nmaterial_check=%u\nfps_limit=%u\nfps_background=%u\ncutscene_speed=%u\nframegen=%u\nvr_spacewarp=%u\n"
             "preset=%u\npreset_keys=%s\nupscaler=%u\nframegen_by=%u\ntraced_regen=%u\nsun_stage=%u\nsun_hour=%.3f\nsun_run=%u\nsun_day_minutes=%.3f\nsun_maps=%u\nlamps_flames=%u\n",
             o.material_maps, o.material_check, o.fps_limit, o.fps_background, o.cutscene_speed, o.framegen, o.vr_spacewarp,
             look_preset_of(o), look_preset_keys(), o.upscaler, o.framegen_by, o.traced_regen, o.sun_stage, o.sun_hour, o.sun_run, o.sun_day_minutes,
             o.sun_maps, o.lamps_flames);
    char mine[1280];   // A's fork: a light of your own, a light at your target, spells' light fading
    snprintf(mine, sizeof mine, "personal=%u\npersonal_strength=%.3f\npersonal_reach=%.3f\npersonal_height=%.3f\npersonal_colour=%u\npersonal_when=%u\n"
             "target=%u\ntarget_strength=%.3f\ntarget_reach=%.3f\ntarget_height=%.3f\ntarget_colour=%u\ntarget_glide=%u\nspell_fade=%.3f\npersonal_flicker=%.3f\nnamed=%u\n"
             "target_glide_speed=%.3f\nseasons=%u\nseason_tilt=%.3f\nmoon_phase=%.3f\ncast_light=%.3f\ncast_reach=%.3f\ncast_self=%u\ncast_party=%u\ncast_others=%u\ncast_mobs_ours=%u\ncast_mobs_others=%u\nsmall_soft=%.3f\npersonal_toward=%.3f\ntarget_toward=%.3f\ncast_toward=%.3f\n",
             o.personal, o.personal_strength, o.personal_reach, o.personal_height, o.personal_colour, o.personal_when,
             o.target, o.target_strength, o.target_reach, o.target_height, o.target_colour, o.target_glide, o.spell_fade,
             o.personal_flicker, o.named, o.target_glide_speed, o.seasons, o.season_tilt, o.moon_phase, o.cast_light, o.cast_reach,
             o.cast_self, o.cast_party, o.cast_others, o.cast_mobs_ours, o.cast_mobs_others, o.small_soft,
             o.personal_toward, o.target_toward, o.cast_toward);
    std::string on, off;   // what the chosen diagnostics check holds (the panel's Diagnostics tab says so)
    look_check_holds(o, on, off);
    return std::string(s) + more + maps + mine + "check_on=" + on + "\ncheck_off=" + off + "\n";
}
}

namespace xi12::native { namespace { int (*panel_handler)(const char *) = nullptr; } }
// A's fork: who you are and what you target, as the Windower add-on says ("who <your id> <your index> <target id> <target
// index>", 0 for none), for the personal and target lights (effect_lights.inl). Unknown until a first "who" arrives.
namespace xi12::native { namespace { std::atomic<uint32_t> who_self{0}, who_self_index{0}, who_target{0}, who_target_index{0};
    std::atomic<bool> who_known{false}; } }
namespace xi12::native { namespace { std::atomic<uint32_t> sky_moon{0}, sky_day{0}; std::atomic<bool> sky_known{false};
    std::mutex cast_mutex; std::vector<LookCast> casts; std::vector<std::pair<uint32_t, unsigned long long>> gone; } }
bool xi12::native::look_sky(float &moon_percent, uint32_t &weekday) {
    if (!sky_known.load(std::memory_order_acquire)) return false;
    moon_percent = float(sky_moon.load()), weekday = sky_day.load();
    return true;
}
bool xi12::native::look_gone(uint32_t id) {
    std::lock_guard<std::mutex> hold(cast_mutex);
    const unsigned long long now = GetTickCount64();
    gone.erase(std::remove_if(gone.begin(), gone.end(), [&](const auto &g) { return g.second < now; }), gone.end());
    for (const auto &g : gone) if (g.first == id) return true;
    return false;
}
std::vector<xi12::native::LookCast> xi12::native::look_casts() {
    std::lock_guard<std::mutex> hold(cast_mutex);
    const unsigned long long now = GetTickCount64();
    casts.erase(std::remove_if(casts.begin(), casts.end(), [&](const LookCast &c) { return c.until < now; }), casts.end());
    return casts;
}
bool xi12::native::look_who(uint32_t &self, uint32_t &self_index, uint32_t &target, uint32_t &target_index) {
    if (!who_known.load(std::memory_order_acquire)) return false;
    self = who_self.load(), self_index = who_self_index.load(), target = who_target.load(), target_index = who_target_index.load();
    return true;
}
void xi12::native::look_settings_panel(int (*handler)(const char *)) { panel_handler = handler; }

// A's fork: its own lines from the Windower add-on (sky, cast, castend, who): 1 taken, 0 refused, -1 none of these.
namespace xi12::native { namespace {
int fork_line(const char *line) {
    if (!line) return -1;
    if (!std::strncmp(line, "sky ", 4)) {   // (A's fork: look_sky above)
        unsigned moon = 0, day = 0;
        if (std::sscanf(line + 4, "%u %u", &moon, &day) != 2) return 0;
        sky_moon = (std::min)(moon, 100u), sky_day = day & 7;
        sky_known.store(true, std::memory_order_release);
        return 1;
    }
    if (!std::strncmp(line, "cast ", 5)) {   // (A's fork: look_casts above)
        unsigned id = 0, index = 0, type = 0, whose = 0; float seconds = 0;
        if (std::sscanf(line + 5, "%u %u %u %u %f", &id, &index, &type, &whose, &seconds) != 5) return 0;
        std::lock_guard<std::mutex> hold(cast_mutex);
        casts.erase(std::remove_if(casts.begin(), casts.end(), [&](const LookCast &c) { return c.id == id; }), casts.end());
        if (casts.size() < 64) casts.push_back({ id, index, type & 7, (std::min)(whose, 4u),
                                                 GetTickCount64() + (unsigned long long)((std::min)(30.f, (std::max)(0.5f, seconds)) * 1000) });
        return 1;
    }
    if (!std::strncmp(line, "gone ", 5)) {   // (A's fork: your pet released or gone: look_gone above, for 10 seconds)
        unsigned id = 0;
        if (std::sscanf(line + 5, "%u", &id) != 1) return 0;
        std::lock_guard<std::mutex> hold(cast_mutex);
        if (gone.size() < 32) gone.push_back({ id, GetTickCount64() + 10000 });
        return 1;
    }
    if (!std::strncmp(line, "castend ", 8)) {
        unsigned id = 0;
        if (std::sscanf(line + 8, "%u", &id) != 1) return 0;
        std::lock_guard<std::mutex> hold(cast_mutex);
        casts.erase(std::remove_if(casts.begin(), casts.end(), [&](const LookCast &c) { return c.id == id; }), casts.end());
        return 1;
    }
    if (!std::strncmp(line, "who ", 4)) {   // (A's fork: look_who above)
        unsigned a = 0, b = 0, c = 0, d = 0;
        if (std::sscanf(line + 4, "%u %u %u %u", &a, &b, &c, &d) != 4) return 0;
        who_self = a, who_self_index = b, who_target = c, who_target_index = d;
        who_known.store(true, std::memory_order_release);
        return 1;
    }
    return -1;
}
} }

extern "C" int __cdecl xi12_look_command(const char *line) {
    using namespace xi12::native;
    // "headset <setting> <number>", "headset save", ...: the headset's own settings (xi12_vr_command), for the Windower
    // add-on, which reaches the renderer only through the command file.
    if (line && !std::strncmp(line, "headset ", 8)) return xi12_vr_command(line + 8);
    if (line && !std::strncmp(line, "fork ", 5)) {   // (A's fork: several of its lines at once, split by '|')
        std::string all(line + 5);
        int ok = 1;
        for (size_t at = 0; at <= all.size();) {
            const size_t bar = (std::min)(all.find('|', at), all.size());
            const std::string one = all.substr(at, bar - at);
            if (!one.empty() && xi12::native::fork_line(one.c_str()) == 0) ok = 0;
            at = bar + 1;
        }
        return ok;
    }
    if (const int mine = xi12::native::fork_line(line); mine >= 0) return mine;
    // "panel", "panel <tab>", "panel character <name>"...: the settings panel's own (panel.cpp)
    if (line && !std::strncmp(line, "panel", 5) && (!line[5] || line[5] == ' '))
        return panel_handler ? panel_handler(line[5] ? line + 6 : "") : 0;
    std::lock_guard<std::mutex> lock(mutex);
    if (!ready) return 0;
    LookOptions next = current;
    if (line && !std::strcmp(line, "defaults")) {   // every setting back to its start value (the panels' Reset to Defaults)
        next = base = start;
        next.stats_serial = current.stats_serial, next.helper_serial = current.helper_serial;
    } else if (!look_apply_command(next, line)) return 0;
    else if (const unsigned p = !std::strncmp(line, "preset ", 7) ? look_preset_of(next) : 0; p >= 1 && p <= LookPresets) {
        const uint32_t sun = base.sun;   // (a preset's values, not the lighting's switch)
        look_preset(base, p);
        base.sun = sun;
    }
    if (!(next == current) || next.stats_serial != current.stats_serial || next.helper_serial != current.helper_serial) {
        current = next;
        current.revision = revision.fetch_add(1, std::memory_order_release) + 1;
    }
    return 1;
}

extern "C" unsigned __cdecl xi12_look_values(char *out, unsigned size) {
    using namespace xi12::native;
    std::lock_guard<std::mutex> lock(mutex);
    const std::string s = values_text();
    if (out && size) {
        const size_t n = (std::min)(s.size(), size_t(size) - 1);
        std::memcpy(out, s.data(), n);
        out[n] = 0;
    }
    return unsigned(s.size());
}

extern "C" unsigned __cdecl xi12_look_status(char *out, unsigned size) {
    using namespace xi12::native;
    std::lock_guard<std::mutex> lock(mutex);
    std::string s = !ready ? std::string("XIris look unavailable: the renderer has no device yet")
        : report.empty() ? look_describe(current) : report + "\nChosen: " + look_describe(current);
    if (out && size) {
        const size_t n = (std::min)(s.size(), size_t(size) - 1);
        std::memcpy(out, s.data(), n);
        out[n] = 0;
    }
    return unsigned(s.size());
}
