#pragma once
// The settings panel's tabs and rows: what is in each tab, what each row needs, and what it does under path tracing and in
// VR. The panel (panel.cpp) draws them; the commands are the renderer's (look_settings.cpp). Labels use the usual names for
// graphics settings; every label is drawn once (ImGui tells rows apart by it). Plain logic, no ImGui and no Windows, so the
// offline test (tests/panel-test.cpp) runs it.
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace xi12::panel {
// The renderer's values (xi12_look_values: key=value lines, the headset's own among them), plus the panel's own (show_fps).
// A key that is not there is "nil": absent, not empty.
using Values = std::unordered_map<std::string, std::string>;
double num(const Values &v, const std::string &key);   // the value as a number, 0 when absent or not a number

// A choice's or a view's entry: its value and label; a view's also its `view` word and, on the first of a group, the group's
// name. `off`: shown, not to be picked (a lighting mode this card cannot run).
struct Item { double value; std::string label, word, group; bool off = false; };
enum class Kind { Toggle, Slider, Choice, Heading, State, Modes, View, Button };
using Set = std::function<void(const std::string &key, const std::string &value)>;   // a change, as the player's (sent, saved)
using Send = std::function<void(const std::string &line)>;                           // a renderer command, as it is
struct Row {
    Kind kind = Kind::State;
    std::string key, label, help;
    double lo = 0, hi = 0, scale = 1;   // Slider: the value times scale, lo to hi, shown through fmt
    std::string fmt;
    std::vector<Item> items;   // Choice, View
    std::string none;          // Choice: shown when no item has the value (the preset's "Custom")
    std::string dlaa;          // Modes: mode 1's name when not DLAA (FSR's Native AA)
    int first = 0;             // Modes: the first mode offered (1: no Off, while path tracing needs the upscaler)
    int indent = 0;            // under the row it needs
    bool off = false;          // greyed: what it needs is off (worked out in full by rows())
    std::string why;           // greyed while path tracing runs, and why
    std::string part;          // a note while path tracing runs: it acts only in part
    std::string vr_why;        // greyed in the headset, and why
    std::string vr_note;       // a note in the headset
    bool headset = false;      // one of the headset's own settings (needs headset_ready)
    bool check = false;        // a diagnostic: sent, never saved
    bool rays = false;         // needs ray tracing: greyed while shadow maps stand in for it (rows() marks whole tabs too)
    bool any_card = false;     // works without ray tracing and our own light: never greyed for them by rows()
    std::string note;          // the line under it, worked out by rows()
    bool pair = false;         // a switch drawn beside the one before it
    bool reset = false;        // changed from its default: the reset mark beside it (rows())
    std::vector<std::string> resets;   // a row with settings under it: what its reset puts back (rows()); else only itself
    std::function<void(const Set &, const Send &)> act;   // Button
};

struct Tab { std::string word, title; bool vr = false; };
const std::vector<Tab> &tabs();      // the first, "lighting", is the chosen lighting mode's (shown unless it is Off)
const std::vector<Tab> &subtabs();   // the lighting tab's own; "quality" only with path tracing
// The tab a word opens (old words too: "upscaling", "pt"...), its index in tabs(), and in `sub` the lighting tab's own
// (its index in subtabs(), else -1); -1 if none.
int tab_of(const std::string &word, int *sub = nullptr);
// The rows of a tab or a lighting tab's own from the values, each with `off`, `note`, `pair` and `reset` worked out; States
// without text are left out. "top": what is over the tabs (XIris Graphics, Lighting, Quality).
std::vector<Row> rows(const std::string &tab, const Values &v);
// The lighting chosen (0 Off, 1 Shadow Maps, 2 Ray Tracing, 3 Path Tracing), from the sun's, shadow maps' and path
// tracing's switches; the settings that choose one, in the order they are set; and its name.
int lighting(const Values &v);
std::vector<std::pair<std::string, std::string>> lighting_keys(int mode);
std::string lighting_name(int mode);
bool changed(const Values &v, const std::string &key);   // a remembered setting away from its default (default_<key>)
// The reset of a row with settings under it (its `resets`): each one changed, with its default (default_<key>), in the
// panel's order. DLSS 5 Preset is not among them: it would move the dials under DLSS 5 again, and follows them back.
std::vector<std::pair<std::string, std::string>> section_defaults(const Row &r, const Values &v);

// The renderer command that sets a setting to a value (as the renderer reports it: "1", "0.500"); empty for a key without one.
std::string command(const std::string &key, const std::string &value);
const std::vector<std::string> &order();   // what is saved, in the order it is sent at start
bool remembered(const std::string &key);   // in order()
bool local(const std::string &key);        // kept by the panel, never sent to the renderer (show_fps, panel_size)
// A settings code to post online: "XIris:format=3;key=value;..." with the look only, never this PC's own (frame rate,
// upscaling, DLSS, frame generation, VR, the panel's). from_code gives its key=value lines (whitespace a post added
// dropped), or "" when it is no code; only shared keys pass.
bool shared(const std::string &key);
std::string to_code(const std::unordered_map<std::string, std::string> &saved, int format);
std::string from_code(const std::string &code);
// Another's settings for a character (Copy From, a settings code, the shared file an older add-on kept): the look from
// `theirs`, everything that is not shared from `mine`. So a multiboxer's alts never take the main's DLSS that way.
std::unordered_map<std::string, std::string> look_from(std::unordered_map<std::string, std::string> theirs,
                                                       const std::unordered_map<std::string, std::string> &mine);
std::string local_start(const std::string &key);   // such a setting's start value
// The headset's own settings (the renderer's VR settings, kept in its vr-settings.ini): their name there and whether they
// take whole numbers; nullptr for any other key.
struct Headset { const char *name; bool whole; };
const Headset *headset(const std::string &key);
std::string headset_line(const std::string &key, const std::string &value);   // e.g. "ui_dist 1.5", "level 1"
const std::vector<std::string> *headset_actions(const std::string &key);      // the headset buttons' lines, in order; else nullptr
// The line over the tabs when the renderer's second program (lighting and upscaling) has stopped, and whether its Restart
// button can help.
std::string helper_stopped(const Values &v, bool &restart);
// A quality preset picked: the saved copies of what it sets (the renderer's preset_keys) are forgotten.
void after_preset(std::unordered_map<std::string, std::string> &saved, const Values &v);
}
