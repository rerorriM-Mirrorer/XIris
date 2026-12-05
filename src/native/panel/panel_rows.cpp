#include "panel_rows.hpp"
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

const std::unordered_map<std::string, Form> &commands() {
    static const std::unordered_map<std::string, Form> list = {
        { "look", onoff },
        { "preset", cmd("preset", word(1, { "low", "medium", "high", "ultra", "off" }, "off")) },
        { "world", [](const std::string &s) { const double v = number_or(s, 100); return "world " + (v == 0 ? "game" : v == 100 ? "screen" : tostring(v)); } },
        { "vsync", cmd_switch("vsync") }, { "detail", cmd_switch("detail") }, { "aniso", cmd_switch("aniso") }, { "sharpen", cmd_number("sharpen") },
        { "cel", cmd_switch("cel") }, { "cel_outline", cmd_number("cel outline") }, { "cel_width", cmd_number("cel width") }, { "cel_detail", cmd_number("cel detail") },
        { "cel_fade", cmd_number("cel fade") }, { "cel_shade", cmd_number("cel shade") }, { "cel_tones", cmd_number("cel tones") },
        { "fps_limit", [](const std::string &s) { const double v = number_or(s, 1); return "fps " + (v == 0 ? "off" : v == 1 ? "screen" : tostring(v)); } },
        { "fps_background", [](const std::string &s) { const double v = number_or(s, 0); return "fps background " + (v == 0 ? "off" : tostring(v)); } },
        { "cutscene_speed", [](const std::string &s) { const double v = number_or(s, 1); return "cutscene " + (v <= 1 ? "off" : tostring(v)); } },
        { "dlss", cmd("dlss", word(0, DLSS, "off")) }, { "vr_dlss", cmd("dlss vr", word(0, DLSS, "quality")) }, { "vr_edge", cmd_number("vr edge") },
        { "vr_spacewarp", cmd_switch("spacewarp") },
        { "dlss_effects", cmd_switch("dlss effects") }, { "upscaler", cmd("upscaler", word(0, { "auto", "dlss", "fsr" }, "auto")) },
        { "framegen", [](const std::string &s) { const double n = number_or(s, 0); return "framegen " + (n >= 1 && n <= 3 ? tostring(n + 1) + "x" : "off"); } },
        { "framegen_by", cmd("framegen by", word(0, { "auto", "dlss", "fsr" }, "auto")) },
        { "sun", cmd_switch("sun") }, { "sun_cutouts", cmd_switch("sun cutouts") }, { "plant_self", cmd_number("sun plantself") },
        { "sun_characters", cmd_switch("sun characters") }, { "bodies_pixel", cmd_switch("sun pixel") }, { "sun_own", cmd_switch("sun own") },
        { "sun_rock", [](const std::string &s) { return std::string("sun rock ") + (number_or(s, 0) != 0 ? "flat" : "round"); } },
        { "rock_soft", cmd_number("sun rocksoft") }, { "sun_layers", cmd_switch("sun layers") }, { "sun_layers_drawn", cmd_switch("sun gamelayers") },
        { "sun_all", cmd_switch("sun everything") },
        { "sun_soft", cmd_switch("sun soft") }, { "sun_size", cmd_number("sun size") }, { "sun_horizon", cmd_switch("sun horizon") },
        { "sun_horizon_height", cmd_number("sun fadeheight") }, { "sun_tilt", cmd_number("sun tilt") }, { "night", cmd_number("night") },
        { "sun_bounce", cmd_switch("sun bounce") }, { "bounce_strength", cmd_number("bounce strength") }, { "bounce_sky", cmd_number("bounce sky") },
        { "bounce_back", cmd_number("bounce back") }, { "bounce_colour", cmd_number("bounce colour") }, { "bounce_speed", cmd_number("bounce speed") },
        { "bounce_floor", cmd_number("bounce floor") }, { "bounce_caves", cmd_switch("bounce caves") },
        { "bounce_lamps", cmd_switch("bounce lamps") }, { "bounce_lamp_strength", cmd_number("bounce lampstrength") },
        { "bounce_ours", cmd_switch("bounce ours") }, { "bounce_fill", cmd_number("bounce fill") }, { "min_light", cmd_number("bounce minimum") },
        { "glow_light", cmd_number("bounce glowing") },
        { "sun_darkness", cmd_number("sun darkness") }, { "sun_strength", cmd_number("sun strength") },
        { "sun_characters_shade", cmd_number("sun characters shade") },
        { "paint_shade", cmd_number("sun paintshade") }, { "ao", cmd_switch("ao") }, { "ao_strength", cmd_number("ao strength") },
        { "ao_radius", cmd_number("ao radius") }, { "ao_bodies", cmd_switch("ao bodies") },
        { "lamps_own", cmd_switch("lamps") }, { "lamps_place", cmd_switch("lamps place") }, { "lamps_add", cmd_switch("lamps add") },
        { "lamps_body", cmd_switch("lamps body") }, { "lamps_single", cmd_switch("lamps single") }, { "lamps_crystals", cmd_switch("lamps crystals") },
        { "lamps_windows", cmd_switch("lamps windows") }, { "lamps_plants", cmd_switch("lamps plants") }, { "lamps_all", cmd_switch("lamps all") },
        { "lamps_indoors", cmd_switch("lamps indoors") }, { "lamps_indoor_light", cmd_number("lamps indoorlight") },
        { "lamps_marked", cmd_switch("lamps characters") },
        { "lamp_strength", cmd_number("lamps strength") }, { "lamp_reach", cmd_number("lamps reach") }, { "lamp_size", cmd_number("lamps size") },
        { "lamps_far", cmd_number("lamps far") },
        { "spell_light", cmd_number("lamps spells") }, { "spell_reach", cmd_number("lamps spellreach") }, { "halos", cmd_number("lamps halos") },
        { "personal", cmd_switch("lamps personal") }, { "personal_strength", cmd_number("lamps personalstrength") },   // (A's fork)
        { "personal_reach", cmd_number("lamps personalreach") }, { "personal_height", cmd_number("lamps personalheight") },
        { "personal_colour", cmd_number("lamps personalcolour") }, { "personal_when", cmd_number("lamps personalwhen") },
        { "target", cmd_switch("lamps target") }, { "target_strength", cmd_number("lamps targetstrength") },
        { "target_reach", cmd_number("lamps targetreach") }, { "target_height", cmd_number("lamps targetheight") },
        { "target_colour", cmd_number("lamps targetcolour") }, { "target_glide", cmd_number("lamps targetmove") },
        { "spell_fade", cmd_number("lamps spellfade") }, { "personal_flicker", cmd_number("lamps personalflicker") },
        { "named", cmd_switch("lamps named") },
        { "traced", cmd_switch("traced") },
        { "traced_dlss", cmd("dlss traced", word(0, { "same", "dlaa", "quality", "balanced", "performance" }, "same")) },
        { "traced_bounces", cmd_number("traced bounces") }, { "traced_characters", cmd_number("traced characters") },
        { "traced_lamps", cmd_number("traced lamps") }, { "traced_preset", cmd("traced preset", word(0, { "default", "d", "e", "f" }, "default")) },
        { "traced_sky", cmd_number("traced sky") }, { "traced_dome", cmd_switch("traced dome") }, { "traced_regen", cmd_switch("traced regen") },
        { "traced_shine", cmd_number("traced shine") },
        { "traced_rough", cmd_number("traced rough") }, { "traced_surfaces", cmd_switch("traced surfaces") }, { "traced_water", cmd_number("traced water") },
        { "traced_screen", cmd_switch("traced screen") }, { "material_maps", cmd_number("traced maps") },
        { "shafts", cmd_switch("shafts") }, { "glows", cmd_switch("glows") }, { "glows_still", cmd_switch("glows still") },
        { "lamp_halos", cmd_switch("glows lamps") }, { "shaft_strength", cmd_number("shafts strength") }, { "air_fog", cmd_number("shafts fog") },
        { "streaks", cmd_number("shafts streaks") }, { "mist", cmd_number("mist") }, { "gear_shine", cmd_switch("sun gearshine") },
        // diagnostics: sent, never remembered (on or off again at every start)
        { "traced_view", cmd("traced view", word(0, { "off", "direct", "bounced", "least", "meters", "albedo", "normal" }, "off")) },
        { "ao_view", cmd_switch("ao view") }, { "lamps_balls", cmd_switch("lamps balls") }, { "sun_tuning", cmd_switch("sun tuning") },
        { "material_check", cmd_switch("traced mapscheck") }, { "sun_stage", cmd_switch("sun stage") }, { "sun_hour", cmd_number("sun hour") },
        { "sun_run", cmd_switch("sun run") },
        { "sun_day_minutes", cmd_number("sun daylength") },
        { "scenery_paint", cmd_switch("sun paint") }, { "characters_ambient", cmd_switch("sun charambient") },
    };
    return list;
}

