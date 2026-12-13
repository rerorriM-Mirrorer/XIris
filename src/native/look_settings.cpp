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
std::string state;
CommandFile commands;

// The headset's own settings (vr_settings.cpp), where XIris VR is configured, under the panels' keys (headset_...): the
// Windower panel reads them here, as it cannot call xi12_vr_settings.
std::string headset_values() {
    VrOptions o;
    if (!xi12_vr_settings(&o, sizeof o)) return {};
    char s[512];
    snprintf(s, sizeof s, "headset_ready=1\nheadset_ui_dist=%g\nheadset_ui_size=%g\nheadset_ui_down=%g\nheadset_labelscale=%g\n"
             "headset_cursorscale=%g\nheadset_level=%g\nheadset_follow=%g\nheadset_zoom=%g\nheadset_scale=%g\nheadset_menu_width=%g\n"
             "headset_menu_height=%g\n",
             o.ui_dist, o.ui_size, o.ui_down, o.labelscale, o.cursorscale, o.level, o.follow, o.zoom, o.scale, o.menu_width, o.menu_height);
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
// Settings gone (the lighting always has them: look_always_on) whose typed commands the add-ons of releases 1.0.0 to
// 1.0.8 still send at start, with a switch's word or a number: taken, changing nothing.
bool gone_setting(const char *verb, const char *word, const char *value) {
    char *end = nullptr;
    std::strtof(value, &end);
    if (!is(value, "on") && !is(value, "off") && !is(value, "toggle") && (end == value || *end)) return false;
    static const char *gone[][2] = {{"sun", "cutouts"}, {"sun", "characters"}, {"sun", "layers"}, {"sun", "gamelayers"},
        {"sun", "everything"}, {"sun", "pixel"}, {"sun", "plantself"}, {"lamps", "place"}, {"lamps", "add"}, {"lamps", "single"},
        {"lamps", "models"}, {"lamps", "characters"}, {"traced", "sky"}, {"traced", "dome"}, {"ao", "bodies"},
        {"bounce", "speed"}, {"bounce", "lamps"}};
    for (const auto &g : gone)
        if (is(verb, g[0]) && is(word, g[1])) return true;
    return false;
}
bool number(const char *text, float lo, float hi, float &out) {
    char *end = nullptr;
    const float v = std::strtof(text, &end);
    if (!*text || *end || !(v >= lo && v <= hi)) return false;
    out = v;
    return true;
}
// A setting's number (kLookSettings), in its range; one marked `capped` takes a value above its top as the top.
bool setting_number(const char *text, const LookSetting &k, float &out) {
    if (!number(text, k.lo, k.cap_above ? INFINITY : k.hi, out)) return false;
    out = (std::min)(out, k.hi);
    return true;
}
// DLSS 5's own four dials, from 0: above its top a value is taken as the top, never refused, so a look saved while they
// reached 8 comes in whole (look_settings.hpp).
const struct Dlss5Dial { const char *word; float LookOptions::*field; float top; } kDlss5Dials[] = {
    {"amount", &LookOptions::dlss5_amount, look_dlss5_top}, {"tone", &LookOptions::dlss5_tone, look_dlss5_tone_top},
    {"detail", &LookOptions::dlss5_detail, look_dlss5_detail_top}, {"skin", &LookOptions::dlss5_skin, look_dlss5_skin_top}};
bool dlss5_dial(const char *text, const Dlss5Dial &dial, LookOptions &o) {
    float v = 0;
    if (!number(text, 0, INFINITY, v)) return false;
    o.*dial.field = (std::min)(v, dial.top);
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
    uint32_t detail, sun_soft, sun_bounce, lamps_own, lamps_all, ao, shafts, traced_bounces, traced_lamps;
    float lamp_size, lamps_far, vr_edge;
};
constexpr LookPreset kPresets[LookPresets] = {
    {"low", 0, 0, 0, 0, 0, 0, 0, 1, 1, 0.f, 1.f, 25.f},
    {"medium", 1, 1, 1, 1, 0, 1, 0, 1, 1, 0.f, 2.f, 35.f},
    {"high", 1, 1, 1, 1, 1, 1, 1, 2, 1, 0.21f, 3.f, 45.f},
    {"ultra", 1, 1, 1, 1, 1, 1, 1, 3, 2, 0.21f, 5.f, 0.f},
};
}
const char *look_preset_keys() {
    return "sun,detail,sun_soft,sun_bounce,lamps_own,lamps_all,ao,shafts,traced_bounces,traced_lamps,lamp_size,lamps_far,vr_edge";
}
// Off (LookPresetOff): none of XIris's added light, the game's own lighting (the sun's switch off, which takes everything
// built on it along); the other presets' values stay for the next one. Low to Ultra switch the sun on again.
bool look_preset(LookOptions &o, unsigned preset) {
    if (preset == LookPresetOff) { o.sun = 0; return true; }
    if (preset < 1 || preset > LookPresets) return false;
    o.sun = 1;
    const LookPreset &p = kPresets[preset - 1];
    o.detail = p.detail, o.sun_soft = p.sun_soft, o.sun_bounce = p.sun_bounce;
    o.lamps_own = p.lamps_own, o.lamps_all = p.lamps_all, o.ao = p.ao, o.shafts = p.shafts;
    o.traced_bounces = p.traced_bounces, o.traced_lamps = p.traced_lamps, o.lamp_size = p.lamp_size, o.lamps_far = p.lamps_far;
    o.vr_edge = p.vr_edge;
    return true;
}
// DLSS 5's presets: tone, detail, and our broad light kept, with our own mixing on (the first LookDlss5PresetsMixed);
// the two after them are our mixing off, where what our mixing would keep does not matter.
static const float kDlss5Presets[LookDlss5Presets][3] = {{0.f, 0.7f, 1.f}, {0.3f, 0.7f, 0.5f}, {0.7f, 0.7f, 0.f}, {0.3f, 0.7f, 0.f}, {1.f, 1.f, 0.f}};
bool look_dlss5_preset(LookOptions &o, unsigned preset) {
    if (preset < 1 || preset > LookDlss5Presets) return false;
    const float *p = kDlss5Presets[preset - 1];
    o.dlss5_tone = p[0], o.dlss5_detail = p[1], o.dlss5_mix = preset <= LookDlss5PresetsMixed;
    if (o.dlss5_mix) o.dlss5_keep = p[2];
    return true;
}
unsigned look_dlss5_preset_of(const LookOptions &o) {
    for (unsigned i = 0; i < LookDlss5Presets; ++i) {
        const bool mix = i < LookDlss5PresetsMixed;
        if (o.dlss5_tone == kDlss5Presets[i][0] && o.dlss5_detail == kDlss5Presets[i][1] && (o.dlss5_mix != 0) == mix &&
            (!mix || o.dlss5_keep == kDlss5Presets[i][2])) return i + 1;
    }
    return 0;
}
unsigned look_preset_of(const LookOptions &o) {
    for (unsigned i = 0; i < LookPresets; ++i) {
        const LookPreset &p = kPresets[i];
        if (o.detail == p.detail && o.sun_soft == p.sun_soft && o.sun_bounce == p.sun_bounce &&
            o.lamps_own == p.lamps_own && o.lamps_all == p.lamps_all && o.ao == p.ao &&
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
    o.vr_dlss = DlssBalanced;
    o.aniso = 1;
    o.sharpen = 0.1f;
    o.sun_own = 1;
    o.rock_soft = 0.1f;
    o.sun_size = 0.65f;
    o.sun_horizon = 1, o.sun_horizon_height = 20.f;
    o.sun_tilt = 15.f, o.night = 0.5f;
    o.sun_darkness = 0.3f, o.sun_characters_shade = 0.2f;
    o.bounce_strength = 0.75f, o.bounce_colour = 0.75f, o.bounce_floor = 0.35f, o.bounce_lamp_strength = 1.5f;
    o.bounce_caves = 1, o.min_light = 0.75f, o.glow_light = 0.5f;
    o.lamp_strength = 1.75f, o.lamp_reach = 3.f;
    o.lamps_body = 1;
    o.ao_strength = 1.f, o.ao_radius = 2.5f;
    o.dlss_effects = 1;
    o.glows = 0, o.glows_still = 1;   // the big far glows hidden; held still if shown
    o.lamp_halos = 0;   // the game's glow cards at lamps hidden: the lamps' own light instead
    // What a preset sets (look_preset_keys) is Medium's, for when the lighting is switched on without a preset picked.
    look_preset(o, 2);
    look_preset(o, LookPresetOff);   // starting with the game's own lighting: the player picks a preset to add ours
    return o;
}

void look_read_ini(LookOptions &o, const std::function<std::string(const char *key)> &get,
                   const std::function<void(const std::string &line)> &complain) {
    const auto bad = [&](const char *key, const std::string &text, const char *takes) {
        complain(std::string(key) + " = " + text + " not understood (" + takes + "); the start value stays");
    };
    for (const LookSetting &k : kLookSettings) {   // (a setting with no ini key here has its own code below, or none)
        const std::string text = k.ini ? get(k.ini) : std::string();
        if (text.empty()) continue;
        if (k.whole_ini) {   // a whole number, 0 off and anything else on (as the renderer's other integer keys)
            char *end = nullptr;
            const long v = std::strtol(text.c_str(), &end, 10);
            if (*end) bad(k.ini, text, "0 or 1");
            else o.*k.u = v != 0;
        } else if (k.off) {
            if (text == k.off || text == k.on) o.*k.u = text == k.on ? 1 : 0;
            else bad(k.ini, text, (std::string(k.off) + " or " + k.on).c_str());
        } else if (!setting_number(text.c_str(), k, o.*k.f)) {
            char takes[48];
            std::snprintf(takes, sizeof takes, "%g to %g", double(k.lo), double(k.hi));
            bad(k.ini, text, takes);
        }
    }
    for (const auto &dial : kDlss5Dials) {
        const std::string key = std::string("native.dlss5_") + dial.word, text = get(key.c_str());
        if (!text.empty() && !dlss5_dial(text.c_str(), dial, o)) bad(key.c_str(), text, "0 or more");
    }
    // Path tracing's Character Brightness by its older name, from before it took in the sun's share: that 1.3 is today's 1.
    if (const std::string text = get("native.rt_traced_characters"); !text.empty() && get("native.rt_traced_bodies").empty()) {
        float old = 0;
        if (number(text.c_str(), 0.5f, 3, old)) o.traced_characters = std::clamp(old / 1.3f, 0.5f, 3.f);
        else bad("native.rt_traced_characters", text, "0.5 to 3");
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
    } else if (n == 3 && is(verb, "lamps") && (is(word, "personalplace") || is(word, "targetplace") || is(word, "target2place"))) {
        uint32_t &place = is(word, "personalplace") ? next.personal_place : is(word, "targetplace") ? next.target_place : next.target2_place;
        if (is(count, "camera")) place = 0, ok = true;   // ... the offset from the camera, or the facing
        else if (is(count, "facing")) place = 1, ok = true;
        else { float v = 0; ok = number(count, 0, 1, v); if (ok) place = v >= 0.5f; }
    } else if (n == 3 && is(verb, "lamps") && is(word, "target2")) {   // the target body light: on, off
        ok = flag(count, "off", "on", next.target2);
    } else if (n == 3 && is(verb, "lamps") && is(word, "target2strength")) {
        ok = number(count, 0, 3, next.target2_strength);
    } else if (n == 3 && is(verb, "lamps") && is(word, "target2reach")) {
        ok = number(count, 2, 15, next.target2_reach);
    } else if (n == 3 && is(verb, "lamps") && is(word, "target2height")) {
        ok = number(count, 0, 4, next.target2_height);
    } else if (n == 3 && is(verb, "lamps") && is(word, "target2toward")) {
        ok = number(count, -4, 4, next.target2_toward);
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


bool look_apply_command(LookOptions &o, const char *line, bool rays) {
    if (!line || strnlen(line, 256) == 256) return false;
    // (A's fork: 32 wide: "personalstrength", 16 letters, was cut to 15 and never matched)
    char verb[32]{}, word[32]{}, count[32]{}, value[32]{}, extra[2]{};
    const int n = std::sscanf(line, "%31s %31s %31s %31s %1s", verb, word, count, value, extra);
    LookOptions next = o;
    bool ok = false;
    // A setting as the table types it (its words, then a switch's word or a number in its range); the others below.
    const LookSetting *row = nullptr;
    if (n == 2 || n == 3) {
        const std::string words = n == 2 ? std::string(verb) : std::string(verb) + " " + word;
        for (const LookSetting &k : kLookSettings)
            if (k.command && !k.own_command && words == k.command) row = &k;
    }
    if (fork_option(n, verb, word, count, next, ok)) {   // (A's fork's words first: My Lights)
    } else if (row) {
        const char *arg = n == 2 ? word : count;
        ok = row->off ? flag(arg, row->off, row->on, next.*row->u) : setting_number(arg, *row, next.*row->f);
    } else if (n == 1) {
        ok = is(verb, "status") || flag(verb, "off", "on", next.look);   // "on", "off", "toggle" switch the master
    } else if (n == 2) {
        if (is(verb, "names")) ok = flag(word, "before", "after", next.names_after);   // (xiris.ini's words: off, on)
        else if (is(verb, "dlss5")) {   // DLSS 5 (a trial): off, on or toggle
            ok = flag(word, "off", "on", next.dlss5);
            if (ok && next.dlss5) ++next.helper_serial;   // it needs the helper: a new try after a failure too
        }
        else if (is(verb, "preset")) {   // a quality preset: off, low, medium, high or ultra (look_preset)
            if (is(word, "off")) ok = look_preset(next, LookPresetOff);
            for (unsigned i = 0; i < LookPresets && !ok; ++i)
                if (is(word, kPresets[i].name)) ok = look_preset(next, i + 1);
        }
        else if (is(verb, "jitter")) {   // "toggle" from big is off
            ok = flag(word, "off", "on", next.jitter);
            if (ok) next.jitter_frames = 0;
        } else if (is(verb, "helper")) {   // "toggle": off to on, on or mark to off
            if (is(word, "mark")) { next.helper = HelperMark; ok = true; }
            else if (is(word, "toggle")) { next.helper = next.helper ? HelperOff : HelperOn; ok = true; }
            else ok = flag(word, "off", "on", next.helper);
            if (ok && next.helper) ++next.helper_serial;   // asking for it again is a new try after a failure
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
    } else if (n == 3 && gone_setting(verb, word, count)) {   // (release 1.0.8's add-on and before still send them)
        ok = true;
    } else if (n == 3 && is(verb, "sun") && is(word, "hour")) {   // the held hour: 0 to 24, as 18.5 or 18:30
        int h = 0, m = 0;
        char tail = 0;
        if (std::sscanf(count, "%d:%d%c", &h, &m, &tail) == 2 && h >= 0 && h <= 24 && m >= 0 && m < 60 && h * 60 + m <= 1440) {
            next.sun_hour = h + m / 60.f;
            ok = true;
        } else ok = !std::strchr(count, ':') && number(count, 0, 24, next.sun_hour);
    } else if (n == 3 && is(verb, "sun") && is(word, "maps")) {   // shadow maps in place of rays
        ok = flag(count, "off", "on", next.sun_maps);
        if (ok && next.sun) ++next.helper_serial;   // changing method can recover from a failed ray or map pass
    } else if (n == 3 && is(verb, "dlss5")) {   // DLSS 5's own dials, 0 to their tops; its look, model, preset and size
        static const char *looks[] = {"default", "natural", "cinematic"}, *presets[] = {"faithful", "balanced", "strong", "nvidia", "full"},
                          *sizes[] = {"full", "high", "balanced", "performance"}, *models[] = {"default", "a", "b", "c", "d"};
        if (is(word, "look")) {
            for (uint32_t i = 0; i < 3; ++i)
                if (is(count, looks[i])) { next.dlss5_look = i; ok = true; }
        } else if (is(word, "model")) {
            for (uint32_t i = 0; i < 5; ++i)
                if (is(count, models[i])) { next.dlss5_model = i; ok = true; }
        } else if (is(word, "passes")) {
            float passes = 0;
            if (number(count, 1, 4, passes) && passes == float(uint32_t(passes))) { next.dlss5_passes = uint32_t(passes); ok = true; }
        } else if (is(word, "preset")) {
            for (uint32_t i = 0; i < LookDlss5Presets; ++i)
                if (is(count, presets[i])) ok = look_dlss5_preset(next, i + 1);
        } else if (is(word, "size")) {
            for (uint32_t i = 0; i < 4; ++i)
                if (is(count, sizes[i])) { next.dlss5_size = i; ok = true; }
        } else {
            for (const auto &dial : kDlss5Dials)
                if (is(word, dial.word)) ok = dlss5_dial(count, dial, next);
        }
    } else if (n == 3 && is(verb, "ao") && is(word, "view")) {   // contact shading alone (a check)
        ok = flag(count, "off", "on", next.ao_view);
        if (ok && next.ao_view) next.view = next.traced_view = 0;   // (one view at a time)
    } else if (n == 3 && is(verb, "traced") && is(word, "bounces")) {   // path tracing: bounces traced before the meters, 1 to 3
        float bounces = 0;
        ok = number(count, 1, 3, bounces);
        if (ok) next.traced_bounces = uint32_t(bounces + 0.5f);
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
    } else if (n == 3 && is(verb, "hdr") && is(word, "white")) {   // paper white: 0 (Windows' own) or 80 to 480 nits
        float white = 0;
        ok = number(count, 0, 480, white) && (white == 0 || white >= 80);
        if (ok) next.hdr_white = white;
    } else if (n == 3 && is(verb, "hdr") && is(word, "peak")) {   // the world's brightest: 0 (the screen's own) or 200 to 10000 nits
        float peak = 0;
        ok = number(count, 0, 10000, peak) && (peak == 0 || peak >= 200);
        if (ok) next.hdr_peak = peak;
    } else if (n == 3 && is(verb, "fps") && is(word, "background")) {   // behind other windows: off or 5 to 1000
        ok = look_parse_fps(count, 5, next.fps_background);
    } else if (n == 3 && is(verb, "sun") && is(word, "rocksoft")) {   // round rock's cut: 0 by the true face, to 1 by the smooth normal
        ok = number(count, 0, 1, next.rock_soft);
        if (ok && next.rock_soft < 0.005f) next.rock_soft = 0.f;   // a slider's 0 is 0
    } else if (n == 3 && is(verb, "sun") && is(word, "darkness")) {   // the tuning tab: -1 lighter shade to 1 darker
        ok = number(count, -1, 1, next.sun_darkness);
        if (ok && next.sun_darkness > -0.005f && next.sun_darkness < 0.005f) next.sun_darkness = 0.f;   // a slider's 0 is 0
    } else if (n == 4 && is(verb, "sun") && is(word, "characters") && is(count, "shade")) {   // 0 to 1: characters darker in shade
        ok = number(value, 0, 1, next.sun_characters_shade);
        if (ok && next.sun_characters_shade < 0.005f) next.sun_characters_shade = 0.f;
    } else if (n == 3 && is(verb, "framegen") && is(word, "by")) {   // who makes frame generation's frames (a new try too)
        static const char *names[Upscalers] = {"auto", "dlss", "fsr"};
        for (uint32_t u = 0; u < Upscalers; ++u)
            if (is(count, names[u])) { next.framegen_by = u; ++next.helper_serial; ok = true; }
    } else if (n == 3 && is(verb, "dlss") && is(word, "vr")) {   // VR: DLSS's mode in the headset's eyes (its own choice)
        static const char *modes[DlssModes] = {"off", "dlaa", "quality", "balanced", "performance"};
        for (uint32_t m = 0; m < DlssModes; ++m)
            if (is(count, modes[m])) { next.vr_dlss = m; ok = true; }
        // (No new try of the helper here: flat would take it too. A new mode in the headset makes its DLSS anew.)
    } else if (n == 3 && is(verb, "jitter") && is(word, "big")) {   // the test shift, for N frames
        char *end = nullptr;
        const long frames = std::strtol(count, &end, 10);
        if (*end == 0 && frames >= 1 && frames <= 600) { next.jitter = JitterBig; next.jitter_frames = uint32_t(frames); ok = true; }
    }
    // Path tracing never runs without the upscaler: chosen with it off, Quality; off asked for with path tracing, the mode kept.
    // Not on a card with shadow maps alone: path tracing cannot run there (the choice stays for a card that can), so Off
    // is Off, as the panel offers it. On a card that can, the frame gives it Quality (look_traced_dlss).
    if (ok && rays && next.traced && !next.dlss) next.dlss = o.dlss && o.traced ? o.dlss : uint32_t(DlssQuality);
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
    s += o.vr_ahead ? ", the headset one frame ahead" : ", the headset not ahead";
    if (o.sun && o.sun_strength < 1.f) {
        char text[64];
        snprintf(text, sizeof text, ", sun shadows on (strength %.2f)", o.sun_strength);
        s += text;
    } else s += o.sun ? ", sun shadows on" : ", sun shadows off";
    if (o.sun && o.sun_maps) s += ", from shadow maps (not ray-traced)";
    if (o.sun && o.sun_own) {
        s += o.sun_rock == RockFlat ? ", our own sun and moon light (each face by its own facing)"
                                    : ", our own sun and moon light (the game's rounded light, gone where a face turns from it)";
        if (o.water) s += ", the game's water kept under its level and mirrored wherever it lies (a trial)";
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
            snprintf(text, sizeof text, ", lamps and torches as our own lights (%.2f, reach x%.2f)", o.lamp_strength, o.lamp_reach);
            s += text;
            if (o.lamp_size > 0.f) {
                snprintf(text, sizeof text, ", their shadows soft (lamps %.2f units wide)", o.lamp_size);
                s += text;
            }
        }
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
                     "game's ambient)", o.bounce_strength, o.bounce_sky, o.bounce_back, o.bounce_colour, o.bounce_floor);
            s += text;
            if (o.bounce_lamp_strength > 0.f) {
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
        if (o.sun_characters_shade != 0.f) {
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
    else if (o.sun) s += ", faces turned from the sun take shadows";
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
                 o.ao_view ? ", characters too, shown alone" : ", characters too");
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
    if (o.sun && o.sun_own && o.lamps_own) {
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
        if (o.lamps_plants) s += ", glowing plants and mushrooms as lamps";   // (which glowing things count as lamps)
        if (!o.lamps_crystals) s += ", crystals not as lamps";
        if (!o.lamps_windows) s += ", windows not as lamps";
    }
    if (o.lamps_all && ((o.sun && o.sun_own && o.lamps_own) || (o.sun_bounce && o.bounce_lamp_strength > 0.f))) s += ", every lamp in view lit";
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
    if (!o.dlss && !o.sun)   // DLSS and the sun run in the helper, whatever its own switch says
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
    if (o.hdr) {
        char white[32] = "as Windows has it", peak[32] = "the screen's own", both[160];
        if (o.hdr_white > 0) std::snprintf(white, sizeof white, "%.0f nits", o.hdr_white);
        if (o.hdr_peak > 0) std::snprintf(peak, sizeof peak, "%.0f nits", o.hdr_peak);
        std::snprintf(both, sizeof both, ", HDR on an HDR screen (paper white %s, peak %s, sunlight %.0f %%, sky %.0f %%)", white, peak,
                      o.hdr_sun * 100.f, o.hdr_sky * 100.f);
        s += both;
    }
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
    if (o.dlss5) {
        std::snprintf(fps, sizeof fps, ", DLSS 5 (a trial; %.0f %%)", 100 * o.dlss5_amount);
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

// The Windower panel finds the command file in xiris\commands by XIRIS_DIR (host.cpp); panels from 1.0.7 and before look only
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
    const std::wstring file = dir + L"\\look-command.txt";   // (never our own: that one is in xiris\commands)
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

void look_settings_state(const std::string &values) {
    std::lock_guard<std::mutex> lock(mutex);
    state = values;
}

std::string look_values(const LookOptions &o) {
    std::string s;
    char line[192];
    for (const LookSetting &k : kLookSettings) {
        if (!k.key) continue;
        if (k.u) snprintf(line, sizeof line, "%s=%u\n", k.key, o.*k.u);
        else if (k.f) snprintf(line, sizeof line, "%s=%.*f\n", k.key, k.digits, o.*k.f);
        else if (!std::strcmp(k.key, "preset_keys")) snprintf(line, sizeof line, "%s=%s\n", k.key, look_preset_keys());   // (worked out)
        else snprintf(line, sizeof line, "%s=%u\n", k.key, !std::strcmp(k.key, "preset") ? look_preset_of(o) : look_dlss5_preset_of(o));
        s += line;
    }
    std::string on, off;   // what the chosen diagnostics check holds (the panel's Diagnostics tab says so)
    look_check_holds(o, on, off);
    return s + "check_on=" + on + "\ncheck_off=" + off + "\n";
}
}

namespace xi12::native { namespace { int (*panel_handler)(const char *) = nullptr; } }
// A's fork: who you are and what you target, as the Windower add-on says ("who <your id> <your index> <target id> <target
// index>", 0 for none), for the personal and target lights (effect_lights.inl). Unknown until a first "who" arrives.
namespace xi12::native { namespace { std::atomic<uint32_t> who_self{0}, who_self_index{0}, who_target{0}, who_target_index{0};
    std::atomic<bool> who_known{false}, who_facing_known{false}; std::atomic<int> who_self_facing{0}, who_target_facing{0}; } }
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
bool xi12::native::look_facing(float &self, float &target) {
    if (!who_facing_known.load(std::memory_order_acquire)) return false;
    self = who_self_facing.load() / 1000.f, target = who_target_facing.load() / 1000.f;   // (milliradians on the line)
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
        unsigned a = 0, b = 0, c = 0, d = 0; int e = 0, f = 0;
        const int got = std::sscanf(line + 4, "%u %u %u %u %d %d", &a, &b, &c, &d, &e, &f);
        if (got < 4) return 0;
        who_self = a, who_self_index = b, who_target = c, who_target_index = d;
        if (got == 6) {   // (facings in milliradians, from the add-on of A's fork's facing batch on)
            who_self_facing = e, who_target_facing = f;
            who_facing_known.store(true, std::memory_order_release);
        }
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
    // The card as the renderer last reported it, read as the panel reads it: state_rt=maps is shadow maps alone.
    const bool rays = state.find("\nstate_rt=maps\n") == std::string::npos;
    if (line && !std::strcmp(line, "defaults")) {   // every setting back to its start value (the panels' Reset to Defaults)
        next = base = start;
        next.stats_serial = current.stats_serial, next.helper_serial = current.helper_serial;
    } else if (!look_apply_command(next, line, rays)) return 0;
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
