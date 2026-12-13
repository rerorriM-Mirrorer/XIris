// Offline test of the settings panel (src/native/panel): its tabs and rows, and on a stand-in renderer what it sends at
// login (only what is not so already), at a switch of character, what it saves and what it brings over from an add-on's
// folder. Every tab is drawn once with ImGui (no picture: its textures are only marked made).
#include "panel/panel.hpp"
#include "panel/panel_i18n.hpp"
#include "panel/panel_rows.hpp"
#include "look_settings.hpp"   // (DLSS 5's tops: the sliders stop where the renderer does)
#include "imgui.h"
#include <windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

static std::vector<std::string> log_lines;
namespace xi12 {
void log(const char *fmt, ...) {
    char buf[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(buf, sizeof buf, fmt, a);
    va_end(a);
    log_lines.emplace_back(buf);
}
}
namespace xi12::native { void look_settings_panel(int (*)(const char *)) {} }

// The stand-in renderer: its values, and every line it is sent ("defaults" puts the start values back). Of the quality
// presets it has the sun's switch and one value they set (lamps_far), as look_preset does: Off only switches the sun off.
static std::map<std::string, std::string> start_values = { { "dlss", "0" }, { "sharpen", "0.500" }, { "aniso", "16" }, { "world", "1" },
    { "sun", "0" }, { "lamps_far", "2" }, { "preset_keys", "sun,lamps_far" } };
static std::map<std::string, std::string> renderer = start_values;
static std::vector<std::string> sent;
static const std::vector<std::string> preset_far = { "1", "2", "3", "5" }, preset_names = { "low", "medium", "high", "ultra" };
extern "C" int __cdecl xi12_look_command(const char *line) {
    sent.push_back(line);
    const std::string s = line;
    if (s == "defaults") renderer = start_values;
    for (size_t i = 0; i < preset_names.size(); ++i)
        if (s == "preset " + preset_names[i]) renderer["sun"] = "1", renderer["lamps_far"] = preset_far[i];
    if (s == "sun on" || s == "sun off" || s == "preset off") renderer["sun"] = s == "sun on" ? "1" : "0";
    return 1;
}
extern "C" unsigned __cdecl xi12_look_values(char *out, unsigned size) {
    const auto level = std::find(preset_far.begin(), preset_far.end(), renderer["lamps_far"]) - preset_far.begin() + 1;
    std::string s = "format=1\nready=1\npreset=" + std::to_string(int(level)) + "\n";
    for (const auto &[k, v] : renderer) s += k + "=" + v + "\n";
    const size_t n = (std::min)(s.size(), size_t(size) - 1);
    std::memcpy(out, s.data(), n);
    out[n] = 0;
    return unsigned(s.size());
}

static std::string read(const std::filesystem::path &p) {   // (without the line ends' \r: the panel writes text files)
    std::string s;
    if (FILE *f = _wfopen(p.c_str(), L"rb")) {
        char b[4096];
        for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) s.append(b, n);
        fclose(f);
    }
    s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
    return s;
}
static void write(const std::filesystem::path &p, const char *s) {
    std::filesystem::create_directories(p.parent_path());
    if (FILE *f = _wfopen(p.c_str(), L"wb")) { fputs(s, f); fclose(f); }
}
// Every page of rows: over the tabs, each tab but the lighting one, and the lighting tab's own.
static std::vector<std::string> pages() {
    std::vector<std::string> list = { "top" };
    for (const xi12::panel::Tab &t : xi12::panel::tabs()) if (t.word != "lighting") list.push_back(t.word);
    for (const xi12::panel::Tab &t : xi12::panel::subtabs()) list.push_back(t.word);
    list.push_back("effect_lights");   // (Effect Lighting's own window)
    return list;
}
static ImDrawData *frame() {
    ImDrawData *d = xi12::panel::frame(1920, 1080);
    if (d && d->Textures)   // (the device's part: made, or let go)
        for (ImTextureData *t : *d->Textures) {
            if (t->Status == ImTextureStatus_WantCreate || t->Status == ImTextureStatus_WantUpdates) { t->SetTexID(1); t->SetStatus(ImTextureStatus_OK); }
            else if (t->Status == ImTextureStatus_WantDestroy) { t->SetTexID(ImTextureID_Invalid); t->SetStatus(ImTextureStatus_Destroyed); }
        }
    return d;
}