// What the row makers read (the Lua's `c`): the values, and whether the headset and path tracing run.
struct C {
    const Values &v;
    bool vr, pt;
    const std::string *get(const char *k) const { return find(v, k); }
    bool has(const char *k) const { return get(k) != nullptr; }
    bool is(const char *k, const char *text) const { return panel::is(v, k, text); }
    std::string str(const char *k, const char *fallback) const { const std::string *s = get(k); return s ? *s : fallback; }   // `c.v.k or fallback`
    double num(const char *k, double fallback = 0) const { const std::string *s = get(k); return s ? number_or(*s, fallback) : fallback; }
    bool on(const char *k) const { return num(k) != 0; }
};

// A row being made. Its setters are the Lua row makers' options (`o`), named after the fields they set.
struct R : Row {
    R &indent(int n) { Row::indent = n; return *this; }
    R &off(bool b) { Row::off = b; return *this; }
    R &why(const std::string &s) { Row::why = s; return *this; }
    R &part(const std::string &s) { Row::part = s; return *this; }
    R &vr_why(const std::string &s) { Row::vr_why = s; return *this; }
    R &vr_note(const std::string &s) { Row::vr_note = s; return *this; }
    R &step(double s) { Row::step = s; return *this; }
    R &none(const std::string &s) { Row::none = s; return *this; }
    R &dlaa(const std::string &s) { Row::dlaa = s; return *this; }
    R &headset() { Row::headset = true; return *this; }
    R &check() { Row::check = true; return *this; }
};
R row(Kind kind, const std::string &key, const std::string &label, const std::string &help) {
    R r;
    r.kind = kind, r.key = key, r.label = label, r.help = help;
    return r;
}
R toggle(const char *key, const char *label, const std::string &help) { return row(Kind::Toggle, key, label, help); }
// Sliders show value * scale through fmt; `step` is the Windower panel's.
R slider(const char *key, const char *label, double lo, double hi, const char *fmt, double scale, const std::string &help) {
    R r = row(Kind::Slider, key, label, help);
    r.lo = lo, r.hi = hi, r.fmt = fmt, r.scale = scale, r.Row::step = (hi - lo) / 20;
    return r;
}
R choice(const char *key, const char *label, std::vector<Item> items, const std::string &help) {
    R r = row(Kind::Choice, key, label, help);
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
const char *const GATE = "Off also turns Path Tracing off";

std::vector<Row> display(const C &c) {
    const bool upscaled = c.num("dlss") >= 2 || (c.pt && c.num("traced_dlss") >= 2);
    const bool timing_off = c.is("state_timing", "off");
    return {
        toggle("look", "XIris Graphics", "All of XIris's improvements to the picture. Off shows the game's original look, "
            "for comparing; everything else waits while it is off, except V-Sync and Maximum LOD."),
        choice("preset", "Quality Preset", { { 5, "Off (Game's Lighting)" }, { 1, "Low" }, { 2, "Medium" }, { 3, "High" }, { 4, "Ultra" } },
            "The lighting XIris adds, in one step. Off: the game's own (at start). Low: sun and moon shadows. "
            "Medium: soft shadows, GI, local lights, AO. High: all lamps, soft lamp shadows, volumetric lighting. Ultra: "
            "everything at its highest. DLSS and Path Tracing stay as you set them. Custom: changed since.").none("Custom"),
        toggle("vsync", "V-Sync", "Waits for the screen's refresh, so the picture never tears. Usually on with G-Sync; "
            "Max FPS still sets the rate.").vr_why("In VR: the headset sets the pace"),
        choice("fps_limit", "Max FPS", { { 0, "Unlimited" }, { 1, "Match Display" }, { 30, "30" }, { 60, "60" }, { 90, "90" },
            { 120, "120" }, { 144, "144" }, { 165, "165" }, { 240, "240" }, { 360, "360" } }, std::string("Caps the frame rate; the game "
            "keeps its normal speed at any rate. Match Display: the refresh rate with V-Sync, a little under it without "
            "(for G-Sync). With Frame Generation it counts the frames shown. Outside the game world: 60 at most.")
            + (c.vr ? " In VR: the headset's refresh." : "")).off(timing_off),
        state(timing_off ? "The game keeps its own timing: " + c.str("state_timing_why", "?") + "." : ""),
        choice("fps_background", "Background FPS", { { 0, "Same as Max FPS" }, { 15, "15 FPS" }, { 30, "30 FPS" }, { 60, "60 FPS" } },
            "The frame rate while another window is in front.").indent(1).off(timing_off),
        toggle("show_fps", "FPS Counter", "The game's FPS in a small box at the top left (it can be dragged); under it the "
            "frames shown: FG with Frame Generation, SW with Spacewarp in VR. /xiris fps switches it too (Windower: //xiris fps)."),
        choice("panel_size", "Panel Size", { { 50, "50%" }, { 60, "60%" }, { 70, "70%" }, { 80, "80%" }, { 90, "90%" },
            { 100, "100%" }, { 110, "110%" }, { 125, "125%" }, { 150, "150%" }, { 175, "175%" }, { 200, "200%" } },
            "The size of this panel and the FPS counter. 100% is as big as Windows' display scaling for this screen makes "
            "other programs (Windows' Settings, Display, Scale)."),
        state(c.is("state_timing", "on") && c.has("state_smooth") ? "Smooth motion: " + c.str("state_smooth", "") + " of the game's routines given each "
            "frame's own share of time." : ""),
        choice("cutscene_speed", "Cutscene Speed", { { 1, "Normal Speed" }, { 2, "2x Speed" }, { 3, "3x Speed" },
            { 4, "4x Speed" }, { 5, "5x Speed" }, { 6, "6x Speed" } }, "Plays cutscenes faster: walking, talking and their "
            "effects together. Their choice menus (answers, items shown, yes and no) stay at normal speed while open.").off(timing_off),
        choice("world", "Render Scale", { { 0, "Game Resolution" }, { 50, "50%" }, { 75, "75%" },
            { 100, "100% (Window)" }, { 125, "125%" }, { 150, "150%" }, { 200, "200%" } },
            "The resolution the 3D world is drawn at, compared with your window. Lower is faster; above 100% is sharper and "
            "slower. Menus and names are not affected.").off(upscaled).vr_why("In VR: VR Render Scale and VR DLSS set it"),
        state(!c.vr && upscaled ? "Set by DLSS while Quality, Balanced or Performance is on." : ""),
        state(!c.vr && c.has("state_world") && c.has("state_window")
            ? f("Render resolution %s, window %s.", c.get("state_world")->c_str(), c.get("state_window")->c_str()) : ""),
        toggle("detail", "Maximum Level of Detail (LOD)", "Scenery always uses its most detailed models at any distance, "
            "so trees, arches and gates no longer change shape as you move."),
        state(c.is("state_detail", "unavailable") ? "Only XIris's scenery: the game's own detail setting was not found in this game build."
            : c.is("state_detail", "changed") ? "Only XIris's scenery: another tool has changed the game's detail setting." : ""),
        toggle("aniso", "Anisotropic Filtering (16x)", "Ground, roads and walls seen at a slant stay sharp instead of "
            "blurring into the distance."),
        slider("sharpen", "Sharpening", 0, 100, PCT, 100, "Edges and fine detail made crisper after upscaling. Menus and "
            "names are not affected. 0%: off."),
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
    if (c.is("state_dlss_available", "no") && chosen != 2) rows.push_back(state("DLSS is unavailable: " + c.str("state_dlss_why", "?") + "."));
    if (c.is("state_fsr_available", "no") && chosen != 1) rows.push_back(state("FSR is unavailable: " + c.str("state_fsr_why", "?") + "."));
    rows.push_back(row(Kind::Modes, "dlss", u.fsr ? "AMD FSR / Native AA" : "NVIDIA DLSS / DLAA", std::string(u.dlaa)
        + " smooths edges at full resolution. Quality, Balanced and Performance draw the world smaller and "
        "upscale it for more FPS. Menus and names stay sharp.").off(u.blocked).dlaa(u.dlaa).vr_why("In VR: VR DLSS, on the VR tab"));
    double mode;
    const std::string *drawn = c.get("state_dlss_mode");
    if (!c.vr && c.str("state_fallback", "") != "" && c.num("dlss") >= 2 && !(drawn && tonumber(*drawn, mode) && mode == c.num("dlss")))
        rows.push_back(state("Using " + std::string(u.dlaa) + " instead: the world could not be drawn at this mode's size ("
            + *c.get("state_fallback") + ")."));
    rows.push_back(state(s == "on" ? (c.num("dlss") == 0 ? "Active for Path Tracing (its own DLSS mode)." : "Active.")
        : s == "making" ? "Starting (a few seconds the first time)." : s == "stalled"
        ? "Paused: its last frame was refused; the plain picture until it recovers." : s == "failed"
        ? "Failed (code " + c.str("state_dlss_code", "?") + ")." : ""));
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
        "FSR runs on any card, at 2x.").off(c.is("state_framegen_available", "no")).vr_why("Not in VR: use Spacewarp (the VR tab)"));
    rows.push_back(choice("framegen_by", "Frame Generator", { { 0, "Automatic (NVIDIA where it runs, else AMD)" }, { 1, "NVIDIA DLSS Frame Generation" },
        { 2, "AMD FSR Frame Generation" } }, "Who makes the frames. Automatic: NVIDIA's where it runs, else AMD's.")
        .indent(1).vr_why("Not in VR: use Spacewarp (the VR tab)"));
    if (!c.vr) {
        rows.push_back(state(c.is("state_framegen_available", "no") ? "Frame Generation is unavailable: " + c.str("state_framegen_why", "?") + "." : ""));
        const double most = c.num("state_framegen_most"), asked = c.num("framegen");
        std::string line;
        if (c.on("framegen")) {
            if (fg == "on") line = "Active (" + tostring(c.num("state_framegen_made", 1) + 1) + "x" + (fsr_fg ? ", AMD FSR)." : ").")
                + (most > 0 && asked > most ? (fsr_fg ? std::string(" AMD's makes 2x.") : " This card makes " + tostring(most + 1) + "x at most.") : "")
                + (c.is("state_framegen_vrr", "0") ? " No G-Sync on this screen: the frames follow its refresh." : "");
            else if (fg == "making") line = "Starting (a few seconds the first time).";
            else if (fg == "waiting") line = "Paused: no generated frame this frame (outside the game world, a diagnostic view, or the picture is changing).";
            else if (fg == "failed") line = "Failed (code " + c.str("state_framegen_code", "?") + "); showing the game's own frames.";
        }
        rows.push_back(state(line));
    }
    return rows;
}

