#include "panel_rows.hpp"
#define NOMINMAX
#include "../../rtworker/look_protocol.hpp"
#include "panel_i18n.hpp"
#include "../look_settings.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

// The add-ons' xiris_rows.lua, row for row: every label, help text, note and state line is the same, byte for byte.
namespace xi12::panel {
namespace {
const std::string *find(const Values &v, const std::string &key) {
    const auto i = v.find(key);
    return i == v.end() ? nullptr : &i->second;
}
bool is(const Values &v, const std::string &key, const char *text) {
    const std::string *s = find(v, key);
    return s && *s == text;
}
// Lua's tonumber: the whole text as a number, spaces around it allowed; false for an empty text or one that is not a number.
bool tonumber(const std::string &text, double &n) {
    const char *s = text.c_str();
    char *end = nullptr;
    n = std::strtod(s, &end);
    if (end == s) return false;
    while (std::isspace((unsigned char)*end)) ++end;
    return !*end;
}
double number_or(const std::string &text, double fallback) {
    double n;
    return tonumber(text, n) ? n : fallback;
}
std::string f(const char *fmt, ...) {
    va_list a, b;
    va_start(a, fmt);
    va_copy(b, a);
    std::string s(std::max(0, vsnprintf(nullptr, 0, fmt, a)), '\0');
    vsnprintf(&s[0], s.size() + 1, fmt, b);
    va_end(b);
    va_end(a);
    return s;
}
std::string tostring(double n) { return f("%.14g", n); }   // Lua's own (a number joined to text, tostring)
// Lua's list[n]: the entry when n is a whole number from `first` (the list's first index) on, else nil.
const char *at(const std::vector<const char *> &list, int first, double n) {
    const double i = n - first;
    return i >= 0 && i < list.size() && i == std::floor(i) ? list[size_t(i)] : nullptr;
}

// Each setting: the command that sets it from the value as the renderer reports it.
using Form = std::function<std::string(const std::string &)>;
std::string onoff(const std::string &v) { return number_or(v, 0) != 0 ? "on" : "off"; }
std::string decimal(const std::string &v) { return f("%.3f", number_or(v, 0)); }
Form word(int first, std::vector<const char *> list, const char *fallback) {
    return [=](const std::string &v) { const char *w = at(list, first, number_or(v, 0)); return std::string(w ? w : fallback); };
}
Form cmd(const char *prefix, Form form) { return [=](const std::string &v) { return prefix + (" " + form(v)); }; }
Form cmd_switch(const char *prefix) { return cmd(prefix, onoff); }
Form cmd_number(const char *prefix) { return cmd(prefix, decimal); }
const std::vector<const char *> DLSS = { "off", "dlaa", "quality", "balanced", "performance" };   // from 0

// The settings with a choice of words, and the master (sent as the add-ons sent it: "on", "off"); every other one from its
// line in the settings' table (look_settings.hpp): a switch's words, or a number.
const std::unordered_map<std::string, Form> &commands() {
    static const std::unordered_map<std::string, Form> list = [] {
        std::unordered_map<std::string, Form> l = {
            { "look", onoff },
            { "preset", cmd("preset", word(1, { "low", "medium", "high", "ultra", "off" }, "off")) },
            { "world", [](const std::string &s) { const double v = number_or(s, 100); return "world " + (v == 0 ? "game" : v == 100 ? "screen" : tostring(v)); } },
            { "fps_limit", [](const std::string &s) { const double v = number_or(s, 1); return "fps " + (v == 0 ? "off" : v == 1 ? "screen" : tostring(v)); } },
            { "fps_background", [](const std::string &s) { const double v = number_or(s, 0); return "fps background " + (v == 0 ? "off" : tostring(v)); } },
            { "cutscene_speed", [](const std::string &s) { const double v = number_or(s, 1); return "cutscene " + (v <= 1 ? "off" : tostring(v)); } },
            { "dlss", cmd("dlss", word(0, DLSS, "off")) }, { "vr_dlss", cmd("dlss vr", word(0, DLSS, "quality")) },
            { "upscaler", cmd("upscaler", word(0, { "auto", "dlss", "fsr" }, "auto")) },
            { "framegen", [](const std::string &s) { const double n = number_or(s, 0); return "framegen " + (n >= 1 && n <= 3 ? tostring(n + 1) + "x" : "off"); } },
            { "framegen_by", cmd("framegen by", word(0, { "auto", "dlss", "fsr" }, "auto")) },
            { "dlss5_look", cmd("dlss5 look", word(0, { "default", "natural", "cinematic" }, "default")) },
            { "dlss5_preset", cmd("dlss5 preset", word(1, { "faithful", "balanced", "strong", "nvidia", "full" }, "full")) },
            { "dlss5_model", cmd("dlss5 model", word(0, { "default", "a", "b", "c", "d" }, "default")) },
            { "dlss5_size", cmd("dlss5 size", word(0, { "full", "high", "balanced", "performance" }, "full")) },
            { "traced_preset", cmd("traced preset", word(0, { "default", "d", "e", "f" }, "default")) },
            { "traced_view", cmd("traced view", word(0, { "off", "direct", "bounced", "least", "meters", "albedo", "normal" }, "off")) },
            { "personal", cmd_switch("lamps personal") }, { "personal_strength", cmd_number("lamps personalstrength") },   // (A's fork)
            { "personal_reach", cmd_number("lamps personalreach") }, { "personal_height", cmd_number("lamps personalheight") },
            { "personal_colour", cmd_number("lamps personalcolour") }, { "personal_when", cmd_number("lamps personalwhen") },
            { "target", cmd_switch("lamps target") }, { "target_strength", cmd_number("lamps targetstrength") },
            { "target_reach", cmd_number("lamps targetreach") }, { "target_height", cmd_number("lamps targetheight") },
            { "target_colour", cmd_number("lamps targetcolour") }, { "target_glide", cmd_number("lamps targetmove") },
            { "spell_fade", cmd_number("lamps spellfade") }, { "personal_flicker", cmd_number("lamps personalflicker") },
            { "named", cmd_switch("lamps named") }, { "target_glide_speed", cmd_number("lamps targetglide") },
            { "seasons", cmd_switch("sun seasons") }, { "season_tilt", cmd_number("sun seasontilt") }, { "moon_phase", cmd_number("sun moonphase") }, { "small_soft", cmd_number("sun smallsoft") },
            { "personal_toward", cmd_number("lamps personaltoward") }, { "target_toward", cmd_number("lamps targettoward") },
        { "personal_place", cmd_number("lamps personalplace") }, { "target_place", cmd_number("lamps targetplace") },
        { "target2", cmd_switch("lamps target2") }, { "target2_place", cmd_number("lamps target2place") },
        { "target2_strength", cmd_number("lamps target2strength") }, { "target2_reach", cmd_number("lamps target2reach") },
        { "target2_height", cmd_number("lamps target2height") }, { "target2_toward", cmd_number("lamps target2toward") },
            { "cast_toward", cmd_number("lamps casttoward") },
            { "cast_light", cmd_number("lamps cast") }, { "cast_reach", cmd_number("lamps castreach") }, { "cast_self", cmd_switch("lamps castself") },
            { "cast_party", cmd_switch("lamps castparty") }, { "cast_others", cmd_switch("lamps castothers") },
            { "cast_mobs_ours", cmd_switch("lamps castmobs") }, { "cast_mobs_others", cmd_switch("lamps castothermobs") },
        };
        for (const native::LookSetting &k : native::kLookSettings) {
            if (!k.key || !k.command || l.count(k.key)) continue;
            if (k.off) l.emplace(k.key, cmd(k.command, [off = k.off, on = k.on](const std::string &v) { return std::string(number_or(v, 0) != 0 ? on : off); }));
            else if (k.lo < k.hi) l.emplace(k.key, cmd_number(k.command));
        }
        return l;
    }();
    return list;
}

// What the row makers read (the Lua's `c`): the values, and whether the headset and path tracing run.
struct C {
    const Values &v;
    bool vr, pt;          // pt: path tracing chosen, on a card that runs it
    int chosen, mode;     // the lighting chosen (lighting()), and the one this card runs (Shadow Maps in place of rays)
    const std::string *get(const char *k) const { return find(v, k); }
    bool has(const char *k) const { return get(k) != nullptr; }
    bool is(const char *k, const char *text) const { return panel::is(v, k, text); }
    std::string str(const char *k, const char *fallback) const { const std::string *s = get(k); return s ? *s : fallback; }   // `c.v.k or fallback`
    double num(const char *k, double fallback = 0) const { const std::string *s = get(k); return s ? number_or(*s, fallback) : fallback; }
    bool on(const char *k) const { return num(k) != 0; }
    bool maps() const {
        const unsigned features = unsigned(num("state_sun_features"));
        return is("state_rt", "maps") || (on("sun_maps") && (!features || (features & look::SunMaps)));
    }
};

// A row being made. Its setters are the Lua row makers' options (`o`), named after the fields they set.
struct R : Row {
    R &indent(int n) { Row::indent = n; return *this; }
    R &off(bool b) { Row::off = b; return *this; }
    R &why(const std::string &s) { Row::why = trs(s); return *this; }
    R &part(const std::string &s) { Row::part = trs(s); return *this; }
    R &vr_why(const std::string &s) { Row::vr_why = trs(s); return *this; }
    R &vr_note(const std::string &s) { Row::vr_note = trs(s); return *this; }
    R &none(const std::string &s) { Row::none = trs(s); return *this; }
    R &dlaa(const std::string &s) { Row::dlaa = trs(s); return *this; }
    R &first(int n) { Row::first = n; return *this; }
    R &headset() { Row::headset = true; return *this; }
    R &check() { Row::check = true; return *this; }
    R &rays() { Row::rays = true; return *this; }
    R &any_card() { Row::any_card = true; return *this; }
};
R row(Kind kind, const std::string &key, const std::string &label, const std::string &help) {
    R r;
    r.kind = kind, r.key = key, r.label = trs(label), r.help = trs(help);
    return r;
}
R toggle(const char *key, const char *label, const std::string &help) { return row(Kind::Toggle, key, label, help); }
// Sliders show value * scale through fmt.
R slider(const char *key, const char *label, double lo, double hi, const char *fmt, double scale, const std::string &help) {
    R r = row(Kind::Slider, key, label, help);
    r.lo = lo, r.hi = hi, r.fmt = fmt ? tr(fmt) : "", r.scale = scale;
    return r;
}
R choice(const char *key, const char *label, std::vector<Item> items, const std::string &help) {
    R r = row(Kind::Choice, key, label, help);
    for (Item &it : items) {
        it.label = trs(it.label);
        if (!it.group.empty()) it.group = trs(it.group);
    }
    r.items = std::move(items);
    return r;
}
R heading(const char *text) { return row(Kind::Heading, "", text, ""); }
R state(const std::string &text) { return row(Kind::State, "", text, ""); }   // without text: Lua's nil, left out by rows()
R button(const char *label, const char *help, std::function<void(const Set &, const Send &)> act) {
    R r = row(Kind::Button, "", label, help);
    r.act = std::move(act);
    return r;
}
const char *const PCT = "%.0f%%";
const char *const CEL_VR = "Flat screen only, not in VR";   // (Cel Shading is drawn in the flat window pass)

// Over the tabs: the master switch, the lighting and its quality preset.
std::vector<Row> top(const C &c) {
    const bool look_off = c.is("look", "0"), unavailable = c.is("state_rt", "no");
    const std::string *pt = c.get("state_traced");
    R mode = choice("lighting", "Lighting", { { 0, "Off (Game's Lighting)" }, { 1, "Shadow Maps" }, { 2, "Ray Tracing" }, { 3, "Path Tracing" } },
        "Which lighting XIris draws. Off: the game's own. Shadow Maps: real sun and moon shadows, on any graphics card. Ray "
        "Tracing: traced shadows, global illumination, lamps, and AO. Path Tracing: every light traced at every pixel, "
        "the most demanding. Each setting keeps one value in every mode: switching changes no value, but Path Tracing "
        "turns Upscaling Off into Quality.").off(look_off);
    const unsigned kinds = unsigned(c.num("state_sun_features"));
    for (Item &it : mode.items)
        it.off = it.value > 0 && (unavailable || (it.value >= 2 && c.is("state_rt", "maps")) || (it.value == 1 && kinds && !(kinds & look::SunMaps)));
    return {
        toggle("look", "XIris Graphics", "All of XIris's improvements to the picture. Off shows the game's original look, "
            "for comparing; everything else waits while it is off, except V-Sync, Max FPS, Background FPS, Cutscene Speed, HDR "
            "and Maximum LOD."),
        mode,
        state(c.chosen > c.mode ? "This graphics card can't ray trace: Shadow Maps run instead. Your choice stays for a card that can."
            : c.chosen < c.mode ? "Shadow method: Ray Tracing (shadow maps unavailable)." : ""),
        state(unavailable && c.chosen ? f(tr("Sun shadows are unavailable. %s"), c.str("state_rt_why", "").c_str()) : ""),
        state(c.pt && pt && *pt == "failed" ? "Path Tracing could not start: Ray Tracing runs instead. xiris-helper.log says why."
            : c.pt && pt && *pt != "on" && *pt != "off" && *pt != "starting" ? f(tr("Not running: %s."), pt->c_str()) : ""),
        choice("preset", "Quality Preset", { { 1, "Low" }, { 2, "Medium" }, { 3, "High" }, { 4, "Ultra" } },
            "What the chosen lighting costs, in one step. It sets the expensive switches (soft shadows, GI, lamps and every "
            "lamp, lamp size and draw distance, AO, volumetric light, Maximum LOD, path tracing bounces and lamp sampling, VR "
            "Lens Edge Optimization); brightness and colour dials stay as you set them. "
            "Custom: one of them changed since.").none("Custom").off(look_off || !c.chosen),
    };
}

std::vector<Row> display(const C &c) {
    const bool upscaled = c.num("dlss") >= 2;
    const bool timing_off = c.is("state_timing", "off");
    return {
        toggle("vsync", "V-Sync", "Waits for the screen's refresh, so the picture never tears. Usually on with G-Sync; "
            "Max FPS still sets the rate.").vr_why("In VR: the headset sets the pace"),
        choice("fps_limit", "Max FPS", { { 0, "Unlimited" }, { 1, "Match Display" }, { 30, "30" }, { 60, "60" }, { 90, "90" },
            { 120, "120" }, { 144, "144" }, { 165, "165" }, { 240, "240" }, { 360, "360" } }, std::string("Caps the frame rate; the game "
            "keeps its normal speed at any rate. Match Display: the refresh rate with V-Sync, a little under it without "
            "(for G-Sync). With Frame Generation it counts the frames shown. Outside the game world: 60 at most.")
            + (c.vr ? " In VR: the headset's refresh." : "")).off(timing_off),
        state(timing_off ? f(tr("The game keeps its own timing: %s."), c.str("state_timing_why", "?").c_str()) : ""),
        state(c.is("state_timing", "on") && c.has("state_smooth")
            ? f(tr("Smooth motion: %s of the game's routines given each frame's own share of time."), c.str("state_smooth", "").c_str()) : ""),
        choice("fps_background", "Background FPS", { { 0, "Same as Max FPS" }, { 15, "15 FPS" }, { 30, "30 FPS" }, { 60, "60 FPS" } },
            "The frame rate while another window is in front.").indent(1).off(timing_off),
        toggle("show_fps", "FPS Counter", "The game's FPS in a small box at the top left (it can be dragged); under it the "
            "frames shown: FG with Frame Generation, SW with Spacewarp in VR. /xiris fps switches it too (Windower: //xiris fps)."),
        choice("panel_size", "Panel Size", { { 50, "50%" }, { 60, "60%" }, { 70, "70%" }, { 80, "80%" }, { 90, "90%" },
            { 100, "100%" }, { 110, "110%" }, { 125, "125%" }, { 150, "150%" }, { 175, "175%" }, { 200, "200%" } },
            "The size of this panel and the FPS counter. 100% is as big as Windows' display scaling for this screen makes "
            "other programs (Windows' Settings, Display, Scale)."),
        choice("panel_lang", "Language", { { 0, "Auto (System)" }, { 1, "English" }, { 2, "Chinese (Simplified)" }, { 3, "Japanese" } },
            "Panel display language (saved per PC, kept across characters and Reset to Defaults). Auto follows Windows' "
            "display language. Custom overrides can be placed in xiris\\settings\\lang\\<code>.txt (also /xiris lang auto|en|zh|ja)."),
        choice("cutscene_speed", "Cutscene Speed", { { 1, "Normal Speed" }, { 2, "2x Speed" }, { 3, "3x Speed" },
            { 4, "4x Speed" }, { 5, "5x Speed" }, { 6, "6x Speed" } }, "Plays cutscenes faster: walking, talking and their "
            "effects together. Their choice menus (answers, items shown, yes and no) stay at normal speed while open.").off(timing_off),
        choice("world", "Render Scale", { { 0, "Game Resolution" }, { 50, "50%" }, { 75, "75%" },
            { 100, "100% (Window)" }, { 125, "125%" }, { 150, "150%" }, { 200, "200%" } },
            "The resolution the 3D world is drawn at, compared with your window. Lower is faster; above 100% is sharper and "
            "slower. Menus and names are not affected.").off(upscaled).vr_why("In VR: VR Render Scale and VR DLSS set it"),
        state(!c.vr && upscaled ? "Set by the upscaler while Quality, Balanced or Performance is on." : ""),
        state(!c.vr && c.has("state_world") && c.has("state_window")
            ? f(tr("Render resolution %s, window %s."), c.get("state_world")->c_str(), c.get("state_window")->c_str()) : ""),
        toggle("detail", "Maximum Level of Detail (LOD)", "Scenery always uses its most detailed models at any distance, "
            "so trees, arches and gates no longer change shape as you move."),
        state(c.is("state_detail", "unavailable") ? "Only XIris's scenery: the game's own detail setting was not found in this game build."
            : c.is("state_detail", "changed") ? "Only XIris's scenery: another tool has changed the game's detail setting." : ""),
        toggle("aniso", "Anisotropic Filtering (16x)", "Ground, roads and walls seen at a slant stay sharp instead of "
            "blurring into the distance."),
        slider("sharpen", "Sharpening", 0, 100, PCT, 100, "Edges and fine detail made crisper after upscaling, or at Render "
            "Scale 100%. Menus and names are not affected. 0%: off."),
    };
}

// The upscaler (the renderer's state_upscaler: the one in use) and its modes; mode 1 is DLSS's DLAA or FSR's Native AA
// (a modes row's `dlaa`: that mode's name).
struct Upscaler { bool fsr; const char *dlaa; bool blocked; };
Upscaler upscaler_of(const C &c) {
    const bool fsr = c.is("state_upscaler", "fsr");
    // (as the Lua's `fsr and a or b`: DLSS's availability also when FSR is in use but its own is not reported)
    return { fsr, fsr ? "Native AA" : "DLAA", c.is(fsr && c.has("state_fsr_available") ? "state_fsr_available" : "state_dlss_available", "no") };
}
std::vector<Row> dlss(const C &c) {
    const std::string s = c.str("state_dlss", "off");
    std::vector<Row> rows;
    const Upscaler u = upscaler_of(c);
    const double chosen = c.num("upscaler");
    rows.push_back(choice("upscaler", "Upscaler", { { 0, "Automatic" }, { 1, "NVIDIA DLSS" }, { 2, "AMD FSR" } }, "Which upscaler runs the "
        "modes below. Automatic: DLSS where it runs, else FSR. DLSS needs an NVIDIA RTX card; FSR runs on any card. Path "
        "Tracing works with both."));
    if (c.is("state_dlss_available", "no") && chosen != 2) rows.push_back(state(f(tr("DLSS is unavailable: %s."), c.str("state_dlss_why", "?").c_str())));
    if (c.is("state_fsr_available", "no") && chosen != 1) rows.push_back(state(f(tr("FSR is unavailable: %s."), c.str("state_fsr_why", "?").c_str())));
    rows.push_back(row(Kind::Modes, "dlss", u.fsr ? "AMD FSR / Native AA" : "NVIDIA DLSS / DLAA",
        f(tr("%s smooths edges at the Render Scale resolution, with no upscaling. Quality, Balanced and Performance draw the world smaller and upscale it for more FPS. Menus and names stay sharp."), tr(u.dlaa))
        + (c.vr ? "" : std::string(" ") + tr("Path Tracing needs upscaling: while it is on there is no Off, and choosing it with upscaling off sets Quality.")))
        .off(u.blocked).dlaa(u.dlaa).first(c.pt && !c.vr ? 1 : 0).vr_why("In VR: VR DLSS, on the VR tab"));
    if (c.pt && !c.vr) rows.push_back(state("DLSS or FSR is required for Path Tracing."));
    double mode;
    const std::string *drawn = c.get("state_dlss_mode");
    if (!c.vr && c.str("state_fallback", "") != "" && c.num("dlss") >= 2 && !(drawn && tonumber(*drawn, mode) && mode == c.num("dlss")))
        rows.push_back(state(f(tr("Using %s instead: the world could not be drawn at this mode's size (%s)."),
            tr(u.dlaa), c.get("state_fallback")->c_str())));
    rows.push_back(state(s == "on" ? "Active."
        : s == "making" ? "Starting (a few seconds the first time)." : s == "stalled"
        ? "Paused: its last frame was refused; the plain picture until it recovers." : s == "failed"
        ? f(tr("Failed (code %s)."), c.str("state_dlss_code", "?").c_str()) : ""));
    if (s == "failed") {
        const char *key = c.vr ? "vr_dlss" : "dlss";
        const std::string value = tostring(c.num(key));
        rows.push_back(button(u.fsr ? "Retry FSR" : "Retry DLSS", "", [key, value](const Set &set, const Send &) { set(key, value); }));
    }
    rows.push_back(toggle("dlss_effects", "Reduce Particle Ghosting", "The upscaler is told where spells, glows and particles changed "
        "the picture this frame, so they don't smear or leave trails.").why(u.fsr ? "" : "Not used by Ray Reconstruction"));
    const std::string fg = c.str("state_framegen", "off");
    const bool fsr_fg = c.is("state_framegen_by", "fsr");
    rows.push_back(choice("framegen", "Frame Generation", { { 0, "Off" }, { 1, "2x" }, { 2, "3x" }, { 3, "4x" } }, "2, 3 or 4 times as "
        "many frames reach the screen, made between the game's own (Max FPS counts the frames shown). Menus and names stay "
        "sharp. NVIDIA's needs an RTX 40 card or newer (3x and 4x: RTX 50), with NVIDIA Reflex on while it runs; AMD's "
        "FSR runs on any card, at 2x. Without G-Sync the frames shown follow the screen's refresh, so the game is held "
        "at the refresh divided by 2, 3 or 4 (82.5 FPS at 2x on a 165 Hz screen), even with Max FPS at Unlimited.").off(c.is("state_framegen_available", "no")).vr_why("Not in VR: use Spacewarp (the VR tab)"));
    rows.push_back(choice("framegen_by", "Frame Generator", { { 0, "Automatic" }, { 1, "NVIDIA DLSS" }, { 2, "AMD FSR" } },"Who makes the frames. Automatic: NVIDIA's where it runs, else AMD's.")
        .indent(1).vr_why("Not in VR: use Spacewarp (the VR tab)"));
    if (!c.vr) {
        rows.push_back(state(c.is("state_framegen_available", "no") ? f(tr("Frame Generation is unavailable: %s."), c.str("state_framegen_why", "?").c_str()) : ""));
        const double most = c.num("state_framegen_most"), asked = c.num("framegen");
        std::string line;
        if (c.on("framegen")) {
            if (fg == "on") line = f(tr(fsr_fg ? "Active (%sx, AMD FSR)." : "Active (%sx)."), tostring(c.num("state_framegen_made", 1) + 1).c_str())
                + (most > 0 && asked > most ? (fsr_fg ? std::string(tr(" AMD's makes 2x.")) : f(tr(" This card makes %sx at most."), tostring(most + 1).c_str())) : "")
                + (c.is("state_framegen_vrr", "0") ? std::string(tr(" No G-Sync on this screen: the frames follow its refresh.")) : "");
            else if (fg == "making") line = "Starting (a few seconds the first time).";
            else if (fg == "waiting") line = "Paused: no generated frame this frame (outside the game world, a diagnostic view, or the picture is changing).";
            else if (fg == "failed") line = f(tr("Failed (code %s); showing the game's own frames."), c.str("state_framegen_code", "?").c_str());
        }
        rows.push_back(state(line));
    }
    return rows;
}

std::vector<Row> sun(const C &c) {
    const bool on = c.on("sun"), own = c.on("sun") && c.on("sun_own");
    const bool maps = c.maps();
    const std::string s = c.str("state_sun", "off");
    const double over = c.num("state_sun_overflow");
    return {
        state(s == "on" ? f(tr(maps ? "Active, from shadow maps: %s objects near you cast shadows (%s shapes built)."
                                    : "Active: %s objects near you cast shadows (%s shapes built)."),
                c.str("state_sun_casters", "?").c_str(), c.str("state_sun_shapes", "?").c_str())
            : s == "waiting" ? f(tr("Paused this moment: %s."), c.str("state_sun_why", "").c_str())
            : s == "stopped" ? f(tr("Shadow rendering stopped: %s."), c.str("state_sun_why", "").c_str())
            : s == "unavailable" ? f(tr("Unavailable in the helper (code %s)."), c.str("state_sun_code", "?").c_str())
            : s == "starting" ? "Starting." : ""),
        state(s == "on" ? f(tr("Of them %s trees, plants and fences%s."), c.str("state_sun_cutouts", "?").c_str(),
            over > 0 ? f(tr(", %lld farther ones left out (the limit)"), (long long)over).c_str() : "") : ""),
        toggle("sun_own", "Enhanced Sun & Moon Lighting", "XIris lights the scenery from the sun or moon's real direction, "
            "and shadows determine where that light reaches. Off: the game's sunlight with XIris shadows. Most lighting tabs "
            "need it.").indent(1).off(!on),
        state(c.is("state_sun_own", "unavailable") ? "Unavailable (the game's sunlight meanwhile; xiris.log says why)." : ""),
        // (with our own light on, Shadow Darkness sets the shade: the renderer holds the strength at 100 %)
        slider("sun_strength", "Shadow Strength", 0, 100, PCT, 100, "How much of the game's sunlight a shadow takes away. "
            "100%: all of it. With Enhanced Sun & Moon Lighting on, Shadow Darkness (Shadows tab) sets the shade.")
            .indent(2).off(!on || c.on("sun_own")),
        choice("sun_rock", "Terrain Shading", { { 0, "Smooth" }, { 1, "Flat" } },
            "Low-poly rock and ground. Smooth keeps the game's rounded light where a face turns toward the light and fades "
            "it over a few degrees where it turns away. Flat: an exact shadow line, but every face shows, like a cut gem.")
            .indent(2).off(!own),
        slider("rock_soft", "Terrain Shadow Smoothing", 0, 100, PCT, 100, "Where a rock turns from the light, Smooth cuts "
            "the light face by face. Higher: the cut follows the rock's rounded shape, a soft fade across its faces.")
            .indent(3).off(!own || c.num("sun_rock") != 0),
        slider("sun_tilt", "Sun & Moon Path Tilt", 0, 45, "%.0f degrees", 1, "The sun and moon cross the sky a little to "
            "the south: south walls lit, north walls in shade, shadows lean. 0: straight overhead, as in the game.")
            .indent(1).off(!own),
        slider("night", "Night Darkness", 0, 100, PCT, 100, "Outdoors, nights get darker from dusk and lighter again by "
            "morning, while lamps keep their light. 0%: the game's nights.").indent(1).off(!own),
        toggle("sun_soft", "Soft Shadows", "A shadow's edge is sharp near what casts it and softer the farther away it "
            "is, as with real sunlight. Off: hard edges.").indent(1).off(!own),
        slider("sun_size", "Sun & Moon Size", 0.1, 2, "%.2f degrees", 1, "How wide the sun and moon are in the sky, which "
            "sets how soft shadow edges get. 0.53 is the real size.").indent(2).off(!own || !c.on("sun_soft")),
        toggle("sun_horizon", "Smooth Sunrise & Sunset", "Sunlight fades out as the sun sets and moonlight fades in as the "
            "moon rises, instead of switching at once at 06:00 and 18:00.").indent(1).off(!own),
        slider("sun_horizon_height", "Sunrise & Sunset Fade Angle", 2, 30, "%.0f degrees", 1, "How high above the horizon "
            "the fade starts. Higher: a longer, gentler dawn and dusk.").indent(2).off(!own || !c.on("sun_horizon")),
        slider("material_maps", "Material Maps", 0, 125, PCT, 100, "Surface detail from a material pack (none is included): "
            "stone, sand and wood catch the sun, moon and ray-traced lamps in their grain; with reflections, "
            "smooth spots reflect more than rough ones. Needs the pack in the \"materials\" folder beside XIris. 0%: off.")
            .indent(1).off(!own),
        state(c.num("material_maps") > 0 && c.has("state_materials") && !c.is("state_materials", "off")
            ? f(tr("Material maps: %s."), c.get("state_materials")->c_str()) : ""),
    };
}

// What XIris takes the zone's light to be (look_helper's state_zone_*): the game's own marker, or judged by the light
// where the marker was not found, and how far a weather blend between sunlight and a cave's light has come.
std::string zone_line(const C &c) {
    if (!c.on("sun") || !c.on("sun_own") || !c.has("state_zone_kind")) return "";
    const std::string kind = c.str("state_zone_kind", ""), done = c.str("state_zone_change", "0");
    const bool game = c.is("state_zone_by", "game");
    if (kind == "to_cave") return f(tr("This zone: the weather is turning sunlight into cave light, %s%% done."), done.c_str());
    if (kind == "to_outdoors") return f(tr("This zone: the weather is turning cave light into sunlight, %s%% done."), done.c_str());
    if (kind == "open_fixed") return "This zone: Al'Taieu. The game marks its light as fixed, but it lies under an open sky: its light "
                                     "is traced as a sun held in place, as before.";
    if (kind == "cave") return game ? "This zone: a cave (the game's own marker). All of it counts as covered."
                                    : "This zone: a cave (judged by its light; the game's marker was not found).";
    return game ? "This zone: outdoors, under the sun and moon (the game's own marker)."
                : "This zone: outdoors (judged by its light; the game's marker was not found).";
}

std::vector<Row> bounce(const C &c) {
    const bool b = !c.on("sun_bounce");
    const char *probes = "With path tracing: changes only the light after the last traced bounce (Light Bounces, Quality tab).";
    const std::string s = c.str("state_bounce", "off");
    return {
        toggle("sun_bounce", "Global Illumination (GI)", "Light bounces off what it lands on and lights what is around it: a "
            "sunlit wall brightens the shade opposite, light comes in through doorways, and the open sky lights only what "
            "can see it. It replaces the game's flat light."),
        state(c.on("sun_bounce") && s != "on" && s != "off" ? f(tr("GI: %s."), s.c_str()) : ""),
        slider("bounce_strength", "GI Intensity", 0, 300, PCT, 100, "How bright the bounced light is. 100%: as measured.").indent(1).off(b),
        slider("bounce_sky", "Skylight Intensity", 0, 300, PCT, 100, "The light of the open sky, only where the sky can be "
            "seen. 100% makes open ground about as bright as the game draws it.").indent(1).off(b),
        slider("bounce_back", "Secondary Bounces", 0, 100, PCT, 100, "How much light carries on after its first bounce. 0%: "
            "one bounce only, darker rooms and deep shade.").indent(1).off(b).part(probes),
        slider("bounce_colour", "Color Bleeding", 0, 100, PCT, 100, "How much bounced light takes the color of what it "
            "bounced off (red brick gives reddish light). 0%: plain grey light.").indent(1).off(b),
        slider("bounce_lamp_strength", "Lamp GI Intensity", 0, 300, PCT, 100, "How strongly lamps near you "
            "light the walls and floors the light probes see, so their light spreads into covered streets and corners (the "
            "nearest 32, or up to 512 with All Lamps in View). 100%: the game's own strength. 0%: none.").indent(1).off(b)
            .part("With path tracing: lamps are traced at Lamp Intensity; this changes only their light on trees and "
                  "plants, after the last traced bounce (Light Bounces, Quality tab) and in reflections."),
        state(c.on("sun_bounce") && c.num("bounce_lamp_strength") > 0 && s == "on"
            ? f(tr("%lld lamps near you light the probes."), (long long)c.num("state_bounce_lamps")) : ""),
        slider("min_light", "Minimum Brightness", 0, 300, PCT, 100, "If nights, caves or dungeons are too dark: no place gets "
            "less light from all around than this share of the zone's ambient light, before AO. Sunlight and lamps are not "
            "touched. 0%: XIris's light alone.").indent(1).off(b),
        // (any card: without GI it sets how much of the game's light cave zones keep)
        slider("cave_light", "Cave Brightness", 0, 200, PCT, 100, "How bright caves are: the game's "
            "own light there, spread by GI. Zones the game marks as caves (Fei'Yin, Gusgen Mines) count as covered throughout; "
            "when the weather changes such a zone's light (Sealion's Den), it glides between the two. Outdoor zones are lit as "
            "before. Without GI: how much of the game's light cave zones keep. 100%: as the game gives it.").indent(1).off(!c.on("sun") || !c.on("sun_own"))
            .any_card(),
        state(zone_line(c)),
        slider("glow_light", "Avatar & Monster Glow", 0, 100, PCT, 100, "Avatars, some trusts and some monsters glow in the "
            "game, which keeps them bright at night and in shade. How much of that glow they keep under XIris's light. 0%: lit "
            "like everything else. Players and other characters are not affected."),
    };
}

std::vector<Row> shade(const C &c) {
    const bool ao = !c.on("ao");
    return {
        slider("sun_darkness", "Shadow Darkness", -100, 100, "%+.0f%%", 100, "How dark the shade is on ground, rock, "
            "buildings and plants: cast shadows and faces turned from the light. Above 0% darker, below lighter."),
        slider("sun_characters_shade", "Character Shadow Darkness", 0, 100, "%.0f%% darker", 100, "How dark players, NPCs and "
            "monsters are where the sun doesn't reach them. The game keeps them about twice as bright as the ground "
            "there; about 50% matches the ground.").why("Path Tracing lights characters itself"),
        slider("paint_shade", "Baked Shading", 0, 100, PCT, 100, "How much of the shade the game painted into the "
            "scenery's corners stays under XIris's light, which shades corners itself. Lower takes that shade out and "
            "keeps the color."),
        heading("Ambient Occlusion"),
        toggle("ao", "Ambient Occlusion (AO)", "Spots with little open space around them (where a wall meets the floor, under "
            "a ledge, at your feet; on characters under hats and arms) get less of the soft light from all around. Sunlight "
            "and lamp light are not touched; plants and fences don't count.").rays(),
        slider("ao_strength", "AO Intensity", 0, 100, PCT, 100, "How much of that light a fully closed-in spot loses.")
            .indent(1).off(ao).rays(),
        slider("ao_radius", "AO Radius", 0.25, 4, "%.2f units", 1, "How far away something still counts as closing a spot "
            "in. Small: thin lines in creases. Large: wide, soft shading.").indent(1).off(ao).rays(),
    };
}

std::vector<Row> lamps(const C &c) {
    const bool off = !c.on("lamps_own"), fx_off = off || !c.on("effect_light");
    return {
        toggle("lamps_own", "Ray-Traced Lamps", "Lamps are all the lights the game places in the scenery: lanterns, lamp posts, "
            "torches and the like. XIris works out each lamp's light at every point of the ground, walls and buildings, and "
            "a ray decides whether the lamp reaches it: lamp shadows, and light that fades out smoothly. Off: the game's "
            "lamp light, which shines through walls."),
        toggle("lamps_body", "Lanterns Glow From Within", "A lantern's glass glows evenly with its own lamp's light, like a "
            "bulb, whichever way it faces. Its bracket and everything around it keep ordinary light.").indent(1).off(off),
        toggle("lamps_crystals", "Crystals Give Light", "Glowing crystals light what is around them in their own colour, from "
            "inside the crystal: the scenery's where the game gives them no light, Home Points, Waypoints, Ethereal "
            "Ingresses and Veridical Confluxes. Off: they only glow, and a light the game hangs by a crystal stays where "
            "the game has it.").indent(1).off(off),
        toggle("lamps_windows", "Window Lights", "Lit windows give light, every window of a kind the game gives a light. "
            "Off: they only glow, and a light the game hangs by a window stays where the game has it.").indent(1).off(off),
        toggle("lamps_plants", "Glowing Plant Lights", "Glowing plants and mushrooms (Crawlers' Nest, Carpenters' Landing) "
            "give light, every one of a kind the game gives a light. Off: they only glow, and a light the game hangs by one "
            "stays where the game has it.").indent(1).off(off),
        toggle("lamps_all", "All Lamps in View", "Every lamp whose light comes within 300 units of you is lit (up "
            "to 512), so a lamp far down a street already shines. Off: only the nearest 32.").indent(1).off(off),
        slider("lamp_strength", "Lamp Intensity", 0, 300, PCT, 100, "100%: the game's own strength.").indent(1).off(off),
        slider("lamp_reach", "Lamp Range", 100, 400, PCT, 100, "How far a lamp's light carries. 100% fades out where "
            "the game stops it; higher lets it thin out farther away, as real light does.").indent(1).off(off),
        slider("lamp_size", "Lamp Size", 0, 1, "%.2f units", 1, "How wide a lamp is, which sets how soft its "
            "shadows are. 0: a point of light, hard edges.").indent(1).off(off),
        slider("lamps_far", "Lamp Draw Distance", 100, 500, PCT, 100, "How far away the game keeps showing a lamp's "
            "flame, glow and crystal, and the glass they hang in (Port Jeuno's wall lanterns go out at about 25 units, "
            "the room in plain sight). 100%: the game's distances.").any_card(),
        // Effect Lighting: its switch here, the rest in its own window (the "effect_lights" layout; panel.cpp's effects_window).
        toggle("effect_light", "Effect Lighting", "Spells, abilities, weapon skills, monster moves, pets, items, crafting, "
            "glowing weapons and job emotes light what is around them, with shadows, while they show.").indent(1).off(off),
        button("Customize Effect Lighting", "Each kind's strength, whose effects give light, how far it carries and how many "
            "at once, in a window of its own.", [](const Set &set, const Send &) { set("effect_window", "1"); })
            .indent(1).off(off || !c.on("effect_light")),
        slider("spell_light", "Spells", 0, 300, PCT, 100, "Spells, with the circle under the caster.").off(fx_off),
        slider("ability_light", "Job Abilities", 0, 300, PCT, 100, "Job abilities, Dancer's and Rune Fencer's included.")
            .off(fx_off),
        slider("skill_light", "Weapon Skills", 0, 300, PCT, 100, "Weapon skills.").off(fx_off),
        slider("monster_light", "Monster Moves", 0, 300, PCT, 100, "Monsters' own moves.").off(fx_off),
        slider("pet_light", "Pets, Summons & Trusts", 0, 300, PCT, 100, "Pets' and avatars' moves, and pets, avatars and "
            "trusts arriving.").off(fx_off),
        slider("item_light", "Items", 0, 300, PCT, 100, "Items used that show an effect.").off(fx_off),
        slider("craft_light", "Crafting", 0, 300, PCT, 100, "A synthesis, whatever comes of it: a success, a high quality "
            "item or a break.").off(fx_off),
        slider("weapon_light", "Weapon Glows", 0, 300, PCT, 100, "The glow of a Relic, Mythic or Empyrean weapon lights what "
            "is around its wielder, in the glow's own color, each character's its own.").off(fx_off),
        slider("emote_light", "Job Emotes", 0, 300, PCT, 100, "The aura of a job emote (/jobemote) lights what is around "
            "the character, in the aura's own color, each character's its own.").off(fx_off),
        toggle("effect_mine", "Your Effects", "What you use.").off(fx_off),
        toggle("effect_players", "Other Players' Effects", "What other players use.").off(fx_off),
        toggle("effect_others", "Monsters' & NPCs' Effects", "What monsters and NPCs use, on you or anyone.").off(fx_off),
        slider("spell_reach", "Effect Light Range", 3, 15, "%.1f units", 1, "How far an effect's light carries.").off(fx_off),
        choice("spell_most", "Most Effect Lights", { { 64, "64" }, { 128, "128" }, { 256, "256" }, { 512, "512" } },
            "The most effect lights at once; past it the farthest from the camera go dark first. Lower it if big fights slow "
            "your card down.").off(fx_off),
        slider("halos", "Light Halos", 0, 100, PCT, 100, "A soft glow in the air around each lamp, stronger in ground "
            "mist.").indent(1).off(off),
    };
}

std::vector<Row> traced(const C &c) {
    const bool off = !c.on("traced"), shine = c.num("traced_shine") > 0;
    // (reflections run with ray tracing too, there on bounce light and our own lamps: look_helper.inl's look_rt_mirrors)
    const bool rays = c.mode == 2, mirrors_off = rays ? !(c.on("sun_bounce") && c.on("lamps_own")) : off;
    const Upscaler u = upscaler_of(c);
    return {
        choice("traced_bounces", "Light Bounces", { { 1, "1 (Least Grain)" }, { 2, "2 Bounces" }, { 3, "3 Bounces" } },
            "How many bounces are traced ray by ray before the light probes take over. More: finer bounced light, more "
            "grain and cost. Leaves, grass and fences use the probes alone, so they stay steady as you move.")
            .indent(1).off(off),
        slider("traced_bodies", "Character Brightness", 50, 300, PCT, 100, "How bright characters are under path "
            "tracing, the sun and moon on them included. 100%: as bright as without path tracing.").indent(1).off(off),
        choice("traced_lamps", "Lamp Sampling", { { 0, "Every Lamp in Range" }, { 1, "1 per Pixel" },
            { 2, "2 per Pixel" } }, "Per pixel: each pixel traces one or two lamps, picked by how much light they would "
            "give, so the cost hardly grows with the number of lamps.").indent(1).off(off),
        choice("traced_preset", "Ray Reconstruction Model", { { 0, "NVIDIA Default" }, { 1, "Preset D" }, { 2, "Preset E" },
            { 3, "Preset F" } }, "Which NVIDIA Ray Reconstruction model removes the grain (DLSS only). A change takes a moment.")
            .indent(1).off(off || u.fsr),
        toggle("traced_regen", "AMD Ray Regeneration", "With FSR: AMD's own grain remover in place of XIris's, on Radeon "
            "RX 9000 cards and newer (Windows 11). Not yet tested on such a card.").indent(1).off(off || !u.fsr),
        state(c.on("traced") && u.fsr && c.on("traced_regen") && c.is("state_regen", "unavailable")
            ? "AMD Ray Regeneration does not run here: XIris's grain filter instead." : ""),
        slider("traced_shine", "Reflection Strength", 0, 100, PCT, 100, "The scenery and characters reflect what is around "
            "them. 0%: matte, as the game draws it. With Ray Tracing it needs Global Illumination and Ray-Traced Lamps "
            "(Light tab).").indent(1).off(mirrors_off),
        slider("traced_rough", "Surface Roughness", 5, 100, PCT, 100, "How blurred reflections are: 5% a mirror, 100% matte.")
            .indent(2).off(mirrors_off || !shine),
        toggle("traced_surfaces", "Reflections by Surface", "Each surface reflects by its material: stone, metal, ice and "
            "ceramic the most (metal in its own color), wood and snow less, leaves a soft sheen, sand, soil, cloth and paper "
            "hardly; surfaces without a known material not at all. Floors take the full strength, walls a quarter. Off: "
            "every surface alike.").indent(2).off(mirrors_off || !shine),
        slider("traced_water", "Water Reflections", 0, 100, PCT, 100, "Water reflects the sky, the shore and buildings, more "
            "the flatter you look across it. Not on all water yet: Water (Trial), on the Experimental tab, reaches more of it. "
            "With Ray Tracing it needs Global Illumination and Ray-Traced Lamps (Light tab).").indent(1).off(mirrors_off),
        toggle("traced_screen", "Detailed Characters in Reflections", "Reflections show characters with their own textures "
            "and gear, and lantern flares and spell glows. Off: a character as a figure in one color.")
            .indent(2).off(mirrors_off || (!shine && c.num("traced_water") == 0)),
    };
}

// The air (shafts, mist, streaks) is the helper's sun pass: it needs the sun's switch, not our own light. Lamp glow cards
// are hidden only beside our own lamps (lamp_halo_card), which need our own light. The rest is any card's.
// The Experimental tab: trials, off at first, beside what they would replace.
// A's fork: its own tab ("My Lights", /xiris mylights): the lights and touches added in A's fork, apart from upstream's
// tabs. Rows as before; `off` as the Lamps tab's (they are lamps as XIris draws them, but for the sky and the shadows').
std::vector<Row> mine(const C &c) {
    const bool off = !c.on("lamps_own");
    return {
        // A's fork: a light of your own, following the character (effect_lights.inl's personal_light_slot)
        heading("Your Own Light"),
        toggle("personal", "Personal Light", "A small lamp that follows your character and lights what is around you, with "
            "shadows, like a lantern you carry. Off at first.").indent(1).off(off),
        slider("personal_strength", "Personal Light Intensity", 0, 300, PCT, 100, "How bright it is. 100%: about as bright as "
            "a spell's light up close.").indent(2).off(off || !c.on("personal")),
        slider("personal_reach", "Personal Light Range", 2, 15, "%.1f units", 1, "How far its light carries.")
            .indent(2).off(off || !c.on("personal")),
        slider("personal_height", "Personal Light Height", 0.5, 4, "%.2f units", 1, "How far above your feet it hangs. About "
            "3: just over your head, like a lantern held high; lower: at the chest or the hand.")
            .indent(2).off(off || !c.on("personal")),
        choice("personal_colour", "Personal Light Colour", { { 0, "Lantern" }, { 1, "Candle" }, { 2, "Soft White" },
            { 3, "Moonlight" }, { 4, "Crystal" }, { 5, "Rose" } }, "The colour of its light.")
            .indent(2).off(off || !c.on("personal")),
        choice("personal_when", "Personal Light Shows", { { 0, "Always" }, { 1, "At Night & in Dark Zones" }, { 2, "At Night Only" } },
            "When it is lit. It fades in and out with dusk and dawn. Dark zones: dungeons, caves and indoor zones, wherever "
            "the game draws no sky.").indent(2).off(off || !c.on("personal")),
        slider("personal_flicker", "Personal Light Flicker", 0, 100, PCT, 100, "How much it wavers, as a candle flame does. "
            "0%: steady.").indent(2).off(off || !c.on("personal")),
        toggle("named", "Named Lights", "Lights on things named in xiris\\named-lights.txt beside XIris: portals, avatars, "
            "monsters. Edit that list to add your own (a name, a colour, intensity, range, height); XIris reads it again "
            "within a few seconds.").indent(1).off(off),
        toggle("target", "Target Light", "A small light at the feet of whatever you target, lighting the ground around it. "
            "It goes when you have no target. Off at first.").indent(1).off(off),
        slider("target_strength", "Target Light Intensity", 0, 300, PCT, 100, "How bright it is.")
            .indent(2).off(off || !c.on("target")),
        slider("target_reach", "Target Light Range", 2, 15, "%.1f units", 1, "How far its light carries.")
            .indent(2).off(off || !c.on("target")),
        slider("target_height", "Target Light Height", 0, 3, "%.2f units", 1, "How far above the target's feet it sits.")
            .indent(2).off(off || !c.on("target")),
        choice("target_colour", "Target Light Colour", { { 0, "Lantern" }, { 1, "Candle" }, { 2, "Soft White" },
            { 3, "Moonlight" }, { 4, "Crystal" }, { 5, "Rose" } }, "The colour of its light.")
            .indent(2).off(off || !c.on("target")),
        slider("target_glide_speed", "Target Light Glide Speed", 10, 100, PCT, 250, "How quickly it glides to a new target. "
            "100%: almost at once.").indent(2).off(off || !c.on("target") || !c.on("target_glide")),
        choice("target_glide", "Target Light Moves", { { 0, "Fade Across" }, { 1, "Glide Across" } }, "To a new target: fade "
            "out and in again there, or glide over to it.").indent(2).off(off || !c.on("target")),
        slider("spell_fade", "Spell Light Fade", 0, 5, "%.2f s", 1, "How long a spell's light takes to fade once its effect "
            "is gone. 0: it stops with the effect.").indent(2).off(off || !c.on("effect_light")),   // (A's fork)
        slider("cast_light", "Casting Glow", 0, 300, PCT, 100, "A soft glow at whoever is casting, in the colour of the "
            "magic's type: white, black, summoning, ninjutsu, songs, blue, geomancy, trusts. Needs the Windower add-on. 0%: none.")
            .indent(1).off(off),   // (A's fork)
        slider("cast_reach", "Casting Glow Range", 2, 10, "%.1f units", 1, "How far a casting glow carries.")
            .indent(2).off(off || c.num("cast_light") == 0),
        toggle("cast_self", "Casting Glow: You", "Your own casting.").indent(2).off(off || c.num("cast_light") == 0),
        toggle("cast_party", "Casting Glow: Party", "Your party's and alliance's casting.").indent(2).off(off || c.num("cast_light") == 0),
        toggle("cast_others", "Casting Glow: Other Players", "Other players' casting.").indent(2).off(off || c.num("cast_light") == 0),
        toggle("cast_mobs_ours", "Casting Glow: Your Monsters", "Monsters your party has claimed, or your target.")
            .indent(2).off(off || c.num("cast_light") == 0),
        toggle("cast_mobs_others", "Casting Glow: Other Monsters", "Unclaimed monsters and those others fight.")
            .indent(2).off(off || c.num("cast_light") == 0),
        toggle("seasons", "Seasons", "The sun's and moon's paths follow the Vana'diel year (a year is 360 Vana'diel "
            "days, about two weeks of ours): the noon sun straight overhead at midsummer (6/21), leaning farthest south at "
            "midwinter (12/21), the moon the other way. Replaces Sun & Moon Path Tilt while on.").indent(1),   // (A's fork)
        slider("season_tilt", "Midwinter Tilt", 0, 45, "%.0f degrees", 1, "How far the sun leans south at midwinter (the moon at "
            "midsummer).").indent(2).off(!c.on("seasons")),
        slider("moon_phase", "Moon Phases", 0, 100, PCT, 100, "How much dimmer the moonlight is at the new moon than at the full. "
            "Needs the Windower add-on. 0%: the same every night.").indent(1),
        slider("small_soft", "Small Shadow Softness", 0, 100, PCT, 200, "Softens the edges of the sun's and moon's shadows cast "
            "by characters, grass and small plants, which stand so close to the ground that the sun's size alone leaves them "
            "almost sharp. 100%: edges half a unit wide, whatever the sun's size. Lamps' shadows keep their lamp's own softness. "
            "0%: as the sun's size makes them.").indent(2).off(!c.on("sun_soft")),   // (A's fork)
        // Toward the camera: each light moved from where it is along the ground toward the camera (or away, below 0), at
        // the same height, so it lights the side of its character you see.
        choice("personal_place", "Personal Light Offset From", { { 0, "Camera" }, { 1, "Facing" } }, "What the offset below "
            "is measured from: toward the camera, or in front of your character the way you face (it swings round a "
            "moment after you turn). Facing needs the Windower add-on of this build.").indent(2).off(off || !c.on("personal")),
        slider("personal_toward", "Personal Light Offset", -4, 4, "%.2f units", 1, "Moves the light along the ground at the "
            "same height: toward the camera, or in front of you with Facing. Below 0: away from the camera, or behind you. "
            "0: over your character.").indent(2).off(off || !c.on("personal")),
        choice("target_place", "Target Light Offset From", { { 0, "Camera" }, { 1, "Facing" } }, "What the offset below is "
            "measured from: toward the camera, or in front of your target the way it faces.").indent(2).off(off || !c.on("target")),
        slider("target_toward", "Target Light Offset", -4, 4, "%.2f units", 1, "Moves the light along the ground at the same "
            "height: toward the camera, or in front of your target with Facing. Below 0: away, or behind. 0: at its feet.")
            .indent(2).off(off || !c.on("target")),
        toggle("target2", "Target Body Light", "A second light at your target, apart from the one at its feet, to light its "
            "body: its own height, strength and place. It comes and goes, glides and takes its colour with the Target Light.")
            .indent(1).off(off || !c.on("target")),
        slider("target2_strength", "Body Light Intensity", 0, 300, PCT, 100, "How bright it is.")
            .indent(2).off(off || !c.on("target") || !c.on("target2")),
        slider("target2_reach", "Body Light Range", 2, 15, "%.1f units", 1, "How far its light carries.")
            .indent(2).off(off || !c.on("target") || !c.on("target2")),
        slider("target2_height", "Body Light Height", 0, 4, "%.2f units", 1, "How far above the target's feet it sits.")
            .indent(2).off(off || !c.on("target") || !c.on("target2")),
        choice("target2_place", "Body Light Offset From", { { 0, "Camera" }, { 1, "Facing" } }, "What the offset below is "
            "measured from: toward the camera, or in front of your target the way it faces.")
            .indent(2).off(off || !c.on("target") || !c.on("target2")),
        slider("target2_toward", "Body Light Offset", -4, 4, "%.2f units", 1, "Moves it along the ground at its height: toward "
            "the camera, or in front of your target with Facing. Below 0: away, or behind.")
            .indent(2).off(off || !c.on("target") || !c.on("target2")),
        slider("cast_toward", "Casting Glow Toward Camera", -4, 4, "%.2f units", 1, "Moves each casting glow toward the camera "
            "(or away, below 0), at the same height, so it lights the caster's side you see. 0: at the caster.")
            .indent(2).off(off || c.num("cast_light") == 0),
    };
}

std::vector<Row> experimental(const C &c) {
    const bool nr_no = c.is("state_dlss5_available", "no"), nr_off = nr_no || !c.on("dlss5");   // DLSS 5 cannot run here; its dials greyed
    const bool nr_mix_off = nr_off || !c.on("dlss5_mix");   // XIris's own mixing off: its tools greyed (they do nothing)
    return {
        toggle("lamps_flames", "Flame-First Lamps (Trial)", "Not finished. Every fire, torch, candle and lamp gives light at "
            "its flame, where the game draws it, in the colour the game gives its kind, coming on and going off with the "
            "game's own lamps. A lamp the game lights keeps that light; a very strong one is held to the size of its "
            "painted glow. Needs Ray-Traced Lamps (Light tab). Off: lamp light as before.").off(!c.on("lamps_own")).rays(),
        toggle("water", "Water (Trial)", "Not finished. Wherever the game marks water (where characters wade and splash), the "
            "water the game paints on the ground under it stays at any Baked Shading, and with Ray Tracing or Path Tracing, "
            "Water Reflections lie on all of it, the open sea included, with the sky as the game draws it. Off: water as before.").rays(),
        // DLSS 5: any lighting, any upscaler; NVIDIA's file for it is the player's own to add (look_helper.inl's dlss5_why).
        toggle("dlss5", "DLSS 5 (Trial)", "Not finished. NVIDIA's DLSS 5 redoes the light and surfaces of the finished picture, "
            "after upscaling and before Frame Generation. Menus and names are not touched. It needs an NVIDIA RTX 50 card "
            "and NVIDIA's own file, nvngx_dlssnr.dll, which XIris does not include: put it in the xiris folder, beside "
            "nvngx_dlss.dll, and restart the game. It costs frame rate and about 1 GB of video memory.")
            .off(nr_no).vr_why("Not in VR").any_card(),
        state(nr_no ? f(tr("DLSS 5 is unavailable: %s."), c.str("state_dlss5_why", "?").c_str())
            : !c.on("dlss5") ? "" : c.is("state_dlss5", "on") ? "Active." : c.is("state_dlss5", "making") ? "Starting (a few seconds the first time)."
            : c.is("state_dlss5", "stalled") ? "Paused: its last frame was refused; the plain picture until it recovers." : ""),
        choice("dlss5_preset", "DLSS 5 Preset", { { 5, "Full" }, { 4, "NVIDIA's Own" }, { 1, "Faithful" }, { 2, "Balanced" }, { 3, "Strong" } }, "The first two are DLSS 5's picture as NVIDIA's model makes it, with XIris's Mixing off. Full: Light and Color and Detail at 100%, where most DLSS 5 tools start them. NVIDIA's Own: 30% and 70%, where NVIDIA's own renderer starts them, a subtler change. The other three turn XIris's Mixing on and set Light and Color, Detail and Keep XIris's Lighting together. Faithful: XIris's own light and colors stay, and DLSS 5 adds detail only. Balanced: a little of its own light. Strong: its own light and color. Custom: one of these changed since.")
            .none("Custom").off(nr_off).vr_why("Not in VR").any_card(),
        choice("dlss5_model", "DLSS 5 Model", { { 0, "NVIDIA's Default" }, { 1, "Model A" }, { 2, "Model B" }, { 3, "Model C" }, { 4, "Model D" } }, "Which of NVIDIA's models redoes the picture. NVIDIA's Default: the one NVIDIA's file picks, so a newer file brings its newer model. The file of October 2026 holds A (the first: a stronger change, about twice the cost) and B (its default). A letter the file does not hold gives its default. A change takes a moment.")
            .off(nr_off).vr_why("Not in VR").any_card(),
        choice("dlss5_size", "DLSS 5 Quality", { { 0, "Full" }, { 1, "High" }, { 2, "Balanced" }, { 3, "Performance" } }, "The size DLSS 5 works at: the whole picture, or 75%, 67% or 50% of it each way. Smaller is faster, and the detail it adds is softer. XIris's own picture stays sharp.")
            .off(nr_off).vr_why("Not in VR").any_card(),
        choice("dlss5_look", "DLSS 5 Look", { { 0, "Default" }, { 1, "Natural" }, { 2, "Cinematic" } }, "NVIDIA's three looks. Which one "
            "suits a place differs: try them.").off(nr_off).vr_why("Not in VR").any_card(),
        choice("dlss5_passes", "DLSS 5 Passes", { { 1, "1 Pass" }, { 2, "2 Passes" }, { 3, "3 Passes" }, { 4, "4 Passes" } }, "How many times NVIDIA's model runs, each time on the picture it just made. One is the usual advice: more makes a stronger change, tends to darken the picture and unsettle faces, and each pass costs the whole frame time and about 1 GB of video memory again. A change takes a moment.")
            .off(nr_off).vr_why("Not in VR").any_card(),
        slider("dlss5_amount", "DLSS 5 Amount", 0, 800, PCT, 100, "How far the picture goes from XIris's own toward DLSS 5's. "
            "0%: XIris's picture, and DLSS 5 does not run. 100%: DLSS 5's own picture, the most NVIDIA's model gives. Above "
            "100%: XIris lays DLSS 5's change on again, past its own picture, which also strengthens what DLSS 5 gets wrong.")
            .off(nr_off).vr_why("Not in VR").any_card(),
        slider("dlss5_tone", "DLSS 5 Light and Color", 0, 300, PCT, 100, "How far it may change brightness and color. 0%: the "
            "picture keeps its own. NVIDIA's own range is 0 to 100%; its model takes more, and the picture comes apart the "
            "further you go.").off(nr_off).vr_why("Not in VR").any_card(),
        slider("dlss5_detail", "DLSS 5 Detail", 0, 150, PCT, 100, "How far it may change fine shading and the detail of "
            "surfaces. NVIDIA's own range is 0 to 100%; its model takes more, and the picture comes apart the further you go.")
            .off(nr_off).vr_why("Not in VR").any_card(),
        toggle("dlss5_automask", "NVIDIA's Skin Mask", "NVIDIA's model finds faces and skin by itself, so Faces and Skin can "
            "set their detail apart. Off: skin takes DLSS 5 Detail like everything else.").off(nr_off).vr_why("Not in VR").any_card(),
        slider("dlss5_skin", "DLSS 5 Faces and Skin", 0, 400, PCT, 100, "Its added detail on skin. 0%: no added skin detail, "
            "the start, because on the game's small painted faces it roughens the skin and darkens the eyes up close. "
            "NVIDIA's own renderer starts it at 50%. Needs NVIDIA's Skin Mask.").off(nr_off || !c.on("dlss5_automask")).vr_why("Not in VR").any_card(),
        toggle("dlss5_mix", "XIris's Mixing", "Off: DLSS 5's picture goes to the screen as NVIDIA's model made it, and the "
            "settings below do nothing. On: XIris lays DLSS 5's change onto its own picture and can hold parts of it back "
            "with the settings below.").off(nr_off).vr_why("Not in VR").any_card(),
        slider("dlss5_keep", "Keep XIris's Lighting", 0, 100, PCT, 100, "How much of XIris's own light and shadow is kept where DLSS 5 would change it over wide areas: shadows it would lighten, lamp light it would dim. Its fine detail stays. 0%: DLSS 5's own light.").off(nr_mix_off).vr_why("Not in VR").any_card(),
        slider("dlss5_colors", "DLSS 5 Colors", 0, 100, PCT, 100, "How much of its color change is taken. 0%: XIris's colors, at DLSS 5's brightness.").off(nr_mix_off).vr_why("Not in VR").any_card(),
        slider("dlss5_brighten", "Max Brightening", 0, 100, PCT, 100, "How much brighter DLSS 5 may make any spot. 100%: no limit. 0%: never brighter than XIris's picture.").off(nr_mix_off).vr_why("Not in VR").any_card(),
        slider("dlss5_darken", "Max Darkening", 0, 100, PCT, 100, "How much darker DLSS 5 may make any spot. 100%: no limit. 0%: never darker than XIris's picture.").off(nr_mix_off).vr_why("Not in VR").any_card(),
        slider("dlss5_characters", "DLSS 5 on Characters", 0, 100, PCT, 100, "How much of its change characters take. 0%: characters as XIris draws them. Needs XIris's lighting on (any Lighting but Off).")
            .off(nr_mix_off || !c.on("sun")).vr_why("Not in VR").any_card(),
        slider("dlss5_effects", "DLSS 5 on Spells and Effects", 0, 100, PCT, 100, "How much of its change the game's spells, glows and particles take. Needs Reduce Particle Ghosting (Upscaling tab).")
            .off(nr_mix_off || !c.on("dlss_effects")).vr_why("Not in VR").any_card(),
        slider("dlss5_sky", "DLSS 5 on the Sky", 0, 100, PCT, 100, "How much of its change the sky takes. Lower: a calmer sky.").off(nr_mix_off).vr_why("Not in VR").any_card(),
        toggle("dlss5_lights", "Keep Bright Lights", "Flames, glows and the bright cores of spells stay as XIris draws them.").off(nr_mix_off).vr_why("Not in VR").any_card(),
        toggle("dlss5_compare", "Compare: Left Half Without DLSS 5", "A check: the left half of the picture is shown without DLSS 5. Not remembered.").off(nr_off).check().vr_why("Not in VR").any_card(),
        // HDR: any card, any lighting, and with XIris graphics off too (rows() greys none of it for those).
        toggle("hdr", "HDR (Trial)", "Not finished. Sends the picture as HDR when Windows' HDR is on for this screen (Settings > "
            "System > Display). Menus, chat and names stay at Brightness (Paper White). XIris lighting (sun, lamps, path tracing) "
            "and the game's spells, fires and glows can shine brighter, up to Peak Brightness. Off: the picture as before.").any_card(),
        state(c.is("state_hdr", "sdr screen") ? "Windows' HDR is off for this screen: the picture stays as before."
            : c.is("state_hdr", "failed") ? "This screen refused HDR: the picture stays as before." : ""),
        choice("hdr_white", "Brightness (Paper White)", { { 0, "Windows' Setting" }, { 100, "100 nits" }, { 150, "150 nits" },
            { 200, "200 nits" }, { 250, "250 nits" }, { 300, "300 nits" }, { 400, "400 nits" } }, "How bright the whole picture is: "
            "the game's whites, menus and chat. Sunlight, the sky, lamps and spells can shine brighter, up to Peak Brightness. "
            "Windows' Setting takes the SDR content brightness slider in Windows' HDR settings instead, read when the game "
            "starts or moves to another screen.").indent(1).off(!c.on("hdr")).any_card(),
        choice("hdr_peak", "Peak Brightness", { { 0, "Screen's Own" }, { 400, "400 nits" }, { 600, "600 nits" }, { 800, "800 nits" },
            { 1000, "1000 nits" }, { 1500, "1500 nits" }, { 2000, "2000 nits" } }, "How bright the world's brightest light may get: "
            "sunlit stone, lamps, the sun's glare. Screen's Own uses the peak your screen reports to Windows; set it lower if "
            "highlights look harsh, higher if they look clipped.").indent(1).off(!c.on("hdr")).any_card(),
        slider("hdr_sun", "Sunlight Brightness", 100, 300, PCT, 100, "How bright sunlit and moonlit surfaces get in HDR, against the "
            "game's own. Shadows stay as they are. 100%: as the game draws it.").indent(1).off(!c.on("hdr")).any_card(),
        slider("hdr_sky", "Sky Brightness", 100, 300, PCT, 100, "How bright the sky gets in HDR, against the game's own. "
            "100%: as the game draws it.").indent(1).off(!c.on("hdr")).any_card(),
    };
}

std::vector<Row> effects(const C &c) {
    const bool sun = c.on("sun");
    return {
        state(sun || c.is("state_rt", "no") ? "" : "Volumetric Lighting, Ground Mist, Weather-Based Fog and God Rays need a lighting mode (Lighting, at the top)."),
        toggle("shafts", "Volumetric Lighting", "The air glows where the sun or moon reaches it and stays dark behind what "
            "blocks it: light shafts through trees, arches and gaps. Not in caves or rooms with fixed light.").off(!sun),
        slider("shaft_strength", "Volumetric Intensity", 0, 200, PCT, 100, "How much the lit air glows.").indent(1).off(!sun || !c.on("shafts")),
        slider("mist", "Ground Mist", 0, 100, PCT, 100, "Low-lying mist in the zone's own fog color, thicker below you and "
            "brighter toward the sun. 0%: none.").off(!sun),
        slider("air_fog", "Weather-Based Fog", 0, 100, PCT, 100, "How thick the air is for Volumetric Lighting and Ground "
            "Mist: at 100% it follows the game's fog (thick on a foggy day). 0%: the same air everywhere.").off(!sun),
        slider("streaks", "God Rays", 0, 100, PCT, 100, "The bright sky near the sun streaks out past roof edges and through "
            "branches. Only with the sun in front of you (a screen effect, apart from Volumetric Lighting).").off(!sun),
        choice("glows", "Distant Glows", { { 0, "Hidden" }, { 1, "Shown" } }, "The orange light the game draws around far "
            "houses and towers (Jeuno's residential area): big flat cards turned to the screen, so each swings through "
            "the buildings as you turn the camera. Hidden: not drawn. Small glows (flames, sparks, spells) never change.").any_card(),
        toggle("glows_still", "Stabilize Distant Glows", "Each big card faces you instead, at the lean it has "
            "from the usual camera height, so its light holds still. Off: as the game draws them.")
            .indent(1).off(c.num("glows") == 0).vr_why("Not in VR: each eye turns them to itself").any_card(),
        toggle("lamp_halos", "Lamp Glow Cards", "The game's flat orange glow around lamps: a card turned to face the "
            "camera, so it swings as you turn. Off: only the lamp's own light and flame. Needs Ray-Traced Lamps (without "
            "them, the cards are all the light a lamp has).").off(!c.on("lamps_own") || !sun || !c.on("sun_own")).rays(),
        heading("Cel Shading"),
        toggle("cel", "Cel Shading (Toon)", "A drawn look: inked outlines and light painted in flat tones. Off: none of "
            "it, whatever the settings below. Menus and names are not affected.").vr_why(CEL_VR).any_card(),
        slider("cel_outline", "Outline Strength", 0, 100, PCT, 100, "Inked lines around characters, buildings and scenery. "
            "100%: bold black lines. Lower: finer, lighter lines. 0%: no outlines.").vr_why(CEL_VR).off(!c.on("cel")).any_card(),
        slider("cel_width", "Outline Width", 0.5, 4, "%.1f", 1, "How thick the lines are at 100%. They grow with the "
            "window, so a width looks the same at 1080p and 4K. Characters keep the full width; folds in the ground "
            "and far shapes get finer lines.").vr_why(CEL_VR).off(!c.on("cel") || !c.on("cel_outline")).any_card(),
        slider("cel_detail", "Detail Lines", 0, 100, PCT, 100, "Finer lines where a surface folds: ledges, door "
            "frames, armour plates, crests in the ground. 0%: outer shapes only.")
            .vr_why(CEL_VR).off(!c.on("cel") || !c.on("cel_outline")).any_card(),
        slider("cel_fade", "Line Distance", 0, 200, "%.0f", 1, "Beyond this distance lines thin out, so far trees "
            "and crowds are not covered in them. Lower: they thin out nearer. 200: never.")
            .vr_why(CEL_VR).off(!c.on("cel") || !c.on("cel_outline")).any_card(),
        slider("cel_shade", "Flat Shading", 0, 100, PCT, 100, "Light and shade painted in a few flat tones, like a cel. "
            "Textures and the sky are not affected. 0%: the normal shading.").vr_why(CEL_VR).off(!c.on("cel")).any_card(),
        slider("cel_tones", "Shading Tones", 2, 8, "%.0f", 1, "How many tones from dark to light. Fewer: flatter and "
            "bolder. More: closer to the normal picture.").vr_why(CEL_VR).off(!c.on("cel") || !c.on("cel_shade")).any_card(),
    };
}

// Every check view the renderer has (its `view` words), one at a time, in groups: a fourth field starts a group.
const std::vector<Item> VIEWS = { { 0, "Normal", "off" },
    { 5, "Shadow Check", "sun", "Sun & Moon" }, { 6, "Sun & Moon Only", "sunonly" }, { 7, "Without Sun & Moon", "nosun" },
    { 8, "GI Only", "bounce", "Global Illumination" }, { 9, "GI Light Probes", "meters" }, { 10, "Probe's-Eye View", "rays" },
    { 11, "Where No Sky Is Seen", "closed" }, { 12, "Path-Traced Reference", "truth" },
    { 1, "Motion Vectors", "motion", "Motion & Depth" }, { 2, "Motion Error", "error" }, { 4, "Moving Objects", "kind" },
    { 3, "Depth", "depth" }, { 13, "Generated Frames Only", "between", "Frame Generation" } };
// What each view shows, by its colors: the line under the list while it is chosen. From view 1.
const std::vector<const char *> VIEW_KEYS = {
    "Motion Vectors: the color is the way each pixel moved, its strength how far (full at 24 pixels a frame); grey: still.",
    "Motion Error: red where a pixel differs from where its motion says it came from (what smears or ghosts).",
    "Depth: white near, black far; dark blue: the sky.",
    "Moving Objects: what moved each pixel. Grey the camera only, orange characters, cyan moving scenery, green wind.",
    "Shadow Check: green lit, red in shadow (lighter where partly). Faces turned from the light: yellow ray clear, orange "
        "blocked within 2 units, magenta 2 to 20, purple farther. Cyan and dark blue: trees, fences and characters, lit and "
        "in shadow. Grey-violet: XIris's scenery with no sun share. Dimmed picture: pixels the sun pass skipped.",
    "Sun & Moon Only: the sun or moon light alone; black where it does not reach (shadows, caves, covered places).",
    "Without Sun & Moon: everything but the sun or moon light (GI, lamps, sky).",
    "GI Only: the light probes' light alone on the scenery, as on a white surface.",
    "GI Light Probes: each probe as a dot in its own light; dark red: a probe holding none.",
    "Probe's-Eye View: the world as a probe's rays see it, each surface in its flat bounce color, lit as its spots "
        "are; violet: a surface met from behind.",
    "Where No Sky Is Seen: violet where XIris counts a place as covered (its light probes see little or no open sky), "
        "deeper the more closed in. There Cave Brightness sets the game's own light.",
    "Path-Traced Reference: traced all the way from every pixel; hold the camera still and it clears up.",
    "Generated Frames Only: only frame generation's made frames, each halfway between two real ones.",
};
std::vector<Row> checks(const C &c) {
    const std::string on = c.str("check_on", ""), off = c.str("check_off", "");
    // (what Turn All Diagnostics Off puts back, from the values as they are now)
    std::vector<const char *> to_off, to_on;
    for (const char *k : { "lamps_balls", "material_check", "sun_stage", "sun_run" }) if (c.on(k)) to_off.push_back(k);
    for (const char *k : { "sun_tuning", "characters_ambient" }) if (c.num(k) == 0) to_on.push_back(k);
    R view = row(Kind::View, "view", "Lighting View", "In place of the picture: one view of "
        "how XIris draws it. One view at a time: choosing one here, a Path Tracing View or AO Only sets the others back "
        "to normal. The line below says what the chosen one shows. Path tracing pauses under every view but GI Only.");
    view.items = VIEWS;
    if (c.is("state_rt", "no") || c.maps())   // (the sun's views need the sun; GI's views and the path-traced reference need rays)
        view.items.erase(std::remove_if(view.items.begin(), view.items.end(), [&](const Item &i) {
            return i.value >= (c.is("state_rt", "no") ? 5 : 8) && i.value <= 12; }),
                         view.items.end());
    for (Item &it : view.items) {
        it.label = trs(it.label);
        if (!it.group.empty()) it.group = trs(it.group);
    }
    const char *shows = at(VIEW_KEYS, 1, c.num("view"));
    const std::string *stage = c.get("state_sun_stage");
    return {
        state("For comparing: not saved, back to normal at every start. Each check turns on what it needs while it shows "
            "(your settings are kept), and puts it back when it is off."),
        state(on != "" ? f(tr("Turned on while it shows: %s."), on.c_str()) : ""),
        state(off != "" ? f(tr("Turned off while it shows: %s."), off.c_str()) : ""),
        button("Turn All Diagnostics Off", "Every view, overlay and comparison on this tab back to "
            "normal, the held hour and the sped-up day too.", [to_off, to_on](const Set &set, const Send &send) {
            send("view off");   // (the Path Tracing View and AO Only with it: one view at a time)
            for (const char *k : to_off) set(k, "0");
            for (const char *k : to_on) set(k, "1");
        }).any_card(),
        view.check().any_card().vr_note("In VR, Path-Traced Reference, Motion Error and Generated Frames Only are not drawn"),
        state(shows ? shows : ""),
        choice("traced_view", "Path Tracing View", { { 0, "Normal Picture" }, { 1, "Direct Light" }, { 2, "Indirect Light" },
            { 3, "Minimum Brightness Share" }, { 4, "Probe Light per Pixel" }, { 5, "Albedo (Surface Color)" },
            { 6, "Surface Normals" } }, "One part of the path-traced light alone. Turns on Path Tracing, and what it needs, "
            "while it shows.").check().rays(),
        state(c.num("traced_view") == 6 ? "Surface Normals: the way each surface faces, as a color. Floors purple, ceilings "
            "light green; walls pink, teal, light blue or olive by the way they face." : ""),
        toggle("ao_view", "AO Only", "Ambient occlusion by itself on white, to see where it falls. Path tracing (which "
            "shades corners itself) is off while it shows.").check().rays(),
        toggle("lamps_balls", "Show Light Sources", "Every lamp light near you as a ball of its color, where its light comes "
            "from, through walls too. Dark rim: the game's light; white rim: moved to the visible flame; green rim: added by XIris.")
            .check().rays(),
        toggle("material_check", "Material Map Coverage", "With surface shine set by the surface, colours show the built-in "
            "material class. Grey marks unassigned scenery and green marks active pack maps. In the pack-only view, "
            "green marks matches and red marks textures missing from the pack.").check(),
        state(c.on("material_check") ? "Material colors: grey unassigned, blue-grey stone, brown wood, cyan metal, gold sand, "
            "dark brown soil, white snow, purple fabric, beige paper, green plants, light blue ice, terracotta ceramic, deep "
            "blue water. Bright green: a pack's maps in use. Red: the pack has none for that texture." : ""),
        heading("Time of Day"),
        toggle("sun_stage", "Hold Sun & Moon at an Hour", "The sun and moon, the light's color, the fog, the sky and the "
            "lamps that light at night as at the hour below, whatever the game's clock says. NPCs and everything else keep "
            "the game's time.").check().any_card(),
        slider("sun_hour", "Hour", 0, 24, "%.2f h", 1, "The hour held, or the one a running day starts from: 0 to 24 (18.5 is "
            "18:30). Dawn is near 6, dusk near 18.").indent(1).off(!(c.on("sun_stage") || c.on("sun_run"))).check().any_card(),
        toggle("sun_run", "Speed Up the Day", "From the hour above, the sun and moon, the light's color, the fog, the "
            "sky and the lamps that light at night go through a whole day in the minutes below, round and round until turned off. For filming; the "
            "game's clock is untouched.").check().any_card(),
        slider("sun_day_minutes", "Minutes for a Whole Day", 0.25, 10, "%.2f min", 1, "How many real minutes a whole day "
            "takes: 1 is a day each minute. Can be changed while it runs. (The game's own day is 57.6 minutes.)")
            .indent(1).off(!c.on("sun_run")).check().any_card(),
        state(stage && stage->compare(0, 11, "unavailable") == 0 ? f(tr("Unavailable %s."), stage->substr(std::min<size_t>(12, stage->size())).c_str()) : ""),
        heading("Compare Lighting"),
        toggle("sun_tuning", "Apply My Shadow Darkness", "Off shows Shadow Darkness and Character Shadow Darkness at 0% for "
            "comparing; your values are kept.").check(),
        toggle("characters_ambient", "Character Ambient Light", "Off: characters get no ambient light, only the sun or moon "
            "and lamps.").why("Path-traced characters take none").check(),
    };
}

// The headset: its picture (the look's settings) and its own placement and camera (headset(): the renderer's VR settings).
// Greyed outside the headset.
std::vector<Row> vr(const C &c) {
    const Upscaler u = upscaler_of(c);
    return {
        heading("Image Quality"),
        row(Kind::Modes, "vr_dlss", c.is("state_upscaler", "fsr") ? "VR FSR / Native AA" : "VR DLSS / DLAA",
            "The headset's own upscaling mode (the Upscaling tab's upscaler), apart from the desktop one.").off(u.blocked).dlaa(u.dlaa),
        slider("vr_edge", "Lens Edge Optimization", 0, 60, "%.0f degrees", 1, "Beyond this angle from the middle of each "
            "lens, where the lens blurs the picture anyway, shadows, lamp light and AO are worked out for one pixel in "
            "four, and Volumetric Lighting takes half its steps: faster. 0: every pixel in full."),
        toggle("vr_spacewarp", "Spacewarp", "A new picture at every headset refresh, also between the game's frames: the "
            "last one moved to where your head is and the world carried along its own motion, so turning, walking and "
            "moving characters glide."),
        toggle("vr_ahead", "Run One Frame Ahead", "The game makes its next frame while the card still draws this one: "
            "more frames in the headset, each shown one frame later. Off: each frame waits for the last one to finish."),
        slider("headset_scale", "VR Render Scale", 25, 150, PCT, 100, "The headset's image resolution compared with "
            "SteamVR's recommended size. Applied when the headset program restarts (the button below).").headset(),
        button("Restart Headset Program", "Applies VR Render Scale: the headset goes black for a "
            "moment, the game keeps running.", [](const Set &set, const Send &) { set("headset_restart", "1"); }).headset().indent(1),
        heading("Menu Panel"),
        slider("headset_ui_dist", "Menu Distance", 0.5, 5, "%.2f m", 1, "How far in front of you the game's menus hang.")
            .headset().indent(1),
        slider("headset_ui_size", "Menu Size", 20, 140, "%.0f degrees", 1, "How wide the menus are, as an angle of your view.")
            .headset().indent(1),
        slider("headset_ui_down", "Menu Vertical Offset", -60, 60, "%.0f degrees", 1, "How far below straight ahead the menus hang "
            "(below 0: above it).").headset().indent(1),
        slider("headset_menu_width", "Menu Resolution Width", 640, 7680, "%.0f pixels", 1, "The game's menu resolution, from "
            "the next game start (when your launch profile takes it).").headset().indent(1),
        slider("headset_menu_height", "Menu Resolution Height", 480, 4320, "%.0f pixels", 1, "As the width: from the next game start.")
            .headset().indent(1),
        heading("Names & Target"),
        slider("headset_labelscale", "Nameplate Size", 0.25, 3, "%.2f x", 1, "The names over characters.").headset().indent(1),
        slider("headset_cursorscale", "Target Cursor Size", 0.25, 3, "%.2f x", 1, "The arrow over your target.").headset().indent(1),
        heading("Camera & Comfort"),
        toggle("headset_level", "Keep Horizon Level", "The game's camera no longer tips up and down: the horizon stays level.").headset(),
        toggle("headset_follow", "Camera Follows Head", "The game turns its camera with your head, so it also draws what you "
            "turn toward.").headset(),
        toggle("headset_zoom", "Zoom Moves You Closer", "Page Up and Page Down bring you nearer your character, as far as the "
            "flat screen zooms in. Zooming out stops at the game's camera.").headset(),
        button("Recenter View", "Straight ahead becomes the way you face now (also /xiris recenter).",
            [](const Set &set, const Send &) { set("headset_recenter", "1"); }).headset(),
    };
}

// Rows that need ray tracing: marked so, or on the tabs of light that needs rays (GI, lamps, path tracing), but for
// what works on any card.
bool needs_rays(const Row &r, const std::string &from) {
    return r.rays || ((from == "bounce" || from == "lamps" || from == "traced") && !r.any_card);
}

// The tabs placed in sections: each section's settings by key, in order (">" before a key: under the one before it;
// "@<maker>": that row maker's lines before its first setting). Every setting is shown.
struct Section { const char *title; std::vector<const char *> keys; const char *note; };
const std::unordered_map<std::string, std::vector<Section>> &layouts() {
    static const std::unordered_map<std::string, std::vector<Section>> list = {
        { "light", {
            { "Sun & Moon", { "sun_own", ">sun_strength", "sun_tilt", "sun_horizon", ">sun_horizon_height", "sun_rock", ">rock_soft" }, nullptr },
            { "Global Illumination", { "sun_bounce", "bounce_strength", "bounce_sky", "bounce_back", "bounce_colour", "bounce_lamp_strength" }, nullptr },
            { "Lamps", { "lamps_own", "lamp_strength", "lamps_all", "lamp_reach", "lamp_size", "lamps_far", "lamps_body",
                         "lamps_crystals", "lamps_windows", "lamps_plants", "halos" }, nullptr },
            { "Effect Lighting", { "effect_light" }, nullptr } } },
        { "effect_lights", {   // (Effect Lighting's own window: panel.cpp)
            { "Strength of Each Kind", { "spell_light", "ability_light", "skill_light", "monster_light", "pet_light", "item_light",
                                         "craft_light", "weapon_light", "emote_light" }, "0% turns that kind's light off." },
            { "Whose Effects Give Light", { "effect_mine", "effect_players", "effect_others" },
              "Pets' and trusts' effects give light while yours or other players' do." },
            { "Range & Limit", { "spell_reach", "spell_most" }, nullptr } } },
        { "shadows", {
            { "Sun & Moon Shadows", { "@sun", "sun_soft", ">sun_size" }, nullptr },
            { "Shadow Darkness", { "sun_darkness", "sun_characters_shade", "paint_shade" }, nullptr },
            { "Ambient Occlusion", { "ao", ">ao_strength", ">ao_radius" }, nullptr } } },
        { "brightness", {
            { "Night & Dark Places", { "night", "min_light", "cave_light" }, nullptr },
            { "Characters", { "traced_bodies", "glow_light" }, nullptr } } },
        { "surfaces", {
            { "Materials", { "material_maps" }, nullptr },
            { "Reflections", { "traced_shine", ">traced_rough", ">traced_surfaces", "traced_water", ">traced_screen" }, nullptr } } },
        { "quality", {
            { "Path Tracing", { "traced_bounces", "traced_lamps", "traced_preset", "traced_regen" }, nullptr } } },
        { "display", {
            { "Screen", { "vsync", "show_fps", "fps_limit", ">fps_background", "world", "sharpen", "detail", "aniso", "cutscene_speed" }, nullptr },
            { "Panel", { "panel_size", "panel_lang" }, nullptr } } },
        { "dlss", {
            { "Upscaling", { "upscaler", "dlss", "dlss_effects" }, nullptr },
            { "Frame Generation", { "framegen", ">framegen_by" }, nullptr } } },
        { "effects", {
            { "Light in the Air", { "@effects", "shafts", ">shaft_strength", "mist", "air_fog", "streaks" }, nullptr },
            { "Glows", { "glows", ">glows_still", "lamp_halos" }, nullptr },
            { "Cel Shading", { "cel", "cel_outline", "cel_width", "cel_detail", "cel_fade", "cel_shade", "cel_tones" }, nullptr } } },
        { "experimental", {
            { "HDR", { "hdr", ">hdr_white", ">hdr_peak", ">hdr_sun", ">hdr_sky" }, "Trials of new features, off at first. They may change or go away." },
            { "Lamps", { "lamps_flames" }, nullptr },
            { "Water", { "water" }, nullptr },
            { "DLSS 5", { "dlss5", ">dlss5_preset", ">dlss5_model", ">dlss5_size", ">dlss5_look", ">dlss5_passes", ">dlss5_amount", ">dlss5_tone", ">dlss5_detail",
                          ">dlss5_automask", ">>dlss5_skin", ">dlss5_mix", ">>dlss5_keep", ">>dlss5_colors", ">>dlss5_brighten", ">>dlss5_darken",
                          ">>dlss5_characters", ">>dlss5_effects", ">>dlss5_sky", ">>dlss5_lights", ">dlss5_compare" }, nullptr } } },
        { "mylights", {   // (A's fork: its own tab; mine())
            { "Personal Light", { "personal", ">personal_strength", ">personal_reach", ">personal_height", ">personal_place", ">personal_toward",
                                  ">personal_colour", ">personal_when", ">personal_flicker" },
              "A lantern that follows you. Needs Ray-Traced Lamps (Light tab)." },
            { "Target Light", { "target", ">target_strength", ">target_reach", ">target_height", ">target_place", ">target_toward",
                                ">target_colour", ">target_glide", ">target_glide_speed" }, nullptr },
            { "Target Body Light", { "target2", ">target2_strength", ">target2_reach", ">target2_height", ">target2_place",
                                     ">target2_toward" }, "A second light at your target, to light its body." },
            { "Casting Glow", { "cast_light", ">cast_reach", ">cast_toward", ">cast_self", ">cast_party", ">cast_others",
                                ">cast_mobs_ours", ">cast_mobs_others" }, nullptr },
            { "Spell Fade & Named Lights", { "spell_fade", "named" }, nullptr },
            { "Sky", { "seasons", ">season_tilt", "moon_phase" }, nullptr },
            { "Shadows", { "small_soft" }, nullptr } } },
        { "checks", {
            { "Views", { "@checks", "view", "traced_view", "ao_view", "lamps_balls", "material_check" }, nullptr },
            { "Time of Day", { "sun_stage", ">sun_hour", "sun_run", ">sun_day_minutes" }, nullptr },
            { "Compare Lighting", { "sun_tuning", "characters_ambient" }, nullptr } } },
    };
    return list;
}
// Switches the rest of their section needs, though it is drawn beside them, not under them: for the reset mark those rows
// are under them. (Effect Lighting's are in its own window.)
bool holds_section(const std::string &key) { return key == "sun_own" || key == "sun_bounce" || key == "lamps_own" || key == "cel"; }
bool lit_tab(const std::string &tab) {   // the lighting tab's own
    return tab == "light" || tab == "shadows" || tab == "brightness" || tab == "surfaces" || tab == "quality" || tab == "effect_lights";
}
const std::vector<Tab> &localized(const std::vector<Tab> &base, std::vector<Tab> &cache, unsigned &gen) {
    if (gen != lang_generation() || cache.empty()) {
        cache = base;
        for (Tab &t : cache) t.title = trs(t.title);
        gen = lang_generation();
    }
    return cache;
}
}

double num(const Values &v, const std::string &key) {
    const std::string *s = find(v, key);
    return s ? number_or(*s, 0) : 0;
}

// The tabs: the word that opens each (/xiris <word>) and its title. Old words open where their settings are now (tab_of).
const std::vector<Tab> &tabs() {
    static const std::vector<Tab> base = { { "display", "Display" }, { "lighting", "Lighting" }, { "dlss", "Upscaling" },
        { "effects", "Effects" }, { "mylights", "My Lights" }, { "checks", "Diagnostics" }, { "experimental", "Experimental" },
        { "vr", "VR", true } };
    static std::vector<Tab> cache;
    static unsigned gen = 0;
    return localized(base, cache, gen);
}
const std::vector<Tab> &subtabs() {
    static const std::vector<Tab> base = { { "light", "Light" }, { "shadows", "Shadows" }, { "brightness", "Brightness" },
        { "surfaces", "Surfaces" }, { "quality", "Quality" } };
    static std::vector<Tab> cache;
    static unsigned gen = 0;
    return localized(base, cache, gen);
}
int tab_of(const std::string &word, int *sub) {
    static const std::unordered_map<std::string, std::string> words = { { "upscaling", "dlss" }, { "fsr", "dlss" },
        { "diagnostics", "checks" }, { "sun", "light" }, { "bounce", "light" }, { "gi", "light" }, { "lamps", "light" },
        { "lights", "light" }, { "shade", "shadows" }, { "ao", "shadows" }, { "traced", "quality" }, { "pt", "quality" },
        { "pathtracing", "quality" }, { "my", "mylights" }, { "mine", "mylights" }, { "own", "mylights" } };
    const auto w = words.find(word);
    const std::string &name = w == words.end() ? word : w->second;
    if (sub) *sub = -1;
    for (size_t i = 0; i < subtabs().size(); ++i)
        if (subtabs()[i].word == name) {
            if (sub) *sub = int(i);
            return tab_of("lighting");   // (the lighting tab)
        }
    for (size_t i = 0; i < tabs().size(); ++i)
        if (tabs()[i].word == name) return int(i);
    return -1;
}

int lighting(const Values &v) {
    const bool sun = num(v, "sun") != 0, maps = num(v, "sun_maps") != 0, traced = num(v, "traced") != 0;
    return !sun ? 0 : traced && !maps ? 3 : maps ? 1 : 2;   // (the sun's switch is the lighting's: look_effective)
}
std::vector<std::pair<std::string, std::string>> lighting_keys(int mode) {
    switch (mode) {
    case 0: return { { "traced", "0" }, { "sun", "0" } };
    case 1: return { { "traced", "0" }, { "sun_maps", "1" }, { "sun", "1" } };
    case 2: return { { "traced", "0" }, { "sun_maps", "0" }, { "sun", "1" } };
    default: return { { "sun_maps", "0" }, { "sun", "1" }, { "traced", "1" } };
    }
}
std::string lighting_name(int mode) {
    static const char *const names[] = { "Off (Game's Lighting)", "Shadow Maps", "Ray Tracing", "Path Tracing" };
    return tr(names[std::clamp(mode, 0, 3)]);
}
bool changed(const Values &v, const std::string &key) {
    if (key == "panel_lang") return num(v, key) != 0;
    if (local(key)) return num(v, key) != number_or(local_start(key), 0);
    return find(v, "default_" + key) != nullptr;
}

std::vector<std::pair<std::string, std::string>> section_defaults(const Row &r, const Values &v) {
    std::vector<std::pair<std::string, std::string>> out;
    for (const std::string &k : r.resets)
        if (const std::string *d = find(v, "default_" + k); d && k != "dlss5_preset") out.emplace_back(k, *d);
    return out;
}

std::vector<Row> rows(const std::string &tab, const Values &v) {
    using Make = std::vector<Row> (*)(const C &);
    static const std::unordered_map<std::string, Make> build = { { "top", top }, { "display", display }, { "dlss", dlss },
        { "sun", sun }, { "bounce", bounce }, { "shade", shade }, { "lamps", lamps }, { "traced", traced }, { "effects", effects },
        { "checks", checks }, { "experimental", experimental }, { "vr", vr }, { "mylights", mine } };
    const auto lay = layouts().find(tab);
    if (lay == layouts().end() && !build.count(tab)) return {};
    // (the one this card runs: shadow maps in place of rays without them, rays in place of shadow maps without those)
    const unsigned kinds = unsigned(num(v, "state_sun_features"));
    const bool no_maps = kinds && !(kinds & look::SunMaps), no_rays = is(v, "state_rt", "maps");
    const int chosen = lighting(v), mode = chosen == 1 && no_maps ? 2 : chosen >= 2 && no_rays ? 1 : chosen;
    // Ray and path tracing have our own sun and moon light (look_always_on), path tracing what it starts from
    // (look_effective): those read as on in every row.
    Values forced = v;
    if (mode >= 2) forced["sun_own"] = "1";
    if (mode == 3)
        for (const char *k : { "sun_bounce", "bounce_ours", "lamps_own" }) forced[k] = "1";
    const C c{ forced, is(v, "state_vr", "1"), mode == 3, chosen, mode };
    const bool lit = c.on("sun") && c.on("sun_own");
    const bool unavailable = c.is("state_rt", "no");
    const bool lit_own = lit_tab(tab);
    std::vector<std::pair<std::string, Row>> list;   // each row and the maker it came from
    if (lay == layouts().end()) {
        for (Row &r : build.at(tab)(c)) list.emplace_back(tab, std::move(r));
        if (tab == "vr" && !c.vr) list.insert(list.begin(), { tab, state("VR only: start XIris VR to use these.") });
    } else {
        // Each setting's row with the lines after it, and its maker; a maker's lines before its first setting under "@<maker>".
        struct Entry { std::string from; std::vector<Row> rows; };
        std::unordered_map<std::string, Entry> by_key;
        const std::vector<std::string> makers = lit_own ? std::vector<std::string>{ "sun", "bounce", "shade", "lamps", "traced" }
                                                        : std::vector<std::string>{ tab };
        for (const std::string &from : makers) {
            std::string last = "@" + from;
            for (Row &r : build.at(from)(c)) {
                if (r.kind == Kind::Heading) continue;   // (the sections are the headings)
                if (!r.key.empty()) last = r.key;
                Entry &e = by_key[last];
                e.from = from, e.rows.push_back(std::move(r));
            }
        }
        // Shown in the lighting chosen: path tracing's own only with it (its reflections with ray tracing too); with shadow
        // maps nothing that needs rays; with path tracing nothing it does itself (what it turns on, what it shades itself).
        const auto shown = [&](const std::string &key) {
            const auto e = by_key.find(key);
            if (e == by_key.end() || e->second.rows.empty()) return false;
            if (key[0] == '@' || !lit_own) return true;
            const Row &r = e->second.rows[0];
            const bool reflections = key == "traced_shine" || key == "traced_rough" || key == "traced_surfaces" ||
                                     key == "traced_water" || key == "traced_screen";
            if (e->second.from == "traced" && mode != 3 && !(mode == 2 && reflections)) return false;
            if (mode == 1 && needs_rays(r, e->second.from)) return false;
            // (Enhanced Sun & Moon Lighting is a switch under shadow maps alone, and Shadow Strength works only with it off.)
            if (key == "sun_own" && mode >= 2) return false;
            if (key == "sun_strength" && !(mode == 1 && !c.on("sun_own"))) return false;
            return !(mode == 3 && (!r.why.empty() || key == "sun_bounce" || key == "lamps_own"));
        };
        if (lit_own && unavailable) list.emplace_back("", state(f(tr("Sun shadows are unavailable. %s"), c.str("state_rt_why", "").c_str())));
        else if (lit_own && !lit) list.emplace_back("", state("Most of these settings need Enhanced Sun & Moon Lighting (Light tab)."));
        for (const Section &s : lay->second) {
            std::vector<std::pair<int, std::string>> keys;   // each key and how far under the one before it
            for (const char *k : s.keys) {
                int n = 0;
                while (k[n] == '>') ++n;
                if (shown(k + n)) keys.emplace_back(n, k + n);
            }
            if (keys.empty()) continue;
            list.emplace_back("", heading(s.title));
            if (s.note) list.emplace_back("", state(s.note));
            for (const auto &[n, key] : keys) {
                Entry &e = by_key[key];
                for (Row &r : e.rows) {
                    if (!r.key.empty()) r.indent = n;
                    list.emplace_back(e.from, std::move(r));
                }
            }
        }
    }
    const bool maps = c.maps();
    const unsigned features = unsigned(c.num("state_sun_features"));
    std::vector<Row> out;
    for (auto &[from, r] : list) {
        if (r.kind == Kind::State && r.label.empty()) continue;
        // (in the headset: what it turns off greyed, with why on its line; the headset's own settings need the renderer's)
        // Rows marked any_card work on any card, with or without our own light: greyed by none of the makers' rules.
        const bool needs_own = from == "bounce" || from == "shade" || from == "lamps" || from == "traced" || from == "experimental" ||
            from == "mylights";
        const bool air = r.key == "shafts" || r.key == "shaft_strength" || r.key == "mist" || r.key == "air_fog" || r.key == "streaks";
        const bool soft = r.key == "sun_soft" || r.key == "sun_size" || r.key == "small_soft";
        const bool missing = features && ((soft && !(features & look::SunSoft))
            || (air && !(features & (maps ? look::MapShafts : look::RayShafts))));
        const bool hdr = r.key.rfind("hdr", 0) == 0;   // (HDR works with XIris graphics off too)
        const bool graphics_off = c.is("look", "0") && !hdr && (from == "sun" || needs_own || from == "effects");
        const bool away = from == "vr" && !c.vr;   // (the VR tab outside the headset: shown, greyed)
        r.off = r.off || graphics_off || missing || (unavailable && from == "sun") || ((maps || unavailable) && needs_rays(r, from)) ||
            (needs_own && !r.any_card && (!lit || unavailable)) ||
            (air && unavailable) || (c.pt && !r.why.empty()) || away ||
            (r.headset && !c.is("headset_ready", "1")) || (c.vr && !r.vr_why.empty());
        if (c.vr && !r.vr_why.empty()) r.note = r.vr_why;
        else if (c.pt && !r.why.empty()) r.note = r.why;
        else if (c.pt && !r.part.empty()) r.note = r.part;
        if (c.vr && !r.vr_note.empty()) r.note = r.vr_note;
        r.reset = !r.off && !r.check && r.key != "preset" && (remembered(r.key) || r.key == "panel_lang") && changed(v, r.key);
        out.push_back(std::move(r));
    }
    // A row with settings under it (every depth, greyed ones too: the rows after it drawn further in, up to the next
    // heading): its reset puts those back. The row itself stays unless it is a slider: a switch or a list is one click
    // from its default, a slider is not. Its mark shows while any of them is away from its default.
    for (size_t i = 0; i < out.size(); ++i) {
        Row &r = out[i];
        if (r.key.empty() || r.check) continue;
        for (size_t j = i + 1; j < out.size() && out[j].kind != Kind::Heading; ++j) {
            const Row &u = out[j];
            if (u.key.empty()) continue;   // (a line or a button: drawn at its maker's depth)
            if (u.indent <= r.indent && !holds_section(r.key)) break;
            if (!u.check && remembered(u.key)) r.resets.push_back(u.key);
        }
        if (r.key == "effect_light")
            for (const Section &s : layouts().at("effect_lights")) r.resets.insert(r.resets.end(), s.keys.begin(), s.keys.end());
        if (r.resets.empty()) continue;
        if (r.kind == Kind::Slider) r.resets.push_back(r.key);
        r.reset = !r.off && std::any_of(r.resets.begin(), r.resets.end(), [&](const std::string &k) { return changed(v, k); });
    }
    // Switches that follow each other at the same depth go two to a line.
    for (size_t i = 1; i < out.size(); ++i) {
        const Row &a = out[i - 1];
        Row &b = out[i];
        b.pair = a.kind == Kind::Toggle && b.kind == Kind::Toggle && !a.pair && a.indent == b.indent &&
            a.note.empty() && b.note.empty();
    }
    return out;
}

std::string command(const std::string &key, const std::string &value) {
    const auto i = commands().find(key);
    return i == commands().end() ? std::string() : i->second(value);
}
// What is remembered, in the order it is sent at start: the quality preset first (a setting changed after it is sent
// after it), what shapes the sun (its cut-outs, its characters, the tuning) before the sun, what path tracing needs before
// path tracing, DLSS last.
const std::vector<std::string> &order() {
    static const std::vector<std::string> list = { "look", "preset", "world", "vsync", "hdr", "hdr_white", "hdr_peak", "hdr_sun", "hdr_sky", "fps_limit", "fps_background", "cutscene_speed",
        "detail", "aniso", "sharpen", "cel", "cel_outline", "cel_width", "cel_detail", "cel_fade", "cel_shade", "cel_tones",
        "sun_rock", "rock_soft", "sun_size", "sun_soft", "sun_maps", "sun_horizon_height", "sun_horizon", "sun_tilt", "night",
        "bounce_strength", "bounce_sky", "bounce_back", "bounce_colour", "bounce_lamp_strength",
        "cave_light", "min_light", "glow_light", "sun_bounce", "lamp_strength", "lamp_reach", "lamp_size", "lamps_far",
        "lamps_body", "lamps_plants", "lamps_crystals", "lamps_windows", "lamps_all", "lamps_flames", "water",
        "lamps_own", "ao_strength", "ao_radius", "dlss_effects",
        "traced_bounces", "traced_bodies", "traced_lamps", "traced_preset", "traced_shine", "traced_rough",
        "traced", "effect_light", "spell_light", "ability_light", "skill_light", "monster_light", "pet_light", "item_light",
        "craft_light", "weapon_light", "emote_light", "effect_mine", "effect_players", "effect_others", "spell_reach", "spell_most", "personal_strength", "personal_reach", "personal_height",
        "personal_colour", "personal_when", "personal", "target_strength", "target_reach", "target_height", "target_colour", "target_glide",
        "target", "spell_fade", "personal_flicker", "named", "target_glide_speed", "seasons", "season_tilt", "moon_phase",
        "cast_light", "cast_reach", "cast_self", "cast_party", "cast_others", "cast_mobs_ours", "cast_mobs_others", "small_soft", "personal_toward", "target_toward", "cast_toward",
        "personal_place", "target_place", "target2", "target2_strength", "target2_reach", "target2_height", "target2_place", "target2_toward", "paint_shade", "air_fog", "streaks", "halos", "mist",
        "traced_surfaces", "traced_screen", "traced_water", "traced_regen", "material_maps", "ao", "shaft_strength", "shafts",
        "glows_still", "glows", "lamp_halos", "sun_own",
        "sun_strength", "sun_darkness", "sun_characters_shade", "sun", "upscaler", "dlss", "vr_dlss", "vr_edge", "vr_spacewarp", "vr_ahead", "framegen_by",
        "framegen", "dlss5_preset", "dlss5_mix", "dlss5_model", "dlss5_passes", "dlss5_size", "dlss5_look", "dlss5_amount", "dlss5_tone", "dlss5_detail", "dlss5_automask", "dlss5_skin", "dlss5_keep", "dlss5_colors",
        "dlss5_lights", "dlss5_brighten", "dlss5_darken", "dlss5_characters", "dlss5_effects", "dlss5_sky", "dlss5", "show_fps", "panel_size" };
    return list;
}
bool remembered(const std::string &key) { return std::find(order().begin(), order().end(), key) != order().end(); }
bool local(const std::string &key) { return key == "show_fps" || key == "panel_size"; }   // the FPS counter (/xiris fps), the panel's size
// What a settings code carries: the look. Left out: this PC's own (`own`: its frame rate, upscaling and VR settings, and
// HDR's switch and two brightness values, which describe the player's screen; the two HDR look dials are shared).
bool shared(const std::string &key) {
    static const std::vector<std::string> own = { "vsync", "hdr", "hdr_white", "hdr_peak", "fps_limit", "fps_background", "upscaler", "dlss", "dlss_effects",
        "vr_dlss", "vr_edge", "vr_spacewarp", "vr_ahead", "framegen_by", "framegen" };
    return remembered(key) && !local(key) && std::find(own.begin(), own.end(), key) == own.end();
}
std::string to_code(const std::unordered_map<std::string, std::string> &saved, int format) {
    std::string s = "XIris:format=" + std::to_string(format);
    for (const auto &k : order())
        if (auto it = saved.find(k); it != saved.end() && shared(k)) s += ";" + k + "=" + it->second;
    return s;
}
std::unordered_map<std::string, std::string> look_from(std::unordered_map<std::string, std::string> theirs,
                                                       const std::unordered_map<std::string, std::string> &mine) {
    for (auto it = theirs.begin(); it != theirs.end();) it = shared(it->first) ? std::next(it) : theirs.erase(it);
    for (const auto &[k, v] : mine) if (!shared(k)) theirs[k] = v;
    return theirs;
}
std::string from_code(const std::string &code) {
    std::string s;
    for (char c : code) if (!std::isspace(static_cast<unsigned char>(c))) s += c;
    const size_t at = s.find("XIris:");
    if (at == std::string::npos) return {};
    std::string out;
    for (size_t i = at + 6; i < s.size();) {
        size_t end = s.find(';', i);
        if (end == std::string::npos) end = s.size();
        const std::string part = s.substr(i, end - i);
        const size_t eq = part.find('=');
        if (eq != std::string::npos && (part.compare(0, eq, "format") == 0 || shared(part.substr(0, eq)))) out += part + "\n";
        i = end + 1;
    }
    return out.rfind("format=", 0) == 0 ? out : std::string();
}
std::string local_start(const std::string &key) { return key == "panel_size" ? "100" : "0"; }

const Headset *headset(const std::string &key) {
    static const std::unordered_map<std::string, Headset> list = { { "headset_ui_dist", { "ui_dist", false } },
        { "headset_ui_size", { "ui_size", false } }, { "headset_ui_down", { "ui_down", false } },
        { "headset_labelscale", { "labelscale", false } }, { "headset_cursorscale", { "cursorscale", false } },
        { "headset_level", { "level", true } }, { "headset_follow", { "follow", true } }, { "headset_zoom", { "zoom", true } },
        { "headset_scale", { "scale", false } },
        { "headset_menu_width", { "menu_width", true } }, { "headset_menu_height", { "menu_height", true } } };
    const auto h = list.find(key);
    return h == list.end() ? nullptr : &h->second;
}
std::string headset_line(const std::string &key, const std::string &value) {
    const Headset *h = headset(key);
    if (!h) return {};
    const double n = number_or(value, 0);
    return h->whole ? f("%s %lld", h->name, (long long)std::floor(n + 0.5)) : f("%s %.4g", h->name, n);
}
const std::vector<std::string> *headset_actions(const std::string &key) {
    static const std::unordered_map<std::string, std::vector<std::string>> list = { { "headset_recenter", { "recenter" } },
        { "headset_restart", { "save", "restart" } } };
    const auto a = list.find(key);
    return a == list.end() ? nullptr : &a->second;
}

// A missing file can be copied in and restarted; another version's refuses until the game restarts.
std::string helper_stopped(const Values &v, bool &restart) {
    restart = true;
    if (is(v, "state_helper_why", "missing"))
        return tr("Ray-traced lighting and upscaling have stopped: xiris-helper.exe is not in the xiris folder beside d3d8.dll. "
            "Copy that folder there from the XIris download (or restore the file if your antivirus removed it), then press "
            "Restart Lighting & Upscaling.");
    if (is(v, "state_helper_why", "other version")) {
        restart = false;
        return tr("Ray-traced lighting and upscaling have stopped: xiris-helper.exe and d3d8.dll are from different XIris "
            "versions. Close the game, copy both from one download, and start it again.");
    }
    return tr("Ray-traced lighting and upscaling have stopped. They restart by themselves within a minute, three times at most.");
}
// So the next start gives the preset, then only what is changed after it.
void after_preset(std::unordered_map<std::string, std::string> &saved, const Values &v) {
    const std::string *keys = find(v, "preset_keys");
    if (!keys) return;
    for (size_t a = 0; a < keys->size();) {
        const size_t b = std::min(keys->find(',', a), keys->size());
        if (b > a) saved.erase(keys->substr(a, b - a));
        a = b + 1;
    }
}
}