int main() {
    using namespace xi12::panel;
    unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL %d: %s\n", __LINE__, #x); return 1; } } while (0)
    // The tabs and rows: every tab's labels are each drawn once (ImGui tells rows apart by them), in flat and in VR.
    CHECK(tabs().size() == 7 && tabs().back().vr && tabs()[0].word == "display" && tabs()[1].word == "lighting" && subtabs().size() == 5);
    int sub = -1, sub2 = -1;
    CHECK(tab_of("pt", &sub) == 1 && sub == 4 && tab_of("traced", &sub2) == 1 && sub2 == 4 && tab_of("nothing") == -1);
    CHECK(tab_of("sun", &sub) == 1 && sub == 0 && tab_of("ao", &sub) == 1 && sub == 1 && tab_of("display", &sub) == 0 && sub == -1);
    CHECK(local("show_fps") && remembered("show_fps") && !remembered("headset_level") && command("nothing", "1").empty());
    CHECK(headset("headset_level") && headset_line("headset_level", "1") == "level 1" && headset_actions("headset_recenter"));
    CHECK(headset("headset_zoom") && headset_line("headset_zoom", "0") == "zoom 0");
    // A settings code: the look only, never this PC's own; a post's added spaces and line breaks are dropped.
    {
        const std::unordered_map<std::string, std::string> s = { { "sharpen", "0.1" }, { "dlss", "3" }, { "framegen", "1" },
            { "vsync", "1" }, { "panel_size", "120" }, { "preset", "4" } };
        const std::string code = to_code(s, 3);
        CHECK(code == "XIris:format=3;preset=4;sharpen=0.1");
        CHECK(from_code("Try this: " + code.substr(0, 20) + "\r\n " + code.substr(20)) == "format=3\npreset=4\nsharpen=0.1\n");
        CHECK(from_code("XIris:format=3;dlss=4;vsync=0;bogus=1;sharpen") == "format=3\n");
        CHECK(from_code("format=3;preset=4").empty() && from_code("XIris:preset=4").empty() && from_code("").empty());
        CHECK(shared("sharpen") && !shared("framegen_by") && !shared("show_fps") && !shared("headset_level"));
        // Copy From (and a code): the other character's look; this one's DLSS, frame generation and panel stay its own.
        const auto took = look_from({ { "sharpen", "0.1" }, { "dlss", "3" }, { "framegen", "1" }, { "preset", "4" } },
                                    { { "sharpen", "0.5" }, { "dlss", "1" }, { "panel_size", "120" } });
        CHECK(took == (std::unordered_map<std::string, std::string>{ { "sharpen", "0.1" }, { "preset", "4" }, { "dlss", "1" }, { "panel_size", "120" } }));
    }
    // Every setting on the Experimental tab travels in a settings code (a check and a state line are no settings): a new
    // row whose setting is not remembered, or is left out of a code, fails here. A setting that is this PC's own on
    // purpose is named in `pc_only`: HDR's switch and its two brightness values, which describe the player's screen.
    // Those three stay out of a code made here and are dropped from one pasted in, so an import leaves them alone;
    // HDR's two look dials travel.
    {
        const std::vector<std::string> pc_only = { "hdr", "hdr_white", "hdr_peak" };
        CHECK(!shared("hdr") && !shared("hdr_white") && !shared("hdr_peak") && shared("hdr_sun") && shared("hdr_sky") &&
              remembered("hdr") && remembered("hdr_white") && remembered("hdr_peak"));
        CHECK(to_code({ { "hdr", "1" }, { "hdr_white", "300" }, { "hdr_peak", "1000" }, { "hdr_sun", "1.5" }, { "hdr_sky", "2" } }, 3) ==
              "XIris:format=3;hdr_sun=1.5;hdr_sky=2");
        CHECK(from_code("XIris:format=3;hdr=1;hdr_white=300;hdr_peak=1000;hdr_sun=1.5;dlss5=1;dlss5_passes=2") ==
              "format=3\nhdr_sun=1.5\ndlss5=1\ndlss5_passes=2\n");
        Values all;
        unsigned seen = 0;
        for (const Row &r : rows("experimental", all)) {
            if (r.key.empty() || r.check || r.kind == Kind::State || r.kind == Kind::Heading || r.kind == Kind::Button) continue;
            ++seen;
            const bool own = std::find(pc_only.begin(), pc_only.end(), r.key) != pc_only.end();
            const std::string code = to_code({ { r.key, "1" } }, 3);
            const bool in_code = code.find(";" + r.key + "=1") != std::string::npos && from_code(code).find(r.key + "=1\n") != std::string::npos;
            if (shared(r.key) == own || in_code == own) {
                std::printf("FAIL %d: the Experimental setting %s is %s a settings code\n", __LINE__, r.key.c_str(), own ? "in" : "missing from");
                return 1;
            }
            ++checks;
        }
        CHECK(seen >= 27);   // HDR's five, Flame-First Lamps, Water, DLSS 5 and its nineteen
    }
    for (const char *vr : { "0", "1" })
        for (const char *traced : { "0", "1" })
            for (const std::string &page : pages()) {
                Values v = { { "ready", "1" }, { "state_vr", vr }, { "headset_ready", "1" }, { "sun", "1" }, { "traced", traced } };
                std::set<std::string> labels;
                for (const Row &r : rows(page, v))
                    if (r.kind != Kind::State && r.kind != Kind::Heading && r.kind != Kind::Modes && r.kind != Kind::View)
                        CHECK(labels.insert(r.label).second);
            }
    // The lighting chosen: from the switches, and the switches it sets.
    CHECK(lighting({}) == 0 && lighting({ { "sun", "1" } }) == 2 && lighting({ { "sun", "1" }, { "sun_maps", "1" } }) == 1);
    CHECK(lighting({ { "sun", "1" }, { "traced", "1" } }) == 3 && lighting({ { "traced", "1" } }) == 0 &&
          lighting({ { "sun", "1" }, { "sun_maps", "1" }, { "traced", "1" } }) == 1);
    for (int m = 0; m < 4; ++m) {
        Values v = { { "sun_maps", "1" }, { "traced", "1" }, { "sun", "1" } };
        for (const auto &[k, x] : lighting_keys(m)) v[k] = x;
        CHECK(lighting(v) == m);
    }

    // Shadow maps (a card without ray tracing, or chosen on one with it): what needs rays is not on the lighting tab, or
    // greyed on the others; GI's views and the path-traced reference gone from the list. Path tracing's own only with it.
    {
        const auto find = [](const std::vector<Row> &rs, const char *key) -> Row { for (const Row &r : rs) if (r.key == key) return r; return Row{}; };
        const auto has = [&](const char *page, const Values &v, const char *key) { return !find(rows(page, v), key).key.empty(); };
        for (const std::string rt : { "maps", "yes" }) {
            const Values v = { { "ready", "1" }, { "sun", "1" }, { "sun_own", "1" }, { "state_rt", rt },
                               { "sun_maps", rt == "yes" ? "1" : "0" }, { "sun_bounce", "1" }, { "lamps_own", "1" }, { "ao", "1" }, { "traced", "1" } };
            CHECK(!has("light", v, "sun_bounce") && !has("brightness", v, "glow_light") && !has("light", v, "lamps_own"));
            CHECK(has("light", v, "lamps_far") && !find(rows("light", v), "lamps_far").off && has("light", v, "sun_own"));
            CHECK(!has("brightness", v, "traced_bodies") && !has("shadows", v, "ao"));
            CHECK(has("shadows", v, "sun_darkness") && !find(rows("shadows", v), "sun_darkness").off);
            CHECK(find(rows("checks", v), "ao_view").off && find(rows("checks", v), "view").items.size() == 9 && find(rows("effects", v), "lamp_halos").off);
            CHECK(has("brightness", v, "cave_light") && !find(rows("brightness", v), "cave_light").off && !find(rows("effects", v), "shafts").off);
            // (the choice says so when it is not what the card runs)
            bool told = false;
            for (const Row &r : rows("top", v)) told |= r.kind == Kind::State && r.label.find("can't ray trace") != std::string::npos;
            CHECK(told == (rt == "maps"));
        }
        for (const char *rt : {"yes", "maps", "no"}) {
            const Values off = { {"state_rt", rt}, {"sun", "0"}, {"glows", "1"}, {"cel", "1"}, {"lamps_own", "1"} };
            CHECK(!find(rows("effects", off), "cel").off && !find(rows("effects", off), "cel_outline").off);
            CHECK(!find(rows("effects", off), "glows_still").off && !has("effects", off, "gear_shine"));
            CHECK(!find(rows("light", off), "lamps_far").off && find(rows("effects", off), "lamp_halos").off);
            CHECK(find(rows("effects", off), "shafts").off && find(rows("brightness", off), "cave_light").off);
            CHECK(find(rows("top", off), "preset").off && !find(rows("top", off), "lighting").off);
        }
        const Values v = { { "ready", "1" }, { "sun", "1" }, { "sun_own", "1" }, { "sun_cutouts", "1" }, { "state_rt", "yes" },
                           { "sun_bounce", "1" }, { "lamps_own", "1" } };
        CHECK(!find(rows("light", v), "sun_bounce").off && !find(rows("shadows", v), "sun_soft").off && !find(rows("effects", v), "lamp_halos").off);
        CHECK(has("shadows", v, "ao") && !has("quality", v, "traced_dlss") && has("surfaces", v, "material_maps"));
        // Reflections run with ray tracing too: their rows there, greyed without bounce light or our own lamps, and none
        // under Shadow Maps. Roughness, surfaces and characters greyed while nothing mirrors.
        for (const char *key : { "traced_shine", "traced_rough", "traced_surfaces", "traced_water", "traced_screen" })
            CHECK(has("surfaces", v, key));
        CHECK(!find(rows("surfaces", v), "traced_shine").off && !find(rows("surfaces", v), "traced_water").off);
        CHECK(find(rows("surfaces", v), "traced_rough").off && find(rows("surfaces", v), "traced_screen").off);
        {
            Values shiny = v;
            shiny["traced_shine"] = "0.500";
            CHECK(!find(rows("surfaces", shiny), "traced_rough").off && !find(rows("surfaces", shiny), "traced_surfaces").off &&
                  !find(rows("surfaces", shiny), "traced_screen").off);
        }
        for (const char *needed : { "sun_bounce", "lamps_own" }) {
            Values without = v;
            without[needed] = "0";
            CHECK(find(rows("surfaces", without), "traced_water").off && find(rows("surfaces", without), "traced_shine").off);
        }
        {
            Values maps = v;
            maps["sun_maps"] = "1";
            for (const char *key : { "traced_shine", "traced_rough", "traced_surfaces", "traced_water", "traced_screen" })
                CHECK(!has("surfaces", maps, key));
        }
        // Path tracing: what it turns on itself and what it does itself are not there; its own are, and its GI rows are not
        // greyed for a GI switch left off.
        Values pt = v;
        pt["traced"] = "1", pt["sun_bounce"] = "0", pt["lamps_own"] = "0";
        CHECK(!has("light", pt, "sun_own") && !has("light", pt, "sun_bounce") && !has("light", pt, "lamps_own"));
        // (contact shading darkens path tracing's shortcut light: its switch and dials are there and not greyed)
        pt["ao"] = "1";
        for (const char *key : { "ao", "ao_strength", "ao_radius" })
            CHECK(has("shadows", pt, key) && !find(rows("shadows", pt), key).off);
        CHECK(has("light", pt, "bounce_strength") && !find(rows("light", pt), "bounce_strength").off && !find(rows("light", pt), "lamp_strength").off);
        CHECK(!has("quality", pt, "traced_dlss") && has("surfaces", pt, "traced_shine"));
        // One upscaling mode: with path tracing the Upscaling tab's modes have no Off (path tracing needs one).
        CHECK(find(rows("dlss", pt), "dlss").first == 1 && find(rows("dlss", v), "dlss").first == 0);
        const auto noted = [](const std::vector<Row> &list, const std::string &text) {
            return std::any_of(list.begin(), list.end(), [&](const Row &r) { return r.kind == Kind::State && r.label == text; });
        };
        CHECK(noted(rows("dlss", pt), "DLSS or FSR is required for Path Tracing.") && !noted(rows("dlss", v), "DLSS or FSR is required for Path Tracing."));
        // Path tracing that could not start (the helper's own state): said so, and the lighting that runs instead; nothing
        // while its parts are being made; on a card without rays only the choice's own line (Shadow Maps run there).
        const std::string failed = "Path Tracing could not start: Ray Tracing runs instead. xiris-helper.log says why.";
        Values told = pt;
        told["state_rt"] = "yes", told["state_traced"] = "failed";
        CHECK(noted(rows("top", told), failed));
        told["state_traced"] = "starting";
        CHECK(!noted(rows("top", told), failed));
        told["state_rt"] = "maps", told["state_traced"] = "no ray tracing on this graphics card";
        for (const Row &r : rows("top", told))
            CHECK(r.kind != Kind::State || (r.label.find("Path Tracing") == std::string::npos && r.label.find("Not running") == std::string::npos));
        // Soft Shadows and its size side by side in the list; switches that follow each other two to a line.
        const std::vector<Row> shadows = rows("shadows", v);
        for (size_t i = 0; i + 1 < shadows.size(); ++i)
            if (shadows[i].key == "sun_soft") CHECK(shadows[i + 1].key == "sun_size" && shadows[i + 1].indent == 1);
        CHECK(find(rows("display", v), "show_fps").pair && !find(rows("display", v), "vsync").pair);
        // Every setting in view: those once in Fine-tune folds are on their tabs.
        CHECK(has("light", v, "sun_tilt") && has("light", v, "lamps_plants") && has("display", v, "cutscene_speed"));
        // Shadow maps chosen where the card has none: ray tracing runs, and its rows are there.
        Values ray_only = v;
        ray_only["sun_maps"] = "1";
        ray_only["state_sun_features"] = "1";
        CHECK(has("light", ray_only, "sun_bounce") && !find(rows("light", ray_only), "sun_bounce").off);
        CHECK(find(rows("shadows", ray_only), "sun_soft").off && find(rows("effects", ray_only), "shafts").off);
        CHECK(find(rows("top", ray_only), "lighting").items[1].off && !find(rows("top", ray_only), "lighting").items[2].off);
        CHECK(find(rows("checks", v), "view").items.size() == 14 && command("sun_maps", "1") == "sun maps on" && remembered("sun_maps"));
        // The reset mark: a setting away from its default; never on the preset or a check.
        Values moved = v;
        moved["default_sun_darkness"] = "0.300", moved["default_preset"] = "2", moved["preset"] = "3", moved["default_view"] = "0", moved["view"] = "5";
        CHECK(find(rows("shadows", moved), "sun_darkness").reset && !find(rows("shadows", v), "sun_darkness").reset);
        CHECK(!find(rows("top", moved), "preset").reset && !find(rows("checks", moved), "view").reset);
        CHECK(changed({ { "panel_size", "150" } }, "panel_size") && !changed({ { "panel_size", "100" } }, "panel_size"));
        // A row with settings under it (every depth, greyed ones too): its mark shows while one of them is away from its
        // default, the row itself at its default too, and its reset sets each of them back to its own default and nothing
        // else: not the switch (one click from its default), not a setting outside it. HDR off, two of its four changed:
        using Defaults = std::vector<std::pair<std::string, std::string>>;
        {
            Values hdr = v;
            hdr["hdr"] = "0", hdr["hdr_white"] = "300", hdr["default_hdr_white"] = "0", hdr["hdr_sky"] = "2.00", hdr["default_hdr_sky"] = "1.00";
            hdr["sharpen"] = "0.300", hdr["default_sharpen"] = "0.100";   // (outside it)
            const Row h = find(rows("experimental", hdr), "hdr");
            CHECK(h.reset && h.resets == (std::vector<std::string>{ "hdr_white", "hdr_peak", "hdr_sun", "hdr_sky" }) && find(rows("experimental", hdr), "hdr_white").off);
            CHECK(section_defaults(h, hdr) == (Defaults{ { "hdr_white", "0" }, { "hdr_sky", "1.00" } }));
            CHECK(!find(rows("experimental", v), "hdr").reset && find(rows("experimental", hdr), "hdr_sun").resets.empty());
            hdr = v, hdr["hdr"] = "1", hdr["default_hdr"] = "0";   // (the switch alone: nothing under it to put back)
            CHECK(!find(rows("experimental", hdr), "hdr").reset);
        }
        // DLSS 5 holds a preset that moves others: Balanced picked (Light and Color, Detail, Mixing, Keep), Keep moved after.
        // The preset is not sent, so the order of the rows makes no difference and it follows the dials back to its own
        // default; XIris's Mixing, under it, puts back its own tools only; the compare view is a check.
        {
            Values d = v;
            d["dlss5"] = "1", d["dlss5_preset"] = "2", d["default_dlss5_preset"] = "5", d["dlss5_mix"] = "1", d["default_dlss5_mix"] = "0";
            d["dlss5_tone"] = "0.300", d["default_dlss5_tone"] = "1.000", d["dlss5_keep"] = "0.200", d["default_dlss5_keep"] = "0.500";
            d["dlss5_compare"] = "1", d["default_dlss5_compare"] = "0", d["hdr_sky"] = "2.00", d["default_hdr_sky"] = "1.00";
            const std::vector<Row> list = rows("experimental", d);
            const Row r = find(list, "dlss5"), mix = find(list, "dlss5_mix");
            CHECK(r.reset && r.resets.front() == "dlss5_preset" && std::count(r.resets.begin(), r.resets.end(), "dlss5_compare") == 0);
            CHECK(section_defaults(r, d) == (Defaults{ { "dlss5_tone", "1.000" }, { "dlss5_mix", "0" }, { "dlss5_keep", "0.500" } }));
            CHECK(mix.reset && section_defaults(mix, d) == (Defaults{ { "dlss5_keep", "0.500" } }));
        }
        // A slider puts itself back too (hard to put back by hand); a switch that holds its whole section (Cel Shading) puts
        // back the rows beside it; Effect Lighting those in its own window.
        {
            Values s = pt;
            s["traced_shine"] = "0.500", s["default_traced_shine"] = "0.300";
            const Row shine = find(rows("surfaces", s), "traced_shine");
            CHECK(shine.reset && shine.resets == (std::vector<std::string>{ "traced_rough", "traced_surfaces", "traced_shine" }));
            CHECK(section_defaults(shine, s) == (Defaults{ { "traced_shine", "0.300" } }));
            Values cel = v;
            cel["cel_tones"] = "3.000", cel["default_cel_tones"] = "4.000";
            const Row c = find(rows("effects", cel), "cel");
            CHECK(c.reset && c.resets.size() == 6 && section_defaults(c, cel) == (Defaults{ { "cel_tones", "4.000" } }));
            Values fx = v;
            fx["effect_light"] = "1", fx["spell_most"] = "128", fx["default_spell_most"] = "256";
            const Row e = find(rows("light", fx), "effect_light");
            CHECK(e.reset && section_defaults(e, fx) == (Defaults{ { "spell_most", "256" } }));
        }
        // Cave Brightness on the brightness tab, with a line saying what XIris takes the zone to be; path tracing runs in
        // caves too, so its Character Brightness is never greyed for one. The old indoor switch and sliders are gone.
        Values cave = v;
        cave["traced"] = "1", cave["state_zone_kind"] = "cave", cave["state_zone_by"] = "game", cave["state_zone_change"] = "100";
        const auto zone_said = [&](const Values &z, const char *text) {
            for (const Row &r : rows("brightness", z)) if (r.kind == Kind::State && r.label.find(text) != std::string::npos) return true;
            return false;
        };
        CHECK(!find(rows("brightness", cave), "traced_bodies").off && !find(rows("brightness", cave), "cave_light").off &&
              zone_said(cave, "a cave (the game's own marker)"));
        Values turning = cave;
        turning["state_zone_kind"] = "to_outdoors", turning["state_zone_change"] = "40";
        CHECK(zone_said(turning, "turning cave light into sunlight, 40% done") && !zone_said(turning, "a cave ("));
        Values judged = cave;
        judged["state_zone_kind"] = "outdoors", judged["state_zone_by"] = "light";
        CHECK(zone_said(judged, "outdoors (judged by its light"));
        Values open_fixed = cave;   // (Al'Taieu: marked fixed, lit as a held sun)
        open_fixed["state_zone_kind"] = "open_fixed";
        CHECK(zone_said(open_fixed, "Al'Taieu") && !zone_said(open_fixed, "a cave ("));
        Values dark = cave;
        dark["sun_own"] = "0", dark["state_rt"] = "maps";   // (shadow maps without our own light: nothing for it to keep)
        CHECK(find(rows("brightness", dark), "cave_light").off && !zone_said(dark, "This zone"));
        CHECK(command("cave_light", "1.5") == "cave light 1.500" && remembered("cave_light") && !remembered("bounce_fill"));
        for (const char *gone : { "lamps_indoors", "lamps_indoor_light", "lamps_indoor_characters" })
            CHECK(!remembered(gone) && command(gone, "1").empty() && !has("light", v, gone));
        CHECK(!remembered("gear_shine") && !remembered("bounce_ours") && !remembered("bounce_floor") && !remembered("bounce_caves"));
        // Always on now (look_always_on): no row, command or saved value for them; Character AO goes with AO, Lamps &
        // Torches in GI with Lamp GI Intensity at 0 %, Show Baked Shading with Baked Shading at 0 %.
        // So are the ones kept at their starting values (foliage shadows, covered areas, the lamp fixes, GI's speed, path
        // tracing's sky) and the game's daylight layers (by the lighting). The Experimental tab, which held only those, now
        // holds the trials: Flame-First Lamps, there and not on the Light tab, greyed without Ray-Traced Lamps.
        for (const char *k : { "sun_characters", "bodies_pixel", "lamps_marked", "sun_layers", "bounce_lamps", "ao_bodies",
                               "sun_cutouts", "plant_self", "sun_all", "bounce_speed", "lamps_place", "lamps_add", "lamps_single",
                               "lamps_models", "traced_sky", "traced_dome", "sun_layers_drawn" }) {
            CHECK(!remembered(k) && command(k, "1").empty());
            for (const char *page : { "light", "shadows", "brightness", "surfaces", "quality", "checks", "effects" })
                CHECK(!has(page, v, k) && !has(page, pt, k));
        }
        // Show Baked Shading is still a typed check ("sun paint off"): the panel knows its command from the settings' table,
        // and has no row for it and saves nothing (Baked Shading at 0 % is the panel's way to it).
        CHECK(!remembered("scenery_paint") && command("scenery_paint", "0") == "sun paint off");
        for (const char *page : { "light", "shadows", "brightness", "surfaces", "quality", "checks", "effects" })
            CHECK(!has(page, v, "scenery_paint") && !has(page, pt, "scenery_paint"));
        CHECK(has("experimental", v, "lamps_flames") && !has("light", v, "lamps_flames") && tab_of("experimental") == int(tabs().size()) - 2);
        {
            Values no_lamps = v;
            no_lamps["lamps_own"] = "0";
            CHECK(find(rows("experimental", no_lamps), "lamps_flames").off && command("lamps_flames", "1") == "lamps flames on");
        }
        // DLSS 5, a trial: its switch and five dials on the Experimental tab, remembered, each with its command; never greyed
        // for the lighting (any card's rule), greyed with its reason where it cannot run, its dials greyed while it is off.
        for (const char *k : { "dlss5", "dlss5_look", "dlss5_amount", "dlss5_tone", "dlss5_detail", "dlss5_skin", "dlss5_size", "dlss5_keep",
                               "dlss5_colors", "dlss5_lights", "dlss5_brighten", "dlss5_darken", "dlss5_characters", "dlss5_effects", "dlss5_sky",
                               "dlss5_mix", "dlss5_automask", "dlss5_model", "dlss5_passes" })
            CHECK(has("experimental", v, k) && !has("dlss", v, k) && remembered(k));
        // NVIDIA's own four dials stop where the renderer does: Amount at 800 % (as far as its file gives a picture), Light
        // and Color at 300 %, Detail at 150 %, Faces and Skin at 400 %; our own tools are shares, to 100 %.
        CHECK(find(rows("experimental", v), "dlss5_amount").hi == 800 && find(rows("experimental", v), "dlss5_tone").hi == 300 &&
              find(rows("experimental", v), "dlss5_detail").hi == 150 && find(rows("experimental", v), "dlss5_skin").hi == 400 &&
              find(rows("experimental", v), "dlss5_amount").hi == xi12::native::look_dlss5_top * 100 &&
              find(rows("experimental", v), "dlss5_tone").hi == xi12::native::look_dlss5_tone_top * 100 &&
              find(rows("experimental", v), "dlss5_detail").hi == xi12::native::look_dlss5_detail_top * 100 &&
              find(rows("experimental", v), "dlss5_skin").hi == xi12::native::look_dlss5_skin_top * 100 &&
              find(rows("experimental", v), "dlss5_keep").hi == 100 && command("dlss5_amount", "8") == "dlss5 amount 8.000");
        // Its model, NVIDIA's own skin mask and our own mixing: each a setting with its command; the preset NVIDIA's Own.
        CHECK(command("dlss5_model", "0") == "dlss5 model default" && command("dlss5_model", "1") == "dlss5 model a" &&
              command("dlss5_model", "4") == "dlss5 model d" && command("dlss5_automask", "0") == "dlss5 automask off" &&
              command("dlss5_mix", "1") == "dlss5 mix on" && command("dlss5_mix", "0") == "dlss5 mix off" &&
              command("dlss5_preset", "4") == "dlss5 preset nvidia" && command("dlss5_preset", "2") == "dlss5 preset balanced" &&
              command("dlss5_preset", "5") == "dlss5 preset full" && command("dlss5_passes", "2") == "dlss5 passes 2.000" &&
              find(rows("experimental", v), "dlss5_passes").items.size() == 4 && find(rows("experimental", v), "dlss5_preset").items.size() == 5);
        // ... its preset (remembered before the three dials it sets, which then say what they were) and the compare view (a check) too.
        CHECK(has("experimental", v, "dlss5_preset") && remembered("dlss5_preset") && has("experimental", v, "dlss5_compare") &&
              !remembered("dlss5_compare") && find(rows("experimental", v), "dlss5_compare").check);
        CHECK(command("dlss5_preset", "1") == "dlss5 preset faithful" && command("dlss5_preset", "3") == "dlss5 preset strong" &&
              command("dlss5_size", "0") == "dlss5 size full" && command("dlss5_size", "3") == "dlss5 size performance" &&
              command("dlss5_keep", "0.5") == "dlss5 keep 0.500" && command("dlss5_colors", "1") == "dlss5 colors 1.000" &&
              command("dlss5_lights", "0") == "dlss5 lights off" && command("dlss5_brighten", "0.25") == "dlss5 brighten 0.250" &&
              command("dlss5_darken", "1") == "dlss5 darken 1.000" && command("dlss5_characters", "0") == "dlss5 characters 0.000" &&
              command("dlss5_effects", "0.5") == "dlss5 effects 0.500" && command("dlss5_sky", "0.5") == "dlss5 sky 0.500" &&
              command("dlss5_compare", "1") == "dlss5 compare on");
        CHECK(command("dlss5", "1") == "dlss5 on" && command("dlss5", "0") == "dlss5 off" && command("dlss5_look", "2") == "dlss5 look cinematic" &&
              command("dlss5_amount", "0.5") == "dlss5 amount 0.500" && command("dlss5_tone", "0.3") == "dlss5 tone 0.300" &&
              command("dlss5_detail", "0.7") == "dlss5 detail 0.700" && command("dlss5_skin", "0") == "dlss5 skin 0.000");
        {
            Values n = v;
            n["sun"] = "0", n["dlss5"] = "0";
            CHECK(!find(rows("experimental", n), "dlss5").off && find(rows("experimental", n), "dlss5_skin").off);
            n["dlss5"] = "1", n["state_dlss5"] = "on", n["dlss5_automask"] = "1", n["dlss5_mix"] = "0";
            CHECK(!find(rows("experimental", n), "dlss5_skin").off && !find(rows("experimental", n), "dlss5_amount").off);
            // Faces and Skin works only through NVIDIA's own skin mask (in NVIDIA's file itself); our own tools only with
            // our own mixing on, and none of NVIDIA's dials waits for it.
            n["dlss5_automask"] = "0";
            CHECK(find(rows("experimental", n), "dlss5_skin").off && !find(rows("experimental", n), "dlss5_detail").off);
            n["dlss5_automask"] = "1";
            for (const char *k : { "dlss5_keep", "dlss5_colors", "dlss5_brighten", "dlss5_darken", "dlss5_characters", "dlss5_effects", "dlss5_sky", "dlss5_lights" })
                CHECK(find(rows("experimental", n), k).off && find(rows("experimental", n), k).indent == 2);
            for (const char *k : { "dlss5_amount", "dlss5_tone", "dlss5_detail", "dlss5_look", "dlss5_model", "dlss5_size", "dlss5_preset", "dlss5_mix", "dlss5_compare" })
                CHECK(!find(rows("experimental", n), k).off);
            n["dlss5_mix"] = "1";
            // The share characters take is told only where our own lighting draws; the effects' only with DLSS's effects mask.
            n["dlss_effects"] = "0";
            CHECK(find(rows("experimental", n), "dlss5_characters").off && find(rows("experimental", n), "dlss5_effects").off &&
                  !find(rows("experimental", n), "dlss5_sky").off && !find(rows("experimental", n), "dlss5_keep").off);
            n["sun"] = "1", n["dlss_effects"] = "1";
            CHECK(!find(rows("experimental", n), "dlss5_characters").off && !find(rows("experimental", n), "dlss5_effects").off);
            n["sun"] = "0";
            bool active = false, why = false;
            for (const Row &r : rows("experimental", n)) active = active || (r.kind == Kind::State && r.label == "Active.");
            n["state_dlss5_available"] = "no", n["state_dlss5_why"] = "not an NVIDIA graphics card";
            for (const Row &r : rows("experimental", n))
                why = why || (r.kind == Kind::State && r.label == "DLSS 5 is unavailable: not an NVIDIA graphics card.");
            CHECK(active && why && find(rows("experimental", n), "dlss5").off && find(rows("experimental", n), "dlss5_amount").off);
            n["state_vr"] = "1";
            CHECK(find(rows("experimental", n), "dlss5").off);
        }
        CHECK(has("experimental", v, "water") && !has("surfaces", v, "water") && command("water", "1") == "water on" &&
              command("water", "0") == "water off" && remembered("water"));
        CHECK(has("light", v, "bounce_lamp_strength") && find(rows("light", v), "bounce_lamp_strength").indent == 0);
        // Effect Lighting: its switch and the button to its window on the Light tab; each group's strength, whose effects
        // light, its range and most lights in the window, greyed with the switch off.
        {
            const Values v = { { "ready", "1" }, { "sun", "1" }, { "sun_own", "1" }, { "state_rt", "yes" }, { "lamps_own", "1" },
                               { "effect_light", "1" } };
            CHECK(has("light", v, "effect_light") && !has("light", v, "spell_light") && !has("light", v, "spell_most"));
            std::string opened;
            for (const Row &r : rows("light", v))
                if (r.kind == Kind::Button && r.act) r.act([&](const std::string &k, const std::string &x) { opened += k + "=" + x; }, [](const std::string &) {});
            CHECK(opened == "effect_window=1");
            Values fx_off = v;
            fx_off["effect_light"] = "0";
            for (const char *k : { "spell_light", "ability_light", "skill_light", "monster_light", "pet_light", "item_light", "craft_light",
                                   "weapon_light", "emote_light", "effect_mine", "effect_players", "effect_others", "spell_reach", "spell_most" }) {
                CHECK(has("effect_lights", v, k) && !find(rows("effect_lights", v), k).off && find(rows("effect_lights", fx_off), k).off);
                CHECK(remembered(k) && !command(k, "1").empty());
            }
            CHECK(command("effect_light", "0") == "lamps effects off" && command("ability_light", "0.5") == "lamps abilities 0.500" &&
                  command("effect_others", "0") == "lamps fromothers off");
        }
        // Enhanced Sun & Moon Lighting: a switch under shadow maps alone, on under ray tracing whatever was saved (nothing
        // greyed for it there); Shadow Strength only under shadow maps with it off.
        CHECK(!has("light", v, "sun_own") && !has("light", v, "sun_strength"));
        Values own_off = v;
        own_off["sun_own"] = "0";
        CHECK(!has("light", own_off, "sun_own") && !find(rows("light", own_off), "lamps_far").off && !find(rows("shadows", own_off), "sun_darkness").off);
        Values maps = v;
        maps["sun_maps"] = "1";
        CHECK(has("light", maps, "sun_own") && !has("light", maps, "sun_strength"));
        maps["sun_own"] = "0";
        CHECK(has("light", maps, "sun_own") && has("light", maps, "sun_strength") && !find(rows("light", maps), "sun_strength").off);
        // The legends: Surface Normals' colors and the material classes' under Material Map Coverage.
        const auto said = [&](const char *page, const Values &with, const char *text) {
            bool there = false;
            for (const Row &r : rows(page, with)) there |= r.kind == Kind::State && r.label.find(text) != std::string::npos;
            return there;
        };
        Values normals = pt, classes = v;
        normals["traced_view"] = "6", classes["material_check"] = "1";
        CHECK(said("checks", normals, "Floors purple") && !said("checks", pt, "Floors purple"));
        CHECK(said("checks", classes, "terracotta ceramic") && !said("checks", v, "terracotta ceramic"));
    }

    wchar_t temp[MAX_PATH];
    CHECK(GetTempPathW(MAX_PATH, temp));
    const std::filesystem::path root = std::filesystem::path(temp) / (L"xi12-panel-" + std::to_wstring(GetCurrentProcessId()));
    const auto settings = root / L"xiris" / L"settings", characters = settings / L"characters";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    init(nullptr, root.wstring());
    CHECK(std::filesystem::is_directory(characters));
    // Nothing shows and nothing is sent before anyone logs in.
    CHECK(frame() == nullptr && sent.empty());
    CHECK(!character_applied());   // (the look is XIris's start look until someone has)
    // A change before login applies, and is not the character's. At login: the start values first (so that change is
    // gone, as it is at the next start), then only what is not so already (sharpen 0.5 is; the renderer reports 0.500),
    // never what is not a setting.
    CHECK(command("cel on") == 1);
    write(characters / L"Zulu.txt", "dlss=2\nsharpen=0.5\nbogus=1\nworld=abc\n");
    CHECK(command("character Zulu") == 1);
    CHECK(!character_applied());   // (named, their settings not sent yet)
    CHECK(frame() == nullptr);
    CHECK(character_applied());
    CHECK(sent == (std::vector<std::string>{ "cel on", "defaults", command("dlss", "2") }));
    // A name that cannot be a file's is refused.
    CHECK(command("character ../Zulu") == 0 && command("character ") == 0);
    // A name Windows keeps for a device (Con, Aux, Nul, Prn, Com1 ... in any case; Windows 10 reads Con.txt as the console):
    // the file is Con_.txt, read and written as Con's. A Nul.txt that Windows 11 let be saved before is moved to Nul_.txt.
    const auto listed = [&](const wchar_t *file) {   // (a file really there: Windows 10 answers for Con.txt too)
        for (const auto &e : std::filesystem::directory_iterator(characters)) if (e.path().filename() == file) return true;
        return false;
    };
    write(characters / L"Con_.txt", "dlss=3\n");
    sent.clear();
    CHECK(command("character cON") == 1);
    frame();
    CHECK(sent == (std::vector<std::string>{ "defaults", command("dlss", "3") }));
    command("fps"), frame(), command("fps"), frame();
    CHECK(read(characters / L"Con_.txt").find("show_fps=0") != std::string::npos && !listed(L"cON.txt") && !listed(L"Con.txt"));
    write(characters / L"Nul.txt", "dlss=1\n");
    if (listed(L"Nul.txt")) {   // (Windows 11)
        sent.clear();
        CHECK(command("character Nul") == 1);
        frame();
        CHECK(sent == (std::vector<std::string>{ "defaults", command("dlss", "1") }) && listed(L"Nul_.txt") && !listed(L"Nul.txt"));
    }
    // Path tracing's Character Brightness saved under its older name, before it took in the sun's share: that 1.3 is
    // today's 1, so a saved 1.5 comes over as 1.5 / 1.3 and the character looks as it did.
    sent.clear();
    write(characters / L"Tora.txt", "traced_characters=1.5\n");
    CHECK(command("character Tora") == 1);
    frame();
    CHECK(sent == (std::vector<std::string>{ "defaults", "traced characters 1.154" }));
    // Older files: Sharpening's old start (30 %) moves to the new one (before format 2). Path tracing's own upscaling mode
    // (before format 3) becomes the Upscaling tab's where path tracing is chosen, and is read no more elsewhere.
    sent.clear();
    write(characters / L"Iris.txt", "sharpen=0.3\ntraced_dlss=0\n");
    CHECK(command("character Iris") == 1);
    frame();
    CHECK(sent == (std::vector<std::string>{ "defaults", command("sharpen", "0.1") }));
    sent.clear();
    write(characters / L"Iris.txt", "format=2\nsharpen=0.3\ntraced_dlss=1\n");
    command("character Zulu"), frame(), sent.clear();
    CHECK(command("character Iris") == 1);
    frame();
    CHECK(sent == (std::vector<std::string>{ "defaults", command("sharpen", "0.3") }));
    write(characters / L"Iris.txt", "format=2\ntraced=1\ndlss=1\ntraced_dlss=3\n");
    command("character Zulu"), frame(), sent.clear();
    CHECK(command("character Iris") == 1);
    frame();
    CHECK(sent == (std::vector<std::string>{ "defaults", command("traced", "1"), command("dlss", "3") }));
    write(characters / L"Iris.txt", "format=2\ntraced=1\nsun_maps=1\ndlss=1\ntraced_dlss=3\n");   // (Shadow Maps chosen: kept)
    command("character Zulu"), frame(), sent.clear();
    CHECK(command("character Iris") == 1);
    frame();
    CHECK(sent == (std::vector<std::string>{ "defaults", command("sun_maps", "1"), command("traced", "1"), command("dlss", "1") }));
    // Lamps & Torches in GI saved off comes over as Lamp GI Intensity at 0 %; the settings the lighting always has now
    // (look_always_on), saved by 1.0.13 away from what it has, are read no more and change nothing else.
    write(characters / L"Juno.txt", "format=2\nbounce_lamps=0\nbounce_lamp_strength=1.5\nsun_characters=0\nao_bodies=0\n");
    sent.clear();
    CHECK(command("character Juno") == 1);
    frame();
    CHECK(sent == (std::vector<std::string>{ "defaults", command("bounce_lamp_strength", "0") }));
    const char *gone = "sun_cutouts=0\nsun_characters=0\nsun_layers=0\nsun_layers_drawn=1\nsun_all=0\nplant_self=0.25\nbodies_pixel=0\n"
                       "ao_bodies=0\nbounce_lamps=1\nbounce_speed=0.05\nlamps_marked=0\nlamps_place=0\nlamps_add=0\nlamps_single=0\n"
                       "lamps_models=0\ntraced_sky=0.25\ntraced_dome=0\n";
    const std::string look = "format=2\nsharpen=0.25\ntraced=1\nbounce_lamp_strength=0.93\nlamp_reach=1.5\nao_strength=0.5\n";
    std::vector<std::string> with, without;
    write(characters / L"Juno.txt", (look + gone).c_str());
    command("character Zulu"), frame(), sent.clear();
    CHECK(command("character Juno") == 1);
    frame();
    with = sent;
    write(characters / L"Juno.txt", look.c_str());
    command("character Zulu"), frame(), sent.clear();
    CHECK(command("character Juno") == 1);
    frame();
    without = sent;
    CHECK(with == without && with.size() > 4);
    // ... nor from a settings code.
    CHECK(from_code(to_code({ { "sharpen", "0.25" } }, 3) + ";sun_cutouts=0;plant_self=0.25;traced_sky=0.25;ao_bodies=0;bounce_speed=0.05") ==
          "format=3\nsharpen=0.25\n");
    // Spell & Ability Lighting saved before Effect Lighting's groups (format 3) stays the strength of each group it covered;
    // Weapon Glow Lighting stays its own. From format 4 Spells is Spells alone.
    write(characters / L"Juno.txt", "format=3\nspell_light=0.5\nweapon_light=2\n");
    command("character Zulu"), frame(), sent.clear();
    CHECK(command("character Juno") == 1);
    frame();
    CHECK(sent == (std::vector<std::string>{ "defaults", command("spell_light", "0.5"), command("ability_light", "0.5"),
        command("skill_light", "0.5"), command("monster_light", "0.5"), command("pet_light", "0.5"), command("craft_light", "0.5"),
        command("weapon_light", "2") }));
    write(characters / L"Juno.txt", "format=4\nspell_light=0.5\n");
    command("character Zulu"), frame(), sent.clear();
    CHECK(command("character Juno") == 1);
    frame();
    CHECK(sent == (std::vector<std::string>{ "defaults", command("spell_light", "0.5") }));
    // DLSS 5's dials saved at 800 % (before their tops): sent as saved, never dropped, so the renderer takes each at its
    // top (look-settings-test) with the rest of the look; a settings code carries them the same way.
    write(characters / L"Juno.txt", "format=4\ndlss5_tone=8.000\ndlss5_detail=8.000\ndlss5_skin=8.000\n");
    command("character Zulu"), frame(), sent.clear();
    CHECK(command("character Juno") == 1);
    frame();
    CHECK(sent == (std::vector<std::string>{ "defaults", "dlss5 tone 8.000", "dlss5 detail 8.000", "dlss5 skin 8.000" }));
    CHECK(from_code("XIris:format=3;dlss5_tone=8;dlss5_detail=8;dlss5_skin=8") == "format=3\ndlss5_tone=8\ndlss5_detail=8\ndlss5_skin=8\n");
    // Another character: the start values first, then theirs.
    sent.clear();
    write(characters / L"Yuki.txt", "aniso=4\n");
    CHECK(command("character Yuki") == 1);
    frame();
    CHECK(sent.size() == 2 && sent[0] == "defaults" && sent[1] == command("aniso", "4"));
    // The game makes its graphics device again: the renderer is back at its start values, and the character's are sent again.
    sent.clear();
    renderer = start_values;
    shutdown();
    init(nullptr, root.wstring());
    frame();
    CHECK(sent == std::vector<std::string>{ command("aniso", "4") });
    // The panel's first opening: the first frame shown is already the panel's size, not a taller one that shrinks the
    // frame after (the lines that wrap at its edge measured at the panel's own width).
    {
        const auto bottom = [] {   // (the lowest point drawn; -1: nothing drawn, the frame hidden)
            float y = -1;
            if (ImDrawData *d = frame()) for (ImDrawList *l : d->CmdLists) for (const ImDrawVert &v : l->VtxBuffer) y = (std::max)(y, v.pos.y);
            return y;
        };
        // (as after an earlier game: its saved size there, so ImGui measures it new; Display's notes, as in the game)
        write(settings / L"panel-layout.ini", "[Window][XIris]\nPos=100,8\nSize=962,1539\nCollapsed=0\n");
        renderer["state_timing"] = "on", renderer["state_smooth"] = "51 of 51";
        renderer["state_world"] = renderer["state_window"] = "2560x1040";
        CHECK(command("") == 1);
        float first = -1;
        for (int i = 0; i < 4 && first < 0; ++i) first = bottom();
        CHECK(first > 0 && bottom() == first && bottom() == first);
        command("hide");
        CHECK(frame() == nullptr);
        for (const char *k : { "state_timing", "state_smooth", "state_world", "state_window" }) renderer.erase(k);
    }
    // The FPS counter: the panel's own (never sent), saved with the character's settings.
    sent.clear();
    CHECK(command("fps") == 1);
    CHECK(frame() != nullptr);
    CHECK(read(characters / L"Yuki.txt") == "format=4\naniso=4\nshow_fps=1\n" && sent.empty());
    command("fps");
    CHECK(frame() == nullptr && read(characters / L"Yuki.txt") == "format=4\naniso=4\nshow_fps=0\n");
    // Settings from the chat (issue 80): sent as their rows send them and kept for the character, the panel left shut. A
    // tab's word alone still opens the panel on it; anything else after a setting's word is no setting.
    sent.clear();
    for (const char *w : { "off", "graphics on", "cel on", "pt off", "preset low", "preset off", "hdr on" }) CHECK(command(w) == 1);
    CHECK(frame() == nullptr);
    // Off is the Lighting choice's, sent and kept as its switches: the preset before it stays saved, for when the lighting is
    // switched on again.
    CHECK(sent == (std::vector<std::string>{ "off", "on", "cel on", "traced off", "preset low", "traced off", "sun off", "hdr on" }));
    for (const char *kept : { "look=1\n", "cel=1\n", "traced=0\n", "preset=1\n", "sun=0\n", "hdr=1\n" }) CHECK(read(characters / L"Yuki.txt").find(kept) != std::string::npos);
    // What the presets leave is the same after a restart (here another character and back: the file is read again, and
    // sent over the start values). Under Off the last preset's values stay: Sun & Moon Shadows switched on brings it back.
    const auto restarted = [&](const char *who, std::initializer_list<const char *> picks) {
        for (const char *w : picks) command(w);
        frame();
        const auto before = renderer;
        command("character Zulu");
        frame();
        command((std::string("character ") + who).c_str());
        frame();
        return renderer == before;
    };
    CHECK(restarted("Yuki", { "preset high", "preset off" }) && renderer["sun"] == "0" && renderer["lamps_far"] == "3");
    CHECK(restarted("Yuki", { "preset low", "preset off", "preset ultra" }) && renderer["sun"] == "1" && renderer["lamps_far"] == "5");
    CHECK(command("character Vega") == 1);   // (no settings yet: Off alone leaves the start values under it)
    CHECK(restarted("Vega", { "preset off" }) && read(characters / L"Vega.txt") == "format=4\ntraced=0\nsun=0\n" && renderer["lamps_far"] == "2");
    // Path tracing from the chat is the Lighting choice's: the sun on, shadow maps off, path tracing on.
    sent.clear();
    CHECK(command("pt on") == 1);
    frame();
    CHECK(sent == (std::vector<std::string>{ "sun maps off", "sun on", "traced on" }));
    command("pt off"), frame();
    write(characters / L"Uma.txt", "preset=3\nsun=1\n");   // (the file as High, Off, then Sun & Moon Shadows ticked leave it)
    CHECK(command("character Uma") == 1);
    frame();
    CHECK(renderer["sun"] == "1" && renderer["lamps_far"] == "3");
    CHECK(command("character Yuki") == 1);
    frame();
    sent.clear();
    command("pt");
    CHECK(frame() != nullptr && sent.empty());
    command("cel maybe");
    CHECK(frame() == nullptr && sent.empty());
    // An add-on's folder: each file not here yet comes over; one here already stays as it is.
    write(root / L"old" / L"settings.txt", "dlss=3\nframegen=1\nsharpen=0.25\n");
    write(root / L"old" / L"characters" / L"Xan.txt", "dlss=1\n");
    write(root / L"old" / L"characters" / L"Zulu.txt", "dlss=4\n");
    write(root / L"old" / L"characters" / L"not a name.txt", "dlss=4\n");
    CHECK(command(("import " + (root / L"old").string()).c_str()) == 1);
    frame();
    CHECK(read(settings / L"settings.txt") == "dlss=3\nframegen=1\nsharpen=0.25\n" && read(characters / L"Xan.txt") == "dlss=1\n");
    CHECK(read(characters / L"Zulu.txt") == "dlss=2\nsharpen=0.5\nbogus=1\nworld=abc\n" && !std::filesystem::exists(characters / L"not a name.txt"));
    // A character with no file of their own starts from that shared file's look only: not its DLSS or frame generation,
    // which are whichever game's wrote it last (with several games, a main's).
    sent.clear();
    CHECK(command("character Nova") == 1);
    frame();
    CHECK(read(characters / L"Nova.txt") == "format=4\nsharpen=0.25\n");
    CHECK(sent == (std::vector<std::string>{ "defaults", command("sharpen", "0.25") }));
    command("character Yuki"), frame();
    // Every tab drawn (in flat; the VR tab greyed), then closed again, and the lighting tab's own with path tracing on.
    // (A window that sizes itself to what it holds is hidden on its first frame, while ImGui measures it.)
    command("pt on");
    std::vector<Tab> every = tabs();
    every.insert(every.end(), subtabs().begin(), subtabs().end());
    for (const Tab &t : every) {
        CHECK(command(t.word.c_str()) == 1);
        frame();
        ImDrawData *d = frame();
        CHECK(d && d->TotalVtxCount > 0);
    }
    command("pt off");
    command("hide");
    CHECK(frame() == nullptr);
    // What the renderer has to say, in its own words (its values): each line is drawn, a quad for every letter. A zone the
    // game could not load: at the top of the panel, and on the screen with the panel shut. A game with 2 GB of memory: in
    // the panel. The renderer's second program stopped: in the panel, with its Restart button unless the game has to be
    // restarted, and its missing file named (issues 26 and 31).
    const auto quads = [](const std::string &s) { return 4 * int(std::count_if(s.begin(), s.end(), [](char c) { return c != ' '; })); };
    const auto drawn = [&] { frame(); ImDrawData *d = frame(); return d ? d->TotalVtxCount : 0; };   // (the second frame: sized)
    const auto opened = [&] { command("hide"); command(""); return drawn(); };   // (opening reads the values again at once)
    const int plain = opened();
    CHECK(plain > 0 && opened() == plain);
    const std::string zone = "The game could not load this zone, most likely for want of memory: only characters are drawn until "
        "the game is restarted.", memory = "This game has 2 GB of memory to work with, not 4: pol.exe is not large-address-aware.";
    renderer["state_zone_notice"] = zone;
    CHECK(opened() >= plain + quads(zone));
    command("hide");
    CHECK(drawn() >= quads(zone));
    renderer.erase("state_zone_notice");
    renderer["state_memory_notice"] = memory;
    CHECK(opened() >= plain + quads(memory));
    command("hide");
    CHECK(frame() == nullptr);
    renderer.erase("state_memory_notice");
    renderer["state_helper"] = "stopped";
    bool restart = false;
    for (const char *why : { "", "missing", "other version" }) {
        renderer["state_helper_why"] = why;
        const std::string said = helper_stopped({ { "state_helper_why", why } }, restart);
        CHECK(restart == (std::strcmp(why, "other version") != 0) && (said.find("xiris-helper.exe is not in the xiris folder") != std::string::npos) == !std::strcmp(why, "missing"));
        CHECK(opened() >= plain + quads(said) + (restart ? quads("Restart Lighting & Upscaling") : 0));
    }
    renderer.erase("state_helper");
    renderer.erase("state_helper_why");
    CHECK(opened() == plain);
    command("hide");
    CHECK(frame() == nullptr);
    // Windower's add-on asks for the panel's hold on the mouse in a file beside the game's command file: "0" while the
    // panel does not have it; gone when the game closes.
    const auto mouse = root / L"xiris" / L"commands" / (L"look-command-" + std::to_wstring(GetCurrentProcessId()) + L".txt.mouse");
    CHECK(!std::filesystem::exists(mouse) && command("mouse-file") == 1);
    frame();
    CHECK(read(mouse) == "0");
    // Panel Size: the panel's own (never sent), 100% at start, saved with the character's settings; with no window, the
    // panel's size is the interface's own times it.
    CHECK(local("panel_size") && local_start("panel_size") == "100" && local_start("show_fps") == "0" && command("panel_size", "150").empty());
    write(characters / L"Vast.txt", "show_fps=1\npanel_size=1000\n");   // (a size beyond the row's 200% is held to it)
    CHECK(command("character Vast") == 1);
    CHECK(frame() != nullptr && ImGui::GetStyle().FontScaleMain == 2.0f);
    write(characters / L"Wren.txt", "show_fps=1\npanel_size=150\n");
    sent.clear();
    CHECK(command("character Wren") == 1);
    CHECK(frame() != nullptr && ImGui::GetStyle().FontScaleMain == 1.5f);
    CHECK(std::find(sent.begin(), sent.end(), "panel_size=150") == sent.end());
    shutdown();
    CHECK(!std::filesystem::exists(mouse));

    // i18n: strict format_safe checks (including field width/precision, flags, lone `%`, and mismatched specifiers).
    CHECK(format_safe("Settings for %s.", "当前角色配置：%s"));
    CHECK(format_safe("%.0f%% darker", "变暗 %.0f%%"));
    CHECK(format_safe("0%: off.", "0% 为关闭。"));
    CHECK(!format_safe("Settings for %s.", "缺少占位符"));
    CHECK(!format_safe("Settings for %s.", "%s 多一个 %s"));
    CHECK(!format_safe("Settings for %s.", "类型不对 %d"));
    CHECK(!format_safe("Settings for %s.", "%999999999s"));
    CHECK(!format_safe("%.2f units", "%.999f 单位"));
    CHECK(!format_safe("%+.0f%%", "%.0f%%"));
    CHECK(!format_safe("Settings for %s.", "%s 孤立百分号 %"));
    CHECK(!format_safe("%.0f%% darker", "未转义 %.0f%"));
    CHECK(!format_safe("Display", "孤立百分号 %"));
    CHECK(!format_safe("Display", "多出格式符 %s"));
    CHECK(parse_lang_word("auto") == 0 && parse_lang_word("en") == 1 && parse_lang_word("zh-CN") == 2 && parse_lang_word("ja") == 3 && parse_lang_word("bogus") == -1);

    // Stage the repository's shipped lang/*.txt into root\xiris\lang for realistic runtime loading.
    const std::filesystem::path repo_lang = XI12_LANG_DIR;
    const std::filesystem::path shipped = root / L"xiris" / L"lang";
    std::filesystem::create_directories(shipped);
    for (const wchar_t *name : { L"zh-CN.txt", L"ja.txt" }) {
        CHECK(std::filesystem::exists(repo_lang / name));
        std::filesystem::copy_file(repo_lang / name, shipped / name, std::filesystem::copy_options::overwrite_existing);
    }

    // Verify every shipped line in zh-CN.txt and ja.txt is format_safe (0 silently dropped lines).
    for (const wchar_t *name : { L"zh-CN.txt", L"ja.txt" }) {
        const std::string body = read(repo_lang / name);
        size_t pos = 0;
        while (pos < body.size()) {
            size_t end = body.find('\n', pos);
            if (end == std::string::npos) end = body.size();
            const std::string line = body.substr(pos, end - pos);
            pos = end < body.size() ? end + 1 : end;
            if (line.empty() || line[0] == '#') continue;
            const size_t eq = line.find('=');
            CHECK(eq != std::string::npos && eq > 0);
            const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            if (!format_safe(k.c_str(), v.c_str())) {
                std::printf("UNSAFE FORMAT in %ls: %s => %s\n", name, k.c_str(), v.c_str());
                return 1;
            }
            ++checks;
        }
    }

    // PC-wide language persistence, lazy CJK font loading, /xiris lang edge cases, and malformed override rejection.
    write(settings / L"lang" / L"zh-CN.txt",
        "# override test\n"
        "Display=自定义显示\n"
        "Settings for %s.=%999999999s\n"
        "%.0f%% darker=未转义 %.0f%\n"
        "V-Sync=带格式符 %s\n");
    log_lines.clear();
    init(nullptr, root.wstring());
    // Explicit English: NO CJK font loaded (Fonts.Size == 1).
    CHECK(command("lang en") == 1);
    CHECK(command("display") == 1);
    frame(), frame(), frame();   // (a panel made new is measured on three hidden frames)
    {
        ImDrawData *d = frame();
        CHECK(d && d->TotalVtxCount > 0);
        CHECK(ImGui::GetIO().Fonts->Fonts.Size == 1);
        CHECK(tabs()[0].title == "Display");
    }
    // Language persists PC-wide before login, across character login, and across Reset to Defaults (never in character file).
    sent.clear();
    log_lines.clear();
    CHECK(command("lang zh") == 1);
    frame();
    CHECK(read(settings / L"language.txt") == "2\n");
    CHECK(tabs()[0].title == "自定义显示");
    CHECK(std::string(tr("Settings for %s.")) == "当前角色配置：%s");   // field-width override dropped
    CHECK(std::string(tr("%.0f%% darker")) == "变暗 %.0f%%");          // lone-% override dropped
    CHECK(std::string(tr("V-Sync")) == "垂直同步 (V-Sync)");            // stray-%s override dropped
    // Dropped override log names both the file and the offending key.
    CHECK(std::any_of(log_lines.begin(), log_lines.end(), [](const std::string &l) {
        return l.find("zh-CN.txt") != std::string::npos && l.find("Settings for %s.") != std::string::npos;
    }));
    CHECK(ImGui::GetIO().Fonts->Fonts.Size == 2);                       // lazy Chinese font loaded once
    CHECK(command("character Wren") == 1);
    frame();
    CHECK(panel_lang_setting() == 2 && active_lang() == Lang::ZhCN);
    CHECK(read(characters / L"Wren.txt").find("panel_lang") == std::string::npos);
    // /xiris lang (no word) opens Display tab without closing; unknown word keeps panel open and language unchanged.
    CHECK(command("lang") == 1);
    CHECK(command("lang bogus") == 1);
    frame();
    CHECK(panel_lang_setting() == 2 && active_lang() == Lang::ZhCN);
    // Switch to Japanese: loads native Japanese font separately and renders every tab cleanly.
    CHECK(command("lang ja") == 1);
    for (const Tab &t : every) {
        CHECK(command(t.word.c_str()) == 1);
        frame();
        ImDrawData *d = frame();
        CHECK(d && d->TotalVtxCount > 0);
    }
    CHECK(ImGui::GetIO().Fonts->Fonts.Size == 3);
    CHECK(tabs()[0].title == "表示");
    shutdown();

    // Remove test override so full coverage check tests the real shipped zh-CN.txt and ja.txt verbatim.
    std::filesystem::remove(settings / L"lang" / L"zh-CN.txt");
    init(nullptr, root.wstring());

    // Full-panel translation coverage check across ALL 11 tabs (flat & VR) in zh-CN and ja:
    // fails immediately if any English edit silently drops a translation.
    auto allow_same = [](const std::string &s, int lang) {
        if (s.empty()) return true;
        static const std::set<std::string> exact = {
            "VR", "English", "DLAA", "NVIDIA DLSS", "AMD FSR", "NVIDIA DLSS / DLAA", "VR DLSS / DLAA", "AMD Ray Regeneration", "DLSS 5",
            "2x", "3x", "4x", "30", "60", "90", "120", "144", "165", "240", "360", "64", "128", "256", "512",
            "15 FPS", "30 FPS", "60 FPS", "HDR", "100 nits", "150 nits", "200 nits", "250 nits", "300 nits", "400 nits", "600 nits", "800 nits", "1000 nits", "1500 nits", "2000 nits",
            "50%", "60%", "70%", "75%", "80%", "90%", "100%", "110%", "125%", "150%", "175%", "200%",
            "%.0f%%", "%+.0f%%", "%.1f", "%.0f"
        };
        if (exact.count(s)) return true;
        if (lang == 3 && s == "%.2f m") return true;   // meters unit in Japanese
        return false;
    };
    // Extract every `tr("...")` string literal directly from src/native/panel/panel.cpp so rewording panel.cpp
    // cannot silently pass with a stale copied list.
    const std::string panel_src = read(XI12_PANEL_CPP);
    CHECK(!panel_src.empty());
    std::vector<std::string> panel_chrome = { "Off", "On", "Quality", "Balanced", "Performance" };
    for (size_t pos = 0; (pos = panel_src.find("tr(\"", pos)) != std::string::npos;) {
        pos += 4;
        std::string s;
        for (; pos < panel_src.size() && panel_src[pos] != '"'; ++pos) {
            if (panel_src[pos] == '\\' && pos + 1 < panel_src.size()) {
                ++pos;
                s.push_back(panel_src[pos] == 'n' ? '\n' : panel_src[pos]);
            } else {
                s.push_back(panel_src[pos]);
            }
        }
        if (!s.empty()) panel_chrome.push_back(std::move(s));
    }
    CHECK(panel_chrome.size() >= 18);

    // Greyed only where it cannot work: without ray tracing (and with the sun off on a card that has it), what needs
    // neither stays usable, and what needs rays or the sun is greyed.
    {
        set_panel_lang(1, false);
        const auto greyed = [](const char *tab, const Values &v, const char *key) {
            for (const Row &r : rows(tab, v)) if (r.key == key) return r.off ? 1 : 0;
            return -1;   // (not on the tab)
        };
        const Values no_rt = { { "ready", "1" }, { "state_rt", "no" }, { "state_rt_why", "test" }, { "sun", "1" }, { "sun_own", "1" },
            { "lamps_own", "1" }, { "cel", "1" }, { "cel_outline", "0.8" }, { "cel_shade", "0.5" }, { "glows", "1" }, { "shafts", "1" } };
        const Values sun_off = { { "ready", "1" }, { "state_rt", "yes" }, { "sun", "0" }, { "lamps_own", "1" }, { "cel", "1" },
            { "cel_outline", "0.8" }, { "glows", "1" }, { "shafts", "1" } };
        for (const Values *v : { &no_rt, &sun_off }) {
            for (const char *key : { "cel", "cel_outline", "cel_width", "cel_shade", "glows", "glows_still" })
                CHECK(greyed("effects", *v, key) == 0);
            for (const char *key : { "shafts", "mist", "streaks", "lamp_halos" }) CHECK(greyed("effects", *v, key) == 1);
            CHECK(greyed("light", *v, "lamps_far") == 0);
            CHECK(greyed("light", *v, "lamps_own") == 1);
            CHECK(greyed("checks", *v, "view") == 0 && greyed("checks", *v, "sun_stage") == 0);
            CHECK(greyed("checks", *v, "lamps_balls") == (v == &no_rt ? 1 : 0));
        }
        size_t sun_views = 0;   // (without rays, the sun's and GI's views are not offered)
        for (const Row &r : rows("checks", no_rt))
            if (r.key == "view") for (const Item &i : r.items) sun_views += i.value >= 5 && i.value <= 12;
        CHECK(sun_views == 0);
        const Values lit = { { "ready", "1" }, { "state_rt", "yes" }, { "sun", "1" }, { "sun_own", "1" }, { "lamps_own", "1" }, { "shafts", "1" } };
        for (const char *key : { "shafts", "mist", "lamp_halos", "cel" }) CHECK(greyed("effects", lit, key) == 0);
    }

    // Multiple value scenarios so state lines, failure notices, diagnostic view keys and notes are all exercised.
    const std::vector<Values> scenarios = {
        { { "ready", "1" }, { "state_vr", "0" }, { "headset_ready", "1" }, { "state_upscaler", "dlss" },
          { "state_timing", "on" }, { "state_smooth", "51 of 51" }, { "state_world", "1600x900" }, { "state_window", "1600x900" },
          { "dlss", "2" }, { "state_dlss", "on" }, { "framegen", "1" }, { "state_framegen", "on" }, { "state_framegen_made", "1" }, { "state_framegen_vrr", "0" },
          { "sun", "1" }, { "sun_own", "1" }, { "sun_cutouts", "1" }, { "state_sun", "on" }, { "state_sun_casters", "12" }, { "state_sun_shapes", "8" },
          { "state_sun_cutouts", "4" }, { "state_sun_overflow", "2" }, { "material_maps", "1" }, { "state_materials", "10 of 20" },
          { "sun_bounce", "1" }, { "bounce_lamps", "1" }, { "state_bounce", "on" }, { "state_bounce_lamps", "5" },
          { "lamps_own", "1" }, { "state_zone_kind", "to_cave" }, { "state_zone_by", "game" }, { "state_zone_change", "25" }, { "traced", "1" }, { "state_traced", "on" }, { "view", "5" } },
        { { "ready", "1" }, { "state_vr", "0" }, { "state_rt", "yes" }, { "sun", "1" }, { "sun_own", "1" }, { "sun_bounce", "1" }, { "lamps_own", "1" },
          { "state_zone_kind", "cave" }, { "state_zone_by", "light" }, { "traced", "1" }, { "state_traced", "not in caves and indoor zones that keep the game's light" } },
        { { "ready", "1" }, { "state_vr", "0" }, { "state_rt", "yes" }, { "sun", "1" }, { "sun_own", "1" }, { "sun_bounce", "1" }, { "lamps_own", "1" },
          { "traced", "1" }, { "state_traced", "failed" } },
        { { "ready", "1" }, { "state_vr", "0" }, { "state_rt", "yes" }, { "sun", "1" }, { "sun_own", "1" }, { "state_zone_kind", "to_outdoors" },
          { "state_zone_by", "game" }, { "state_zone_change", "60" } },
        { { "ready", "1" }, { "state_vr", "0" }, { "state_rt", "maps" }, { "sun", "1" }, { "sun_own", "1" }, { "state_zone_kind", "cave" }, { "state_zone_by", "game" } },
        { { "ready", "1" }, { "state_vr", "0" }, { "state_rt", "yes" }, { "sun", "1" }, { "sun_own", "1" }, { "state_zone_kind", "outdoors" }, { "state_zone_by", "game" } },
        { { "ready", "1" }, { "state_vr", "0" }, { "state_rt", "yes" }, { "sun", "1" }, { "sun_own", "1" }, { "state_zone_kind", "outdoors" }, { "state_zone_by", "light" } },
        { { "ready", "1" }, { "state_vr", "1" }, { "headset_ready", "1" }, { "state_upscaler", "fsr" },
          { "sun", "1" }, { "sun_own", "1" }, { "sun_bounce", "1" }, { "lamps_own", "1" }, { "traced", "1" }, { "traced_regen", "1" },
          { "state_regen", "unavailable" }, { "state_traced", "on" }, { "view", "11" } },
        { { "ready", "1" }, { "state_vr", "0" }, { "state_upscaler", "dlss" }, { "state_timing", "off" }, { "state_timing_why", "test" },
          { "state_detail", "unavailable" }, { "state_dlss_available", "no" }, { "state_dlss_why", "test" }, { "state_fsr_available", "no" }, { "state_fsr_why", "test" },
          { "dlss", "2" }, { "state_dlss", "failed" }, { "state_dlss_code", "1" }, { "state_fallback", "test" },
          { "framegen", "2" }, { "state_framegen_available", "no" }, { "state_framegen_why", "test" }, { "state_framegen", "failed" }, { "state_framegen_code", "2" },
          { "sun", "1" }, { "sun_own", "1" }, { "state_sun", "waiting" }, { "state_sun_why", "test" }, { "state_sun_own", "unavailable" },
          { "sun_bounce", "1" }, { "state_bounce", "starting" }, { "traced", "1" }, { "state_traced", "waiting" },
          { "state_sun_stage", "unavailable test" }, { "check_on", "sun" }, { "check_off", "traced" }, { "view", "13" } },
        { { "ready", "1" }, { "state_vr", "0" }, { "state_upscaler", "fsr" }, { "state_rt", "no" }, { "state_rt_why", "test" },
          { "state_detail", "changed" }, { "dlss", "0" }, { "state_dlss", "making" },
          { "framegen", "2" }, { "state_framegen", "on" }, { "state_framegen_by", "fsr" }, { "state_framegen_most", "1" },
          { "sun", "1" }, { "state_sun", "unavailable" }, { "state_sun_code", "3" }, { "view", "1" } },
        { { "ready", "1" }, { "state_vr", "0" }, { "state_upscaler", "dlss" }, { "state_dlss", "stalled" },
          { "framegen", "1" }, { "state_framegen", "waiting" }, { "sun", "0" }, { "sun_own", "0" }, { "state_sun", "starting" }, { "view", "9" } },
    };

    for (int lang : { 2, 3 }) {
        set_panel_lang(lang, false);
        for (const std::string &s : panel_chrome) {
            if (!allow_same(s, lang) && std::string(tr(s.c_str())) == s) {
                std::printf("UNTRANSLATED panel chrome (lang=%d): %s\n", lang, s.c_str());
                return 1;
            }
            ++checks;
        }
        // Check all three helper_stopped() messages translate in zh-CN and ja.
        for (const char *why : { "", "missing", "other version" }) {
            bool r1 = false, r2 = false;
            set_panel_lang(1, false);
            const std::string en_msg = helper_stopped({ { "state_helper_why", why } }, r1);
            set_panel_lang(lang, false);
            const std::string loc_msg = helper_stopped({ { "state_helper_why", why } }, r2);
            CHECK(r1 == r2 && loc_msg != en_msg);
        }
        // Snapshot English first so we can assert every row/item/help/state/note changed in zh-CN and ja.
        // The tabs' titles, the lighting tab's own and the lighting modes' names.
        set_panel_lang(1, false);
        std::vector<std::string> en_titles;
        for (const Tab &t : tabs()) en_titles.push_back(t.title);
        for (const Tab &t : subtabs()) en_titles.push_back(t.title);
        for (int m = 0; m < 4; ++m) en_titles.push_back(lighting_name(m));
        set_panel_lang(lang, false);
        std::vector<std::string> loc_titles;
        for (const Tab &t : tabs()) loc_titles.push_back(t.title);
        for (const Tab &t : subtabs()) loc_titles.push_back(t.title);
        for (int m = 0; m < 4; ++m) loc_titles.push_back(lighting_name(m));
        for (size_t i = 0; i < en_titles.size(); ++i)
            if (!allow_same(en_titles[i], lang) && loc_titles[i] == en_titles[i]) {
                std::printf("UNTRANSLATED tab (lang=%d): %s\n", lang, en_titles[i].c_str());
                return 1;
            }
        for (const Values &v : scenarios) {
            set_panel_lang(1, false);
            const std::vector<std::string> words = pages();
            std::map<std::string, std::vector<Row>> en_rows;
            for (const std::string &w : words) en_rows[w] = rows(w, v);

            set_panel_lang(lang, false);
            for (size_t ti = 0; ti < words.size(); ++ti) {
                const std::vector<Row> lr = rows(words[ti], v);
                const std::vector<Row> &er = en_rows[words[ti]];
                CHECK(lr.size() == er.size());
                std::set<std::string> unique_labels;
                for (size_t ri = 0; ri < lr.size(); ++ri) {
                    if (lr[ri].kind != Kind::State && lr[ri].kind != Kind::Heading && lr[ri].kind != Kind::Modes && lr[ri].kind != Kind::View)
                        CHECK(unique_labels.insert(lr[ri].label).second);
                    auto check_field = [&](const char *kind_name, const std::string &en_s, const std::string &loc_s) {
                        if (en_s.empty() || allow_same(en_s, lang)) return;
                        ++checks;
                        if (loc_s == en_s) {
                            std::printf("UNTRANSLATED %s (lang=%d, tab=%s): %s\n",
                                kind_name, lang, words[ti].c_str(), en_s.c_str());
                            std::exit(1);
                        }
                    };
                    check_field("label", er[ri].label, lr[ri].label);
                    check_field("help", er[ri].help, lr[ri].help);
                    check_field("fmt", er[ri].fmt, lr[ri].fmt);
                    check_field("none", er[ri].none, lr[ri].none);
                    check_field("note", er[ri].note, lr[ri].note);
                    CHECK(lr[ri].items.size() == er[ri].items.size());
                    for (size_t ii = 0; ii < lr[ri].items.size(); ++ii) {
                        check_field("item", er[ri].items[ii].label, lr[ri].items[ii].label);
                        check_field("group", er[ri].items[ii].group, lr[ri].items[ii].group);
                    }
                }
            }
        }
    }
    shutdown();
    set_panel_lang(0, false);
    std::filesystem::remove_all(root);
    std::printf("settings panel: %u checks passed\n", checks);
    return 0;
}