std::vector<Row> sun(const C &c) {
    const bool on = c.on("sun"), own = c.on("sun") && c.on("sun_own");
    const std::string s = c.str("state_sun", "off");
    const double over = c.num("state_sun_overflow");
    return {
        toggle("sun", "Ray-Traced Sun & Moon Shadows", "Buildings, walls and hills cast real shadows from the sun and moon. "
            "Off: the game's original lighting, and every lighting tab with it.").part(GATE),
        state(s == "on" ? f("Active: %s objects near you cast shadows (%s shapes built).", c.str("state_sun_casters", "?").c_str(),
                c.str("state_sun_shapes", "?").c_str())
            : s == "waiting" ? "Paused this moment: " + c.str("state_sun_why", "") + "."
            : s == "unavailable" ? "Unavailable in the helper (code " + c.str("state_sun_code", "?") + ")."
            : s == "starting" ? "Starting." : ""),
        toggle("sun_cutouts", "Foliage & Fence Shadows", "Trees, bushes, grass, fences and grilles cast shadows too, through "
            "the gaps between their leaves and bars.").indent(1).off(!on),
        state(s == "on" && c.on("sun_cutouts") ? f("Of them %s trees, plants and fences%s.", c.str("state_sun_cutouts", "?").c_str(),
            over > 0 ? f(", %lld farther ones left out (the limit)", (long long)over).c_str() : "") : ""),
        slider("plant_self", "Foliage Self-Shadowing", 0, 100, PCT, 100, "How strongly a plant or fence shades itself. "
            "100%: every leaf shades the leaves behind it (half a bush in shade under a low sun). 0%: evenly lit, as the "
            "game drew it; it still casts its shadow on everything else.").indent(2).off(!own || !c.on("sun_cutouts")),
        toggle("sun_characters", "Character Shadows", "Players, NPCs and monsters are shaded by the shadows they stand in, "
            "and those on screen cast their own.").indent(1).off(!on),
        toggle("bodies_pixel", "Per-Pixel Character Lighting", "The sun and moon light characters at every pixel instead of "
            "at the corners of their polygons, so light flows smoothly across faces, arms and gear.")
            .indent(2).off(!on || !c.on("sun_characters")),
        toggle("sun_own", "Enhanced Sun & Moon Lighting", "XIris lights the scenery from the sun or moon's real direction, "
            "and a ray decides where its light reaches. Off: the game's sunlight with XIris shadows. Most lighting tabs "
            "need it.").indent(1).off(!on).part(GATE),
        state(c.is("state_sun_own", "unavailable") ? "Unavailable (the game's sunlight meanwhile; xiris.log says why)." : ""),
        // (with our own light on, Shadow Darkness sets the shade: the renderer holds the strength at 100 %)
        slider("sun_strength", "Shadow Strength", 0, 100, PCT, 100, "Only with Enhanced Sun & Moon Lighting off: how much "
            "of the game's sunlight a shadow takes away. 100%: all of it. With it on, Shadow Darkness (Shadows & AO) "
            "sets the shade.").indent(2).off(!on || c.on("sun_own")),
        choice("sun_rock", "Terrain Shading", { { 0, "Smooth" }, { 1, "Flat" } },
            "Low-poly rock and ground. Smooth keeps the game's rounded light where a face turns toward the light and fades "
            "it over a few degrees where it turns away. Flat: an exact shadow line, but every face shows, like a cut gem.")
            .indent(2).off(!own),
        slider("rock_soft", "Terrain Shadow Smoothing", 0, 100, PCT, 100, "Where a rock turns from the light, Smooth cuts "
            "the light face by face. Higher: the cut follows the rock's rounded shape, a soft fade across its faces.")
            .indent(3).off(!own || c.num("sun_rock") != 0).part("Partly: only at the edge of light and shade"),
        toggle("sun_layers", "No Fake Sunlight Under Roofs", "The game lays sunlit copies of stone over covered floors and "
            "walls to suggest daylight coming in. On: a ray decides whether the sun really reaches them. Only while "
            "Game's Daylight Layers (the Experimental tab) is on.").indent(1).off(!own || !c.on("sun_layers_drawn")),
        toggle("sun_all", "Sunlight in Covered Areas", "Covered streets, rooms and the characters in them get sun or moon "
            "light wherever a ray reaches them through an opening. Only where there is a real sun or moon, not in caves.")
            .indent(1).off(!own),
        slider("sun_tilt", "Sun & Moon Path Tilt", 0, 45, "%.0f degrees", 1, "The sun and moon cross the sky a little to "
            "the south: south walls lit, north walls in shade, shadows lean. 0: straight overhead, as in the game.")
            .indent(1).off(!own).step(5),
        slider("night", "Night Darkness", 0, 100, PCT, 100, "Outdoors, nights get darker from dusk and lighter again by "
            "morning, while lamps and torches keep their light. 0%: the game's nights.").indent(1).off(!own),
        heading("Shadow Edges"),
        toggle("sun_soft", "Soft Shadows", "A shadow's edge is sharp near what casts it and softer the farther away it "
            "is, as with real sunlight. Off: hard edges.").indent(1).off(!own),
        slider("sun_size", "Sun & Moon Size", 0.1, 2, "%.2f degrees", 1, "How wide the sun and moon are in the sky, which "
            "sets how soft shadow edges get. 0.53 is the real size.").indent(2).off(!own || !c.on("sun_soft")).step(0.05),
        heading("Dawn & Dusk"),
        toggle("sun_horizon", "Smooth Sunrise & Sunset", "Sunlight fades out as the sun sets and moonlight fades in as the "
            "moon rises, instead of switching at once at 06:00 and 18:00.").indent(1).off(!own),
        slider("sun_horizon_height", "Sunrise & Sunset Fade Angle", 2, 30, "%.0f degrees", 1, "How high above the horizon "
            "the fade starts. Higher: a longer, gentler dawn and dusk.").indent(2).off(!own || !c.on("sun_horizon")).step(1),
        heading("Surfaces"),
        slider("material_maps", "Material Maps", 0, 300, PCT, 100, "Surface detail from a material pack (none is included): "
            "stone, sand, wood and gear catch the sun, moon and lamps in their grain; with Path Tracing reflections, "
            "smooth spots reflect more than rough ones. Needs the pack in the \"materials\" folder beside XIris. 0%: off.")
            .indent(1).off(!own).step(10),
        state(c.num("material_maps") > 0 && c.has("state_materials") && !c.is("state_materials", "off")
            ? "Material maps: " + *c.get("state_materials") + "." : ""),
        state("Not shadowed yet: characters off screen, and indoor zones."),
    };
}

std::vector<Row> bounce(const C &c) {
    const bool b = !c.on("sun_bounce"), bl = !c.on("bounce_lamps"), ours = c.on("bounce_ours");
    const char *probes = "Partly: the light probes' share only";
    const std::string s = c.str("state_bounce", "off");
    return {
        toggle("sun_bounce", "Global Illumination (GI)", "Light bounces off what it lands on and lights what is around it: a "
            "sunlit wall brightens the shade opposite, light comes in through doorways, and the open sky lights only what "
            "can see it. It replaces the game's flat light.").part(GATE),
        state(c.on("sun_bounce") && s != "on" && s != "off" ? "GI: " + s + "." : ""),
        slider("bounce_strength", "GI Intensity", 0, 300, PCT, 100, "How bright the bounced light is. 100%: as measured.").indent(1).off(b),
        slider("bounce_sky", "Skylight Intensity", 0, 300, PCT, 100, "The light of the open sky, only where the sky can be "
            "seen. 100% makes open ground about as bright as the game draws it.").indent(1).off(b),
        slider("bounce_back", "Secondary Bounces", 0, 100, PCT, 100, "How much light carries on after its first bounce. 0%: "
            "one bounce only, darker rooms and deep shade.").indent(1).off(b),
        slider("bounce_colour", "Color Bleeding", 0, 100, PCT, 100, "How much bounced light takes the color of what it "
            "bounced off (red brick gives reddish light). 0%: plain grey light.").indent(1).off(b).part(probes),
        slider("bounce_speed", "GI Response Speed", 5, 100, PCT, 100, "How quickly bounced light follows a change (the sun "
            "moving, a cloud). 100%: at once.").indent(1).off(b).part(probes),
        toggle("bounce_lamps", "Lamps & Torches in GI", "Lamps and torches near you light the walls and floors the light "
            "probes see, so their light spreads into covered streets and corners. The nearest 32 at a time.")
            .indent(1).off(b).part(probes),
        state(c.on("sun_bounce") && !bl && s == "on"
            ? f("%lld lamps and torches near you light the probes.", (long long)c.num("state_bounce_lamps")) : ""),
        slider("bounce_lamp_strength", "Lamp GI Intensity", 0, 300, PCT, 100, "How strong lamp and torch light is in the "
            "probes. 100%: the game's own strength.").indent(2).off(b || bl).part(probes),
        heading("Ambient Light"),
        toggle("bounce_ours", "Ambient Light Through GI", "The game's own ambient light is no longer painted on the scenery: "
            "the light probes carry it, so it reaches into corners and changes smoothly through doorways. Path Tracing "
            "needs it.").off(b).part(GATE),
        slider("min_light", "Minimum Brightness", 0, 300, PCT, 100, "If nights, caves or dungeons are too dark: no place gets "
            "less light from all around than this share of the zone's ambient light. Sunlight and lamps are not touched. "
            "0%: XIris's light alone.").indent(1).off(b || !ours),
        slider("bounce_fill", "Indoor Ambient Fill", 0, 300, PCT, 100, "How much of the game's ambient light closed-in "
            "surfaces take. 100%: as the game gives it.").indent(1).off(b || !ours).part(probes),
        // (the renderer's older path, used only with Ambient Light Through GI off: look_effective)
        slider("bounce_floor", "Minimum Light (Older Mode)", 0, 100, PCT, 100, "Only with Ambient Light Through GI off: no "
            "place gets less light than this share of the game's flat light, so dark corners stay readable. With it on, "
            "Minimum Brightness does this.").indent(1).off(b || ours).part(probes),
        toggle("bounce_caves", "GI in Caves & Indoor Zones", "Only with Ambient Light Through GI off (with it on, GI runs "
            "everywhere): where a zone has no sun or moon, the probes hold lamp and torch light alone. Off: no GI there.")
            .indent(1).off(b || ours),
        heading("Characters"),
        slider("glow_light", "Character Self-Glow", 0, 100, PCT, 100, "Avatars, some trusts and monsters glow: the game keeps "
            "them bright at night and in shade. This much of that glow stays theirs. 0%: lit like everyone else."),
    };
}

std::vector<Row> shade(const C &c) {
    const bool ao = !c.on("ao");
    const char *traced_ao = "Path Tracing shades corners itself";   // (it keeps only Minimum Brightness's lift: nothing to see)
    return {
        slider("sun_darkness", "Shadow Darkness", -100, 100, "%+.0f%%", 100, "How dark the shade is on ground, rock, "
            "buildings and plants: cast shadows and faces turned from the light. Above 0% darker, below lighter.").step(10),
        slider("sun_characters_shade", "Character Shadow Darkness", 0, 100, "%.0f%% darker", 100, "How dark players, NPCs and "
            "monsters are where the sun doesn't reach them. The game keeps them about twice as bright as the ground "
            "there; about 50% matches the ground.").off(!c.on("sun_characters")).why("Path Tracing lights characters itself"),
        slider("paint_shade", "Baked Shading", 0, 100, PCT, 100, "How much of the shade the game painted into the "
            "scenery's corners stays under XIris's light, which shades corners itself. Lower takes that shade out and "
            "keeps the color."),
        button("Reset Shadow Darkness (0%, 0%)", "Sets Shadow Darkness and Character Shadow "
            "Darkness to 0%.", [](const Set &set, const Send &) {
            set("sun_darkness", "0.000");
            set("sun_characters_shade", "0.000");
        }),
        heading("Ambient Occlusion"),
        toggle("ao", "Ambient Occlusion (AO)", "Spots with little open space around them (where a wall meets the floor, under "
            "a ledge, at your feet) get less of the soft light from all around. Sunlight and lamp light are not touched; "
            "plants and fences don't count.").why(traced_ao),
        slider("ao_strength", "AO Intensity", 0, 100, PCT, 100, "How much of that light a fully closed-in spot loses.")
            .indent(1).off(ao).why(traced_ao),
        slider("ao_radius", "AO Radius", 0.25, 4, "%.2f units", 1, "How far away something still counts as closing a spot "
            "in. Small: thin lines in creases. Large: wide, soft shading.").indent(1).off(ao).why(traced_ao).step(0.25),
        toggle("ao_bodies", "Character AO", "Characters are shaded the same way: under hats and arms, between the legs. "
            "Needs Ray-Traced Local Lights and Local Lighting on Characters (Local Lights tab).")
            .indent(1).off(ao || !c.on("lamps_own") || !c.on("lamps_marked")).why("Path Tracing shades them itself"),
    };
}

std::vector<Row> lamps(const C &c) {
    const bool off = !c.on("lamps_own");
    return {
        toggle("lamps_own", "Ray-Traced Local Lights", "XIris works out each lamp's light at every point of the ground, "
            "walls and buildings, and a ray decides whether the lamp reaches it: lamp shadows, and light that fades out "
            "smoothly. Off: the game's lamp light, which shines through walls.").part(GATE),
        toggle("lamps_place", "Light at the Visible Flame", "The game hangs a lamp's light a unit or two below its flame. "
            "On: a light that belongs to a lamp you can see shines from the flame itself.").indent(1).off(off),
        toggle("lamps_add", "Add Missing Lamp Lights", "Many lamps and torches have no light in the game. On: each gets the "
            "light of its nearest lit twin, from its own flame.").indent(1).off(off),
        toggle("lamps_single", "One Light per Lamp", "A lamp that already has a game light within 4 units gets no second "
            "one (castle torches stand in pairs).").indent(2).off(off || !c.on("lamps_add")),
        toggle("lamps_body", "Lanterns Glow From Within", "A lantern's glass glows evenly with its own lamp's light, like a "
            "bulb, whichever way it faces. Its bracket and everything around it keep ordinary light.").indent(1).off(off),
        toggle("lamps_crystals", "Crystals Give Light", "Glowing crystals and Home Point crystals light what is around them: "
            "a soft blue light of their own where the game gives them none. Off: they only glow.").indent(1).off(off),
        toggle("lamps_windows", "Window Lights", "Lit windows that the game gives a light keep it. Off: those windows go "
            "dark. XIris adds no light to other windows.").indent(1).off(off),
        toggle("lamps_plants", "Glowing Plant Lights", "Glowing plants and mushrooms (Crawlers' Nest, Carpenters' Landing) "
            "that the game gives a light keep it. Off: they only glow.").indent(1).off(off),
        toggle("lamps_all", "All Lamps in View", "Every lamp and torch whose light comes within 300 units of you is lit (up "
            "to 512), so a lamp far down a street already shines. Off: only the nearest 32.").indent(1).off(off),
        toggle("lamps_indoors", "Original Lighting in Indoor Zones", "Only in zones with no sun or moon at all (a whole "
            "dungeon underground or indoors): their fixed light is kept as the game draws it, with XIris's lamps. A cave in "
            "an outdoor zone (Qufim Island's) is lit by the sun and moon and GI instead. Off: the fixed light is traced.")
            .indent(1).off(off).part("On: no Path Tracing in those zones"),
        slider("lamps_indoor_light", "Original Indoor Brightness", 0, 100, PCT, 100, "In zones with no sun or moon: how much "
            "of the game's fixed light the ground and walls keep. 100% as the game draws it, 0% only XIris's lamps. "
            "Characters always keep the game's light.").indent(2).off(off || !(c.on("lamps_indoors") || c.on("lamps_enclosed"))),
        state(c.on("lamps_indoors") && c.is("state_zone_sky", "1") ? "The two above don't work here: this zone has a sun "
            "and moon." : ""),
        toggle("lamps_marked", "Local Lighting on Characters & Foliage", "Characters, trees and fences take XIris's lamp "
            "light as the ground does, so someone in a lamp's shadow is not lit by it. Off: the game's lamp light on them.")
            .indent(1).off(off),
        slider("lamp_strength", "Local Light Intensity", 0, 300, PCT, 100, "100%: the game's own strength.").indent(1).off(off),
        slider("lamp_reach", "Local Light Range", 100, 400, PCT, 100, "How far a lamp's light carries. 100% fades out where "
            "the game stops it; higher lets it thin out farther away, as real light does.").indent(1).off(off),
        slider("lamp_size", "Light Source Size", 0, 1, "%.2f units", 1, "How wide a lamp is, which sets how soft its "
            "shadows are. 0: a point of light, hard edges.").indent(1).off(off).step(0.05),
        slider("lamps_far", "Light Effect Draw Distance", 100, 500, PCT, 100, "How far away the game keeps showing a lamp's "
            "flame, glow and crystal, and the glass they hang in (Port Jeuno's wall lanterns go out at about 25 units, "
            "the room in plain sight). 100%: the game's distances.").step(50),
        // A's fork: a light of your own, following the character (effect_lights.inl's personal_light_slot)
        heading("Your Own Light"),
        toggle("personal", "Personal Light", "A small lamp that follows your character and lights what is around you, with "
            "shadows, like a lantern you carry. Off at first.").indent(1).off(off),
        slider("personal_strength", "Personal Light Intensity", 0, 300, PCT, 100, "How bright it is. 100%: about as bright as "
            "a spell's light up close.").indent(2).off(off || !c.on("personal")).step(10),
        slider("personal_reach", "Personal Light Range", 2, 15, "%.1f units", 1, "How far its light carries.")
            .indent(2).off(off || !c.on("personal")).step(0.5),
        slider("personal_height", "Personal Light Height", 0.5, 4, "%.2f units", 1, "How far above your feet it hangs. About "
            "3: just over your head, like a lantern held high; lower: at the chest or the hand.")
            .indent(2).off(off || !c.on("personal")).step(0.25),
        choice("personal_colour", "Personal Light Colour", { { 0, "Lantern" }, { 1, "Candle" }, { 2, "Soft White" },
            { 3, "Moonlight" }, { 4, "Crystal" }, { 5, "Rose" } }, "The colour of its light.")
            .indent(2).off(off || !c.on("personal")),
        choice("personal_when", "Personal Light Shows", { { 0, "Always" }, { 1, "At Night & in Dark Zones" }, { 2, "At Night Only" } },
            "When it is lit. It fades in and out with dusk and dawn. Dark zones: dungeons, caves and indoor zones, wherever "
            "the game draws no sky.").indent(2).off(off || !c.on("personal")),
        slider("personal_flicker", "Personal Light Flicker", 0, 100, PCT, 100, "How much it wavers, as a candle flame does. "
            "0%: steady.").indent(2).off(off || !c.on("personal")).step(5),
        toggle("named", "Named Lights", "Lights on things named in xiris\\named-lights.txt beside XIris: portals, avatars, "
            "monsters. Edit that list to add your own (a name, a colour, intensity, range, height); XIris reads it again "
            "within a few seconds.").indent(1).off(off),
        toggle("target", "Target Light", "A small light at the feet of whatever you target, lighting the ground around it. "
            "It goes when you have no target. Off at first.").indent(1).off(off),
        slider("target_strength", "Target Light Intensity", 0, 300, PCT, 100, "How bright it is.")
            .indent(2).off(off || !c.on("target")).step(10),
        slider("target_reach", "Target Light Range", 2, 15, "%.1f units", 1, "How far its light carries.")
            .indent(2).off(off || !c.on("target")).step(0.5),
        slider("target_height", "Target Light Height", 0, 3, "%.2f units", 1, "How far above the target's feet it sits.")
            .indent(2).off(off || !c.on("target")).step(0.25),
        choice("target_colour", "Target Light Colour", { { 0, "Lantern" }, { 1, "Candle" }, { 2, "Soft White" },
            { 3, "Moonlight" }, { 4, "Crystal" }, { 5, "Rose" } }, "The colour of its light.")
            .indent(2).off(off || !c.on("target")),
        choice("target_glide", "Target Light Moves", { { 0, "Fade Across" }, { 1, "Glide Across" } }, "To a new target: fade "
            "out and in again there, or glide over to it.").indent(2).off(off || !c.on("target")),
        heading("Spells & Halos"),
        slider("spell_light", "Spell & Ability Lighting", 0, 300, PCT, 100, "Spells, job abilities, weapon skills and "
            "monster moves light what is around them, with shadows, while they show. 0%: none.").indent(1).off(off).step(25),
        slider("spell_reach", "Spell Light Range", 3, 15, "%.1f units", 1, "How far a spell's light carries.")
            .indent(2).off(off || c.num("spell_light") == 0).step(1),
        slider("spell_fade", "Spell Light Fade", 0, 5, "%.2f s", 1, "How long a spell's light takes to fade once its effect "
            "is gone. 0: it stops with the effect.").indent(2).off(off || c.num("spell_light") == 0).step(0.1),   // (A's fork)
        slider("halos", "Light Halos", 0, 100, PCT, 100, "A soft glow in the air around each lamp and torch, stronger in "
            "ground mist.").indent(1).off(off),
    };
}

std::vector<Row> traced(const C &c) {
    const bool off = !c.on("traced"), shine = c.num("traced_shine") > 0;
    const std::string *s = c.get("state_traced");
    const Upscaler u = upscaler_of(c);
    return {
        toggle("traced", "Path Tracing", "Every pixel sends rays each frame (sun or moon, lamps, sky, bounced light); Ray "
            "Reconstruction (DLSS) or XIris's grain filter (FSR) removes the grain. The most demanding lighting. Needs "
            "Enhanced Sun & Moon Lighting, GI, Ambient Light Through GI, Ray-Traced Local Lights and an upscaling mode."),
        state(c.on("traced") && s && *s != "on" && *s != "off" ? "Not running: " + *s + "." : ""),
        choice("traced_dlss", "Path Tracing Upscaling Mode", { { 0, "Same as Upscaling Tab" }, { 1, u.dlaa }, { 2, "Quality" },
            { 3, "Balanced" }, { 4, "Performance" } }, std::string("The upscaling mode while path tracing runs; a mode here also lets it "
            "run with the Upscaling tab Off. Removing the grain costs far more at full size: Quality is about twice as fast as ")
            + u.dlaa + ".").indent(1).off(off).vr_why("In VR: the VR tab's upscaling mode"),
        choice("traced_bounces", "Light Bounces", { { 1, "1 (Least Grain)" }, { 2, "2 Bounces" }, { 3, "3 Bounces" } },
            "How many bounces are traced ray by ray before the light probes take over. More: finer bounced light, more "
            "grain and cost. Leaves, grass and fences use the probes alone, so they stay steady as you move.")
            .indent(1).off(off),
        slider("traced_characters", "Character Brightness", 50, 300, PCT, 100, "How much of the traced light characters "
            "take. 130% keeps them as bright as without path tracing.").indent(1).off(off),
        choice("traced_lamps", "Local Light Sampling", { { 0, "Every Lamp in Range" }, { 1, "1 per Pixel" },
            { 2, "2 per Pixel" } }, "Per pixel: each pixel traces one or two lamps, picked by how much light they would "
            "give, so the cost no longer grows with the number of lamps.").indent(1).off(off),
        choice("traced_preset", "Ray Reconstruction Model", { { 0, "NVIDIA Default" }, { 1, "Preset D" }, { 2, "Preset E" },
            { 3, "Preset F" } }, "Which NVIDIA Ray Reconstruction model removes the grain (DLSS only). A change takes a moment.")
            .indent(1).off(off || u.fsr),
        toggle("traced_regen", "AMD Ray Regeneration", "With FSR: AMD's own grain remover in place of XIris's, on Radeon "
            "RX 9000 cards and newer (Windows 11). Not yet tested on such a card.").indent(1).off(off || !u.fsr),
        state(c.on("traced") && u.fsr && c.on("traced_regen") && c.is("state_regen", "unavailable")
            ? "AMD Ray Regeneration does not run here: XIris's grain filter instead." : ""),
        heading("Sky"),
        slider("traced_sky", "Directional Skylight", 0, 100, PCT, 100, "The sky lights by direction: toward the horizon in "
            "the color of the game's haze. 0%: one color for the whole sky.").indent(1).off(off),
        toggle("traced_dome", "Use the Game's Sky Colors", "The sky's light takes the colors of the sky the game draws, "
            "for the hour and the weather.").indent(2).off(off || c.num("traced_sky") == 0),
        heading("Reflections"),
        slider("traced_shine", "Reflection Strength", 0, 100, PCT, 100, "The scenery reflects what is around it. 0%: matte, "
            "as the game draws it.").indent(1).off(off),
        slider("traced_rough", "Surface Roughness", 5, 100, PCT, 100, "How blurred reflections are: 5% a mirror, 100% matte.")
            .indent(2).off(off || !shine),
        toggle("traced_surfaces", "Reflections by Surface", "Floors take the full strength, walls a quarter, grass and moss "
            "none, and dark surfaces more than pale ones. Off: every surface alike.").indent(2).off(off || !shine),
        slider("traced_water", "Water Reflections", 0, 100, PCT, 100, "Water reflects the sky, the shore and buildings, more "
            "the flatter you look across it. So far only in zones built with water planes (Bastok Markets).").indent(1).off(off),
        toggle("traced_screen", "Detailed Characters in Reflections", "Reflections show characters with their own textures "
            "and gear, and lantern flares and spell glows. Off: a character as a figure in one color.")
            .indent(2).off(off || (!shine && c.num("traced_water") == 0)),
    };
}

std::vector<Row> effects(const C &c) {
    return {
        toggle("shafts", "Volumetric Lighting", "The air glows where the sun or moon reaches it and stays dark behind what "
            "blocks it: light shafts through trees, arches and gaps. Not in caves or rooms with fixed light."),
        slider("shaft_strength", "Volumetric Intensity", 0, 200, PCT, 100, "How much the lit air glows.").indent(1).off(!c.on("shafts")).step(10),
        slider("mist", "Ground Mist", 0, 100, PCT, 100, "Low-lying mist in the zone's own fog color, thicker below you and "
            "brighter toward the sun. 0%: none."),
        slider("air_fog", "Weather-Based Fog", 0, 100, PCT, 100, "How thick the air is for Volumetric Lighting and Ground "
            "Mist: at 100% it follows the game's fog (thick on a foggy day). 0%: the same air everywhere."),
        slider("streaks", "God Rays", 0, 100, PCT, 100, "The bright sky near the sun streaks out past roof edges and through "
            "branches. Only with the sun in front of you (a screen effect, apart from Volumetric Lighting)."),
        choice("glows", "Distant Glows", { { 0, "Hidden" }, { 1, "Shown" } }, "The orange light the game draws around far "
            "houses and towers (Jeuno's residential area): big flat cards turned to the screen, so each swings through "
            "the buildings as you turn the camera. Hidden: not drawn. Small glows (flames, sparks, spells) never change."),
        toggle("glows_still", "Stabilize Distant Glows", "Each big card faces your character instead, at the lean it has "
            "from the usual camera height, so its light holds still. Off: as the game draws them.")
            .indent(1).off(c.num("glows") == 0).vr_why("Not in VR: each eye turns them to itself"),
        toggle("lamp_halos", "Lamp Glow Cards", "The game's flat orange glow around lamps and torches: a card turned to "
            "face the camera, so it swings as you turn. Off: only the lamp's own light and flame. Needs Ray-Traced Local "
            "Lights (without them, the cards are all the light a lamp has).").off(!c.on("lamps_own")),
        toggle("gear_shine", "PS2-Style Gear Shine", "Reflective gear (plate, helmets) shines as the PS2 drew it. Off: the "
            "PC game's own, which adds half.").part("Partly: only in reflections"),
        heading("Cel Shading"),
        toggle("cel", "Cel Shading (Toon)", "A drawn look: inked outlines and light painted in flat tones. Off: none of "
            "it, whatever the settings below. Menus and names are not affected.").vr_why(CEL_VR),
        slider("cel_outline", "Outline Strength", 0, 100, PCT, 100, "Inked lines around characters, buildings and scenery. "
            "100%: bold black lines. Lower: finer, lighter lines. 0%: no outlines.").vr_why(CEL_VR).off(!c.on("cel")),
        slider("cel_width", "Outline Width", 0.5, 4, "%.1f", 1, "How thick the lines are at 100%. They grow with the "
            "window, so a width looks the same at 1080p and 4K. Characters keep the full width; folds in the ground "
            "and far shapes get finer lines.").vr_why(CEL_VR).off(!c.on("cel") || !c.on("cel_outline")).step(0.25),
        slider("cel_detail", "Detail Lines", 0, 100, PCT, 100, "Finer lines where a surface folds: ledges, door "
            "frames, armour plates, crests in the ground. 0%: outer shapes only.")
            .vr_why(CEL_VR).off(!c.on("cel") || !c.on("cel_outline")),
        slider("cel_fade", "Line Distance", 0, 200, "%.0f", 1, "Beyond this distance lines thin out, so far trees "
            "and crowds are not covered in them. Lower: they thin out nearer. 200: never.")
            .vr_why(CEL_VR).off(!c.on("cel") || !c.on("cel_outline")).step(5),
        slider("cel_shade", "Flat Shading", 0, 100, PCT, 100, "Light and shade painted in a few flat tones, like a cel. "
            "Textures and the sky are not affected. 0%: the normal shading.").vr_why(CEL_VR).off(!c.on("cel")),
        slider("cel_tones", "Shading Tones", 2, 8, "%.0f", 1, "How many tones from dark to light. Fewer: flatter and "
            "bolder. More: closer to the normal picture.").vr_why(CEL_VR).off(!c.on("cel") || !c.on("cel_shade")).step(1),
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
        "deeper the more closed in. There Indoor Ambient Fill adds the game's own light.",
    "Path-Traced Reference: traced all the way from every pixel; hold the camera still and it clears up.",
    "Generated Frames Only: only frame generation's made frames, each halfway between two real ones.",
};
std::vector<Row> checks(const C &c) {
    const std::string on = c.str("check_on", ""), off = c.str("check_off", "");
    // (what Turn All Diagnostics Off puts back, from the values as they are now)
    std::vector<const char *> to_off, to_on;
    for (const char *k : { "lamps_balls", "material_check", "sun_stage", "sun_run" }) if (c.on(k)) to_off.push_back(k);
    for (const char *k : { "sun_tuning", "scenery_paint", "characters_ambient" }) if (c.num(k) == 0) to_on.push_back(k);
    R view = row(Kind::View, "view", "Lighting View", "In place of the picture: one view of "
        "how XIris draws it. One view at a time: choosing one here, a Path Tracing View or AO Only sets the others back "
        "to normal. The line below says what the chosen one shows. Path tracing pauses under every view but GI Only.");
    view.items = VIEWS;
    const char *shows = at(VIEW_KEYS, 1, c.num("view"));
    const std::string *stage = c.get("state_sun_stage");
    return {
        state("For comparing: not saved, back to normal at every start. Each check turns on what it needs while it shows "
            "(your settings are kept), and puts it back when it is off."),
        state(on != "" ? "Turned on while it shows: " + on + "." : ""),
        state(off != "" ? "Turned off while it shows: " + off + "." : ""),
        button("Turn All Diagnostics Off", "Every view, overlay and comparison on this tab back to "
            "normal, the held hour and the sped-up day too.", [to_off, to_on](const Set &set, const Send &send) {
            send("view off");   // (the Path Tracing View and AO Only with it: one view at a time)
            for (const char *k : to_off) set(k, "0");
            for (const char *k : to_on) set(k, "1");
        }),
        view.check().vr_note("In VR, Path-Traced Reference, Motion Error and Generated Frames Only are not drawn"),
        state(shows ? shows : ""),
        choice("traced_view", "Path Tracing View", { { 0, "Normal Picture" }, { 1, "Direct Light" }, { 2, "Indirect Light" },
            { 3, "Minimum Brightness Share" }, { 4, "Probe Light per Pixel" }, { 5, "Albedo (Surface Color)" },
            { 6, "Surface Normals" } }, "One part of the path-traced light alone. Turns on Path Tracing, and what it needs, "
            "while it shows.").check(),
        toggle("ao_view", "AO Only", "Ambient occlusion by itself on white, to see where it falls. Path tracing (which "
            "shades corners itself) is off while it shows.").check(),
        toggle("lamps_balls", "Show Light Sources", "Every lamp light near you as a ball of its color, where its light comes "
            "from, through walls too. Dark rim: the game's light; white rim: moved to the visible flame; green rim: added by XIris.")
            .check(),
        toggle("material_check", "Material Map Coverage", "Green over scenery whose texture has material maps, red where the "
            "pack has none for it (an HD pack's texture without a names file, or one the pack never had). Works with "
            "Material Maps at 0% too.").check(),
        heading("Time of Day"),
        toggle("sun_stage", "Hold Sun & Moon at an Hour", "The sun and moon, the light's color, the fog, the sky and the "
            "lamps that light at night as at the hour below, whatever the game's clock says. NPCs and everything else keep "
            "the game's time.").check(),
        slider("sun_hour", "Hour", 0, 24, "%.2f h", 1, "The hour held, or the one a running day starts from: 0 to 24 (18.5 is "
            "18:30). Dawn is near 6, dusk near 18.").indent(1).off(!(c.on("sun_stage") || c.on("sun_run"))).step(0.25).check(),
        toggle("sun_run", "Speed Up the Day", "From the hour above, the sun and moon, the light's color, the fog, the "
            "sky and the lamps that light at night go through a whole day in the minutes below, round and round until turned off. For filming; the "
            "game's clock is untouched.").check(),
        slider("sun_day_minutes", "Minutes for a Whole Day", 0.25, 10, "%.2f min", 1, "How many real minutes a whole day "
            "takes: 1 is a day each minute. Can be changed while it runs. (The game's own day is 57.6 minutes.)")
            .indent(1).off(!c.on("sun_run")).step(0.25).check(),
        state(stage && stage->compare(0, 11, "unavailable") == 0 ? "Unavailable " + stage->substr(std::min<size_t>(12, stage->size())) + "." : ""),
        heading("Compare Lighting"),
        toggle("sun_tuning", "Apply My Shadow Darkness", "Off shows Shadow Darkness and Character Shadow Darkness at 0% for "
            "comparing; your values are kept.").check(),
        toggle("scenery_paint", "Show Baked Shading", "Off: the shade painted into the scenery's corners is taken out "
            "entirely.").check(),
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
            "four, and Volumetric Lighting takes half its steps: faster. 0: every pixel in full.").step(5),
        toggle("vr_spacewarp", "Spacewarp", "A new picture at every headset refresh, also between the game's frames: the "
            "last one moved to where your head is and the world carried along its own motion, so turning, walking and "
            "moving characters glide."),
        slider("headset_scale", "VR Render Scale", 25, 150, PCT, 100, "The headset's image resolution compared with "
            "SteamVR's recommended size. Applied when the headset program restarts (the button below).").headset().step(5),
        button("Restart Headset Program", "Applies VR Render Scale: the headset goes black for a "
            "moment, the game keeps running.", [](const Set &set, const Send &) { set("headset_restart", "1"); }).headset().indent(1),
        heading("Menu Panel"),
        slider("headset_ui_dist", "Menu Distance", 0.5, 5, "%.2f m", 1, "How far in front of you the game's menus hang.")
            .headset().indent(1).step(0.25),
        slider("headset_ui_size", "Menu Size", 20, 140, "%.0f degrees", 1, "How wide the menus are, as an angle of your view.")
            .headset().indent(1).step(5),
        slider("headset_ui_down", "Menu Vertical Offset", -60, 60, "%.0f degrees", 1, "How far below straight ahead the menus hang "
            "(below 0: above it).").headset().indent(1).step(5),
        slider("headset_menu_width", "Menu Resolution Width", 640, 7680, "%.0f pixels", 1, "The game's menu resolution, from "
            "the next game start (when your launch profile takes it).").headset().indent(1).step(160),
        slider("headset_menu_height", "Menu Resolution Height", 480, 4320, "%.0f pixels", 1, "As the width: from the next game start.")
            .headset().indent(1).step(90),
        heading("Names & Target"),
        slider("headset_labelscale", "Nameplate Size", 0.25, 3, "%.2f x", 1, "The names over characters.").headset().indent(1).step(0.25),
        slider("headset_cursorscale", "Target Cursor Size", 0.25, 3, "%.2f x", 1, "The arrow over your target.").headset().indent(1).step(0.25),
        heading("Camera & Comfort"),
        toggle("headset_level", "Keep Horizon Level", "The game's camera no longer tips up and down: the horizon stays level.").headset(),
        toggle("headset_follow", "Camera Follows Head", "The game turns its camera with your head, so it also draws what you "
            "turn toward.").headset(),
        button("Recenter View", "Straight ahead becomes the way you face now (also /xiris recenter).",
            [](const Set &set, const Send &) { set("headset_recenter", "1"); }).headset(),
    };
}

// Settings still being tried: they change how XIris draws, and are kept between starts.
std::vector<Row> experimental(const C &) {
    return {
        toggle("sun_layers_drawn", "Game's Daylight Layers", "The game lays see-through sunlit copies over some stone "
            "to fake daylight. Over XIris's own light they show as seams, bright patches and pale decals. Off (at "
            "first start): not drawn, so XIris's own light alone lights the stone under them. On: drawn, as before."),
    };
}
}

double num(const Values &v, const std::string &key) {
    const std::string *s = find(v, key);
    return s ? number_or(*s, 0) : 0;
}

// The tabs: the word that opens each (/xiris <word>) and its title. The words stay as they were, so old shortcuts work;
// tab_of adds the new names' words.
const std::vector<Tab> &tabs() {
    static const std::vector<Tab> list = { { "display", "Display" }, { "dlss", "Upscaling" }, { "sun", "Sun & Moon" }, { "bounce", "GI" },
        { "shade", "Shadows & AO" }, { "lamps", "Local Lights" }, { "traced", "Path Tracing" }, { "effects", "Effects" },
        { "experimental", "Experimental" }, { "checks", "Diagnostics" }, { "vr", "VR", true } };
    return list;
}
int tab_of(const std::string &word) {
    static const std::unordered_map<std::string, std::string> words = { { "upscaling", "dlss" }, { "fsr", "dlss" }, { "gi", "bounce" },
        { "shadows", "shade" }, { "ao", "shade" }, { "lights", "lamps" }, { "pathtracing", "traced" }, { "pt", "traced" },
        { "diagnostics", "checks" } };
    const auto w = words.find(word);
    const std::string &name = w == words.end() ? word : w->second;
    for (size_t i = 0; i < tabs().size(); ++i)
        if (tabs()[i].word == name) return int(i);
    return -1;
}

std::vector<Row> rows(const std::string &tab, const Values &v) {
    static const std::unordered_map<std::string, std::vector<Row> (*)(const C &)> build = { { "display", display }, { "dlss", dlss },
        { "sun", sun }, { "bounce", bounce }, { "shade", shade }, { "lamps", lamps }, { "traced", traced }, { "effects", effects },
        { "experimental", experimental }, { "checks", checks }, { "vr", vr } };
    const auto b = build.find(tab);
    if (b == build.end()) return {};
    const C c{ v, is(v, "state_vr", "1"), is(v, "state_traced", "on") };
    std::vector<Row> list = b->second(c), out;
    const bool lit = c.on("sun") && c.on("sun_own");
    const bool no_rt = c.is("state_rt", "no") && tab != "display" && tab != "dlss" && tab != "vr";
    const bool away = tab == "vr" && !c.vr;   // (the VR tab outside the headset: shown, greyed)
    // Tabs whose rows all need our own sun and moon light (the lighting): greyed, with a line saying so, while it is off.
    // (Not the diagnostics: a view left on must always be switchable back.)
    const bool needs_own = tab == "bounce" || tab == "shade" || tab == "lamps" || tab == "traced" || tab == "effects" || tab == "experimental";
    if (no_rt) list.insert(list.begin(), state("Ray tracing is unavailable: " + c.str("state_rt_why", "?") + ". The game's original lighting is used."));
    else if (needs_own && !lit) list.insert(list.begin(), state("Needs Ray-Traced Sun & Moon Shadows and Enhanced Sun & Moon Lighting (the Sun & Moon tab)."));
    else if (away) list.insert(list.begin(), state("VR only: start XIris VR to use these."));
    for (Row &r : list) {
        if (r.kind == Kind::State && r.label.empty()) continue;
        // (in the headset: what it turns off greyed, with why on its line; the headset's own settings need the renderer's)
        r.off = r.off || no_rt || (needs_own && !lit) || (c.pt && !r.why.empty()) || away ||
            (r.headset && !c.is("headset_ready", "1")) || (c.vr && !r.vr_why.empty());
        if (c.vr && !r.vr_why.empty()) r.note = r.vr_why;
        else if (c.pt && !r.why.empty()) r.note = r.why;
        else if (c.pt && !r.part.empty()) r.note = r.part;
        if (c.vr && !r.vr_note.empty()) r.note = r.vr_note;
        out.push_back(std::move(r));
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
    static const std::vector<std::string> list = { "look", "preset", "world", "vsync", "fps_limit", "fps_background", "cutscene_speed",
        "detail", "aniso", "sharpen", "cel", "cel_outline", "cel_width", "cel_detail", "cel_fade", "cel_shade", "cel_tones", "sun_cutouts",
        "sun_characters", "sun_rock", "rock_soft",
        "plant_self", "sun_layers", "sun_layers_drawn", "sun_all", "sun_size", "sun_soft", "sun_horizon_height", "sun_horizon", "sun_tilt", "night",
        "bounce_strength", "bounce_sky", "bounce_back", "bounce_colour", "bounce_floor", "bounce_speed", "bounce_lamp_strength", "bounce_lamps",
        "bounce_caves",
        "bounce_fill", "min_light", "glow_light", "bounce_ours", "sun_bounce", "lamp_strength", "lamp_reach", "lamp_size", "lamps_far",
        "lamps_place", "lamps_add", "lamps_body", "lamps_single", "lamps_plants", "lamps_crystals", "lamps_windows", "lamps_all",
        "lamps_indoor_light", "lamps_indoors", "lamps_marked", "lamps_own", "ao_strength", "ao_radius", "ao_bodies", "bodies_pixel", "dlss_effects",
        "traced_bounces", "traced_characters", "traced_lamps", "traced_preset", "traced_shine", "traced_rough", "traced_sky",
        "traced_dlss", "traced", "spell_light", "spell_reach", "personal_strength", "personal_reach", "personal_height",
        "personal_colour", "personal_when", "personal", "target_strength", "target_reach", "target_height", "target_colour", "target_glide",
        "target", "spell_fade", "personal_flicker", "named", "paint_shade", "air_fog", "streaks", "halos", "mist", "gear_shine",
        "traced_dome", "traced_surfaces", "traced_screen", "traced_water", "traced_regen", "material_maps", "ao", "shaft_strength", "shafts",
        "glows_still", "glows", "lamp_halos", "sun_own",
        "sun_strength", "sun_darkness", "sun_characters_shade", "sun", "upscaler", "dlss", "vr_dlss", "vr_edge", "vr_spacewarp", "framegen_by",
        "framegen", "show_fps", "panel_size" };
    return list;
}
bool remembered(const std::string &key) { return std::find(order().begin(), order().end(), key) != order().end(); }
bool local(const std::string &key) { return key == "show_fps" || key == "panel_size"; }   // the FPS counter (/xiris fps), the panel's size
std::string local_start(const std::string &key) { return key == "panel_size" ? "100" : "0"; }

const Headset *headset(const std::string &key) {
    static const std::unordered_map<std::string, Headset> list = { { "headset_ui_dist", { "ui_dist", false } },
        { "headset_ui_size", { "ui_size", false } }, { "headset_ui_down", { "ui_down", false } },
        { "headset_labelscale", { "labelscale", false } }, { "headset_cursorscale", { "cursorscale", false } },
        { "headset_level", { "level", true } }, { "headset_follow", { "follow", true } }, { "headset_scale", { "scale", false } },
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
        return "Ray-traced lighting and upscaling have stopped: xiris-helper.exe is not in the xiris folder beside d3d8.dll. "
            "Copy that folder there from the XIris download (or restore the file if your antivirus removed it), then press "
            "Restart Lighting & Upscaling.";
    if (is(v, "state_helper_why", "other version")) {
        restart = false;
        return "Ray-traced lighting and upscaling have stopped: xiris-helper.exe and d3d8.dll are from different XIris "
            "versions. Close the game, copy both from one download, and start it again.";
    }
    return "Ray-traced lighting and upscaling have stopped. They restart by themselves within a minute.";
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
