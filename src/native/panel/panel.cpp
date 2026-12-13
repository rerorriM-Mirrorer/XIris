// The settings panel (panel.hpp): what the add-ons' panels did, in the renderer. Each character's settings are kept in
// xiris\settings\characters\<name>.txt beside d3d8.dll and sent again when that character logs in (one with no file of
// their own starts from the look in settings.txt beside it); everything else is the renderer's own start values. Copy
// From takes another character's look (look_from: not their DLSS, frame rate or other settings of this PC's own). Reset
// to Defaults puts every setting back to the start values (the renderer's "defaults"), a right-click one setting, or
// the settings under a row (default_<key> in the values). The headset's own settings are the renderer's (vr-settings.ini).
#include "panel.hpp"
#include "panel_i18n.hpp"
#include "panel_rows.hpp"
#include "../look_settings.hpp"
#include "xi.hpp"
#include "file_layout.hpp"
#include "imgui.h"
#include "imgui_internal.h"   // (ImGuiWindow: the panel window's hidden frames)
#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace xi12::panel {
namespace {
using Saved = std::unordered_map<std::string, std::string>;

std::mutex queue_mutex;
std::vector<std::string> queue;   // commands, run at the next frame (on the render thread)

HWND window = nullptr;
std::wstring folder;   // ...\xiris\settings\ (with its backslash)
std::string layout;    // panel-layout.ini there (ImGui's window places), UTF-8
ImGuiContext *context = nullptr;
bool panel_made = false;   // this context's panel window made (panel_window)
ImFont *font_en = nullptr, *font_zh = nullptr, *font_ja = nullptr;
float scale_now = 0;
LARGE_INTEGER ticks_per_second{}, last_tick{};

bool open = false;
int select_tab = -1, select_sub = -1;
Values values;
ULONGLONG values_at = 0;
Saved saved;
bool applied = false, save_failed = false;
ULONGLONG next_try = 0;
std::string character, copy_from;   // (the character logged in, empty before)
std::vector<std::string> others_list;
ULONGLONG others_at = 0;
double fps_since = -1;
int fps_frames = 0;
std::string fps_text;

// The game window's mouse, as FFXI's own message loop takes it off the queue (the game's thread): queued for ImGui while
// anything shows, and kept from the game while ImGui has it.
std::atomic<bool> active{false}, mouse_taken{false};
struct Event { int button; bool down; float wheel; };
std::mutex event_mutex;
std::vector<Event> events;
bool swallowed[3] = {};   // a button whose press the game never saw: its release is kept from it too
// Under Windower the game gets its clicks ahead of the filter here: Windower's add-on keeps them from it instead, by
// this file beside the game's command file ("1" while the panel has the mouse), once it asks for it ("mouse-file").
std::wstring mouse_file_name, mouse_file;
int mouse_written = -1;
void tell_mouse(bool taken) {
    if (mouse_file.empty() || int(taken) == mouse_written) return;
    HANDLE f = CreateFileW(mouse_file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD n = 0;
    if (WriteFile(f, taken ? "1" : "0", 1, &n, nullptr) && n == 1) mouse_written = taken;
    CloseHandle(f);
}

const char *const DLSS_NAMES[] = {"Off", "DLAA", "Quality", "Balanced", "Performance"};

std::string value(const std::string &key) { auto it = values.find(key); return it == values.end() ? std::string() : it->second; }
std::string text(double n) { char s[32]; snprintf(s, sizeof s, "%.6g", n); return s; }
bool number(const std::string &s, double &out) {
    if (s.empty()) return false;
    char *end = nullptr;
    out = std::strtod(s.c_str(), &end);
    return end && !*end;
}
bool same(const std::string &a, const std::string &b) {
    double x, y;
    return number(a, x) && number(b, y) ? std::fabs(x - y) <= 1e-6 * (std::max)(1.0, std::fabs(x)) : a == b;
}
bool valid_name(const std::string &name) {   // a character's name: it names their file
    if (name.empty() || name.size() > 32) return false;
    for (char c : name) if (!std::isalnum(static_cast<unsigned char>(c))) return false;
    return true;
}
std::wstring wide(const std::string &s, UINT page = CP_UTF8) {
    std::wstring w(s.size(), L'\0');
    w.resize(MultiByteToWideChar(page, 0, s.data(), int(s.size()), w.data(), int(w.size())));
    return w;
}
std::string narrow(const std::wstring &w) {
    std::string s(w.size() * 3, '\0');
    s.resize(WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), int(s.size()), nullptr, nullptr));
    return s;
}

bool send(const std::string &line) { return !line.empty() && xi12_look_command(line.c_str()) != 0; }
bool read_values() {
    static std::vector<char> buffer(16384);
    const unsigned need = xi12_look_values(buffer.data(), unsigned(buffer.size()));
    if (need >= buffer.size()) { buffer.resize(need + 4096); xi12_look_values(buffer.data(), unsigned(buffer.size())); }
    Values v;
    for (const char *p = buffer.data(); *p;) {
        const char *end = std::strchr(p, '\n');
        if (!end) end = p + std::strlen(p);
        if (const char *eq = static_cast<const char *>(std::memchr(p, '=', end - p))) v.emplace(std::string(p, eq), std::string(eq + 1, end));
        p = *end ? end + 1 : end;
    }
    for (const auto &k : order())   // (the panel's own, beside the renderer's)
        if (local(k)) { auto it = saved.find(k); v[k] = it == saved.end() ? local_start(k) : it->second; }
    v["panel_lang"] = text(panel_lang_setting());   // PC-wide: independent of character settings
    v["lighting"] = text(lighting(v));               // (the Lighting choice: the sun's, shadow maps' and path tracing's switches)
    values = std::move(v);
    values_at = GetTickCount64();
    return value("ready") == "1";
}

// A name Windows keeps for a device, in any case: Windows 10 reads Con.txt as the console. Such a character's file is
// Con_.txt (no character's name has a "_", so no other file is named so).
bool device_name(std::string name) {
    for (char &c : name) c = char(std::toupper(static_cast<unsigned char>(c)));
    return name == "CON" || name == "PRN" || name == "AUX" || name == "NUL" ||
           (name.size() == 4 && (!name.compare(0, 3, "COM") || !name.compare(0, 3, "LPT")) && std::isdigit(static_cast<unsigned char>(name[3])));
}
std::wstring character_file(const std::string &name) {
    return folder + L"characters\\" + wide(name) + (device_name(name) ? L"_" : L"") + L".txt";
}
// A file from before the lighting choice (no format line): what its values meant then.
void from_older(Saved &s) {
    // Sharpening started at 30 %, now 10 %: the old start moves with it, any other value stays.
    if (const auto it = s.find("sharpen"); it != s.end() && same(it->second, "0.3")) it->second = "0.1";
}
// A file from before one upscaling mode (format 2 or older): path tracing had a mode of its own (traced_dlss, 1 to 4; 0
// "the Upscaling tab's"). With path tracing chosen that mode becomes the Upscaling tab's, so the picture and speed stay.
void one_upscaling_mode(Saved &s, double traced_dlss) {
    const auto has = [&](const char *k) { return s.find(k) != s.end(); };
    const bool pt = num(s, "traced") != 0 && (!has("sun") || num(s, "sun") != 0) && num(s, "sun_maps") == 0;
    if (pt && traced_dlss >= 1 && traced_dlss <= 4) s["dlss"] = text(traced_dlss);
}
// A file from before Effect Lighting's groups (format 3 or older): Spell & Ability Lighting (spell_light) was the strength
// of every effect but weapon glows, so each group it covered keeps it.
void effect_groups(Saved &s) {
    if (const auto it = s.find("spell_light"); it != s.end())
        for (const char *k : { "ability_light", "skill_light", "monster_light", "pet_light", "craft_light" }) s.emplace(k, it->second);
}
// Settings as key=value lines (a file's, or a settings code's), into `into`: only remembered keys with numbers.
void read_text(const std::string &lines, Saved &into) {
    int format = 1;
    bool lamps_gi_off = false;   // the switch Lamps & Torches in GI, now Lamp GI Intensity's 0 %
    double traced_dlss = 0;      // path tracing's own upscaling mode, before format 3
    for (size_t at = 0; at < lines.size();) {
        size_t end = lines.find('\n', at);
        if (end == std::string::npos) end = lines.size();
        const std::string line = lines.substr(at, end - at);
        at = end + 1;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq), v = line.substr(eq + 1);
        v.resize(std::strcspn(v.c_str(), " \t\r\n"));
        double n;
        if (key == "format" && number(v, n)) { format = int(n); continue; }
        // Path tracing's Character Brightness saved before it took in the sun's share (traced_characters): that 1.3 is
        // today's 1, so it comes over divided by 1.3 and the character looks as it did.
        if (key == "traced_characters" && number(v, n)) key = "traced_bodies", v = text(std::clamp(n / 1.3, 0.5, 3.0));
        if (key == "bounce_lamps" && number(v, n) && n == 0) lamps_gi_off = true;
        if (key == "traced_dlss" && number(v, n)) traced_dlss = n;
        if (remembered(key) && number(v, n)) into[key] = v;
    }
    if (lamps_gi_off) into["bounce_lamp_strength"] = "0";
    if (format < 2) from_older(into);
    if (format < 3) one_upscaling_mode(into, traced_dlss);
    if (format < 4) effect_groups(into);
}
bool read_into(const std::wstring &path, Saved &into) {
    FILE *f = _wfopen(path.c_str(), L"r");
    if (!f) return false;
    std::string body;
    char b[4096];
    for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) body.append(b, n);
    fclose(f);
    read_text(body, into);
    return true;
}
void write_saved() {
    if (character.empty()) return;   // (before login: in use, not saved)
    const std::wstring path = character_file(character), aside = path + L".tmp";
    FILE *f = _wfopen(aside.c_str(), L"w");
    save_failed = !f;   // said in the panel
    if (!f) return;
    fprintf(f, "format=4\n");   // (read_into: what an older file meant)
    for (const auto &k : order())
        if (auto it = saved.find(k); it != saved.end()) fprintf(f, "%s=%s\n", k.c_str(), it->second.c_str());
    // written aside, then put in place: a game stopped halfway never leaves half a file
    save_failed = fclose(f) != 0 || !MoveFileExW(aside.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}
void load_saved(const std::string &name) {
    saved.clear();
    // (a file saved before under the device's own name, where Windows allows one: moved to the name used now, kept if one is there)
    if (device_name(name)) MoveFileExW((folder + L"characters\\" + wide(name) + L".txt").c_str(), character_file(name).c_str(), 0);
    if (read_into(character_file(name), saved)) return;
    Saved old;   // (the look of whichever game wrote that file last, not its DLSS, frame rate or other own settings)
    read_into(folder + L"settings.txt", old);
    saved = look_from(std::move(old), {});
    if (!saved.empty()) write_saved();
}

// A change: sent at once; remembered unless it is a check or a slider still being dragged (remembered when let go).
bool effects_open = false;   // Effect Lighting's own window (effects_window)
void set(const std::string &key, const std::string &v, bool keep = true) {
    if (key == "effect_window") { effects_open = true; return; }   // (its button on the Lighting tab)
    if (key == "panel_lang") {
        set_panel_lang(int(std::strtod(v.c_str(), nullptr)), true);
        values[key] = text(panel_lang_setting());
        return;
    }
    if (local(key)) { values[key] = saved[key] = v; write_saved(); return; }
    if (const auto *lines = headset_actions(key)) { for (const auto &line : *lines) send("headset " + line); return; }
    if (headset(key)) {   // the headset's own: the renderer keeps them (its 'save')
        if (send("headset " + headset_line(key, v))) values[key] = v;
        if (keep) send("headset save");
        return;
    }
    // The Lighting choice: the sun's, shadow maps' and path tracing's switches, each saved as itself.
    if (key == "lighting") {
        for (const auto &[k, x] : lighting_keys(int(std::strtod(v.c_str(), nullptr)))) set(k, x, keep);
        values[key] = text(lighting(values));
        return;
    }
    // A preset of Off (an older word for it) is the Lighting choice's Off: the preset saved before stays.
    if (key == "preset" && std::strtod(v.c_str(), nullptr) == native::LookPresetOff) { set("lighting", "0", keep); return; }
    if (send(command(key, v))) values[key] = v;
    if (key == "preset") after_preset(saved, values);
    if (keep && remembered(key)) { saved[key] = v; write_saved(); }
}
void remember(const std::string &key) {
    if (headset(key)) { send("headset save"); return; }
    if (remembered(key) && values.count(key)) { saved[key] = values[key]; write_saved(); }
}
// A pick in a list or of a mode: sent when it changes the value; the value in use is only remembered (sending a DLSS mode
// again would make DLSS anew). A preset is set either way: Off in use is the sun's switch, not a preset to remember.
void pick(const std::string &key, double v) { if (num(values, key) != v || key == "preset") set(key, text(v)); else remember(key); }
// One setting back to its start value, and no longer saved; the headset's own are left as they are.
void to_default(const std::string &key) {
    if (key == "panel_lang") { set("panel_lang", "0"); return; }
    if (headset(key) || headset_actions(key)) return;
    auto d = values.find("default_" + key);
    const std::string start = local(key) ? local_start(key) : d == values.end() ? std::string() : d->second;
    if (!start.empty() && start != value(key)) set(key, start);
    if (key != "preset" && saved.erase(key)) write_saved();   // (the saved preset stays under Off, as when Off is picked)
}
// A row's reset (its mark, its right-click): a row with settings under it puts back what its `resets` names (rows()), the
// file written once; any other row its own.
void reset(const Row &r) {
    if (r.resets.empty()) return to_default(r.key);
    for (const auto &[k, v] : section_defaults(r, values)) set(k, v, false);
    bool forgot = false;
    for (const std::string &k : r.resets) forgot |= saved.erase(k) > 0;
    if (forgot) write_saved();
}
void reset_all() {
    send("defaults");
    saved.clear();
    write_saved();
    values_at = 0;   // (read again at once)
}
// The character logged in, from the add-ons. Every setting goes back to its start value before theirs are sent: what was
// changed before login, or by the character before, is not theirs.
void set_character(const std::string &name) {
    if (name == character) return;
    send("defaults"), values_at = 0;
    character = name, copy_from.clear(), others_at = 0;
    load_saved(name);
    applied = false, next_try = 0;
}
// Once the character is known and the renderer is ready: what they changed before, once, where it is not so already.
void apply_saved(ULONGLONG now) {
    if (applied || character.empty() || now < next_try) return;
    next_try = now + 500;
    if (!read_values()) return;
    for (const auto &k : order()) {
        auto it = saved.find(k);
        if (it == saved.end() || local(k)) continue;
        if (auto v = values.find(k); v != values.end() && same(v->second, it->second)) continue;
        if (send(command(k, it->second))) read_values();   // (a preset moves others)
    }
    applied = true;
}
// Copy From: the other characters with saved settings on this PC (looked at every 2 s while the panel is open).
const std::vector<std::string> &others(ULONGLONG now) {
    if (others_at && now - others_at < 2000) return others_list;
    others_at = now, others_list.clear();
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((folder + L"characters\\*.txt").c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return others_list;
    do {
        std::wstring file = d.cFileName;
        std::string name = narrow(file.substr(0, file.size() - 4));
        if (!name.empty() && name.back() == '_' && device_name(name.substr(0, name.size() - 1))) name.pop_back();   // (character_file)
        if (valid_name(name) && name != character) others_list.push_back(name);
    } while (FindNextFileW(h, &d));
    FindClose(h);
    std::sort(others_list.begin(), others_list.end());
    return others_list;
}
void use_settings(Saved s) {
    saved = std::move(s);
    write_saved();
    send("defaults");
    applied = false, next_try = 0, values_at = 0;
}
// Copy From, and a settings code from someone else: their look, with this character's own settings (frame rate,
// upscaling, DLSS, frame generation, VR, the screen's HDR) kept.
void copy_settings(const std::string &name) {
    Saved s;
    if (read_into(character_file(name), s)) use_settings(look_from(std::move(s), saved));
}
bool import_code(const std::string &code) {
    const std::string lines = from_code(code);
    if (lines.empty()) return false;
    Saved s;
    read_text(lines, s);
    use_settings(look_from(std::move(s), saved));
    return true;
}
// The settings an older panel (an add-on's) kept in `from`: each file that is not here yet comes over, once.
void import_from(const std::wstring &from) {
    bool any = CopyFileW((from + L"\\settings.txt").c_str(), (folder + L"settings.txt").c_str(), TRUE) != 0;
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((from + L"\\characters\\*.txt").c_str(), &d);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring file = d.cFileName;
            if (valid_name(narrow(file.substr(0, file.size() - 4))))
                any |= CopyFileW((from + L"\\characters\\" + file).c_str(), (folder + L"characters\\" + file).c_str(), TRUE) != 0;
        } while (FindNextFileW(h, &d));
        FindClose(h);
    }
    if (any) xi12::log("native: panel: settings brought over from an add-on's folder");
    if (any && !character.empty() && saved.empty()) { load_saved(character); applied = false, next_try = 0; }
}

// A's fork: the lights this fork adds, by command (//xiris under Windower, /xiris under Ashita), set as the panel sets
// them: sent and saved for this character. Returns false when the words are none of these.
//   light [on|off]                 the personal light; alone: on or off in turn
//   light intensity <percent>      0 to 300          light range <units>      2 to 15 (also strength, reach)
//   light height <units>           0.5 to 4          light colour <name|0-5>  lantern candle white moon crystal rose
//   light when always|dark|night   dark: at night and in dark zones
//   light flicker <percent>        0 to 100: how much it wavers, as a candle flame does
//   target [on|off]                the light at your target's feet; target strength|reach|height|colour as light's
//   target move fade|glide         how it goes to a new target
//   named [on|off]                 lights on things named in xiris\named-lights.txt
//   spellfade <seconds>            spells' light fading after them, 0 to 5
// Each says what it did on the screen for 3 seconds with the panel shut (the panel shows the values when open).
std::string said;            // what the last such command did, on the screen a moment with the panel shut
ULONGLONG said_until = 0;
void say(const std::string &text) { said = text, said_until = GetTickCount64() + 3000; }
bool fork_light_command(const std::string &words) {
    char what[16] = "", setting[16] = "", value[32] = "";
    if (std::sscanf(words.c_str(), "%15s %15s %31s", what, setting, value) < 1) return false;
    const std::string w = what, s = setting, v = value;
    const auto number = [](const std::string &text, double lo, double hi, double scale, std::string &out) {
        char *end = nullptr;
        const double n = std::strtod(text.c_str(), &end);
        if (text.empty() || *end) return false;
        char b[32];
        std::snprintf(b, sizeof b, "%.3f", (std::min)(hi, (std::max)(lo, n)) / scale);
        out = b;
        return true;
    };
    std::string out;
    if (w == "spellfade") {
        if (number(s, 0, 5, 1, out)) set("spell_fade", out), say("Spell light fade: " + s + " s");
        else say("//xiris spellfade <seconds, 0 to 5>");
        return true;
    }
    if (w == "named") {
        if (s == "on" || s == "off") set("named", s == "on" ? "1" : "0"), say(std::string("Named lights: ") + s);
        else { const bool on = num(values, "named") == 0; set("named", on ? "1" : "0"); say(on ? "Named lights: on" : "Named lights: off"); }
        return true;
    }
    if (w != "light" && w != "target") return false;
    const std::string key = w == "light" ? "personal" : "target";
    const std::string name = key == "personal" ? "Personal light" : "Target light";
    if (s.empty()) { const bool on = num(values, key) == 0; set(key, on ? "1" : "0"); say(name + (on ? ": on" : ": off")); return true; }
    if (s == "on" || s == "off") { set(key, s == "on" ? "1" : "0"); say(name + ": " + s); return true; }
    const bool strength = s == "strength" || s == "intensity" || s == "brightness", reach = s == "reach" || s == "range";
    const bool known = strength || reach || s == "height" || s == "colour" || s == "color" || s == "flicker" ||
        (key == "personal" && s == "when") || (key == "target" && s == "move");
    if (!known || v.empty()) {
        say("//xiris " + w + " [on|off] | intensity <%> | range <units> | height <units> | colour <name> | " +
            (key == "personal" ? "flicker <%> | when always|dark|night" : "move fade|glide"));
        return true;
    }
    say(name + " " + s + ": " + v);
    if (strength && number(v, 0, 300, 100, out)) set(key + "_strength", out);
    else if (reach && number(v, 2, 15, 1, out)) set(key + "_reach", out);
    else if (key == "personal" && s == "flicker" && number(v, 0, 100, 100, out)) set("personal_flicker", out);
    else if (s == "height" && number(v, key == "personal" ? 0.5 : 0, key == "personal" ? 4 : 3, 1, out)) set(key + "_height", out);
    else if (s == "colour" || s == "color") {
        static const char *const names[] = { "lantern", "candle", "white", "moon", "crystal", "rose" };
        for (int i = 0; i < 6; ++i) if (v == names[i]) out = std::to_string(i);
        if (out.empty()) number(v, 0, 5, 1, out);
        if (!out.empty()) set(key + "_colour", std::to_string(int(std::atof(out.c_str()) + 0.5)));
    } else if (key == "personal" && s == "when") {
        if (v == "always") set("personal_when", "0");
        else if (v == "dark") set("personal_when", "1");
        else if (v == "night") set("personal_when", "2");
    } else if (key == "target" && s == "move") {
        if (v == "fade") set("target_glide", "0");
        else if (v == "glide") set("target_glide", "1");
    }
    return true;
}

// A setting from the chat: "on" and "off" (or "graphics on|off") switch XIris Graphics, "cel on|off" Cel Shading, "hdr on|off" HDR, "pt
// on|off" Path Tracing (on: the Lighting choice's; off: back to ray tracing), "preset off|low|medium|high|ultra" the Quality
// Preset (off: the Lighting choice's Off). Set as its row in the panel sets it, so it is kept for the character. False for
// any other words.
bool chat_setting(const std::string &words) {
    char a[16]{}, b[16]{}, extra[2]{};
    const int n = std::sscanf(words.c_str(), "%15s %15s %1s", a, b, extra);
    const std::string name = n == 2 ? a : n == 1 ? "graphics" : "", word = n == 2 ? b : a;
    static const std::unordered_map<std::string, std::string> switches = { { "graphics", "look" }, { "cel", "cel" }, { "pt", "traced" }, { "hdr", "hdr" } };
    if (const auto s = switches.find(name); s != switches.end() && (word == "on" || word == "off")) {
        if (name == "pt" && word == "on") set("lighting", "3");
        else set(s->second, word == "on" ? "1" : "0");
        return true;
    }
    static const std::vector<std::string> presets = { "low", "medium", "high", "ultra", "off" };   // (the row's values from 1)
    const auto p = std::find(presets.begin(), presets.end(), word);
    if (name != "preset" || p == presets.end()) return false;
    set("preset", text(double(p - presets.begin() + 1)));
    return true;
}

void run(const std::string &words) {
    if (chat_setting(words)) return;
    if (words.empty() || words == "hide") {   // ("hide": shut, for /xirisvr hide)
        open = words.empty() && !open;
        if (open) values_at = 0;
    } else if (words == "fps") {
        auto it = saved.find("show_fps");
        set("show_fps", it != saved.end() && it->second == "1" ? "0" : "1");
    } else if (words == "lang") {
        open = true, select_tab = tab_of("display"), values_at = 0;
    } else if (!words.compare(0, 5, "lang ")) {
        const std::string arg = words.substr(5);
        const int l = parse_lang_word(arg);
        if (l >= 0) set("panel_lang", text(l));
        else xi12::log("native: panel: unknown language '%s' (use auto, en, zh or ja)", arg.c_str());
    } else if (words == "effects") {   // (the Lighting tab with Effect Lighting's own window)
        open = true, effects_open = true, select_tab = tab_of("light"), select_sub = -1, values_at = 0;
    } else if (words == "recenter") {
        send("headset recenter");
    } else if (words == "mouse-file") {
        mouse_file = mouse_file_name, mouse_written = -1;
    } else if (!words.compare(0, 10, "character ")) {
        set_character(words.substr(10));
    } else if (!words.compare(0, 7, "import ")) {
        import_from(wide(words.substr(7), CP_ACP));   // (the add-ons' paths are in the game's code page)
    } else if (fork_light_command(words)) {   // (A's fork: light, target, named, spellfade)
    } else if (int sub = -1, tab = tab_of(words, &sub); tab >= 0) {
        open = true, select_tab = tab, select_sub = sub, values_at = 0;
    } else {
        open = !open;   // (any other word: as the command alone)
    }
}

// FFXI reads its clicks, and its camera dragged with a button held, from the mouse messages as its message loop takes them
// (PeekMessageA), before they reach the window; it asks Windows nothing else about the mouse (no DirectInput mouse, no
// GetAsyncKeyState). Returns true when the game must not see the message: a press the panel takes, its release, and the
// wheel while the panel has the mouse. Until a press the panel took is let go, the game's mouse messages say that button
// is up (under Windower too, whose add-on keeps the press itself from here).
bool keep_from_game(UINT m, WPARAM &w) {
    static WPARAM held = 0, hidden = 0;
    const WPARAM buttons = w & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON);
    if (mouse_taken.load()) hidden |= buttons & ~held;
    held = buttons, hidden &= buttons;
    w &= ~hidden;
    int button = -1;
    bool down = false;
    switch (m) {
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: button = 0, down = true; break;
    case WM_LBUTTONUP: button = 0; break;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: button = 1, down = true; break;
    case WM_RBUTTONUP: button = 1; break;
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: button = 2, down = true; break;
    case WM_MBUTTONUP: button = 2; break;
    case WM_MOUSEWHEEL:
        if (!active.load()) return false;
        { std::lock_guard<std::mutex> lock(event_mutex); events.push_back({-1, false, GET_WHEEL_DELTA_WPARAM(w) / float(WHEEL_DELTA)}); }
        return mouse_taken.load();
    default: return false;
    }
    if (active.load()) { std::lock_guard<std::mutex> lock(event_mutex); events.push_back({button, down, 0}); }
    if (down) return swallowed[button] = mouse_taken.load();
    const bool was = swallowed[button];
    swallowed[button] = false;
    return was;
}
using Peek = BOOL(WINAPI *)(LPMSG, HWND, UINT, UINT, UINT);
Peek game_peek = nullptr;
void **peek_slot = nullptr;   // FFXiMain.dll's import of PeekMessageA
BOOL WINAPI peek(LPMSG msg, HWND h, UINT first, UINT last, UINT remove) {
    const BOOL got = game_peek(msg, h, first, last, remove);
    // shortcut: a message only looked at (PM_NOREMOVE) is passed as it is; FFXI takes each one off the queue as it reads it
    if (got && msg && (remove & PM_REMOVE) && msg->hwnd == window && msg->message >= WM_MOUSEFIRST && msg->message <= WM_MOUSELAST &&
        keep_from_game(msg->message, msg->wParam))
        msg->message = WM_NULL;
    return got;
}
void **import_slot(const wchar_t *module, const char *dll, const char *name) {
    auto *base = reinterpret_cast<BYTE *>(GetModuleHandleW(module));
    if (!base) return nullptr;
    const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + reinterpret_cast<const IMAGE_DOS_HEADER *>(base)->e_lfanew);
    const IMAGE_DATA_DIRECTORY &imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!imports.VirtualAddress) return nullptr;
    for (auto *d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(base + imports.VirtualAddress); d->Name; ++d) {
        if (_stricmp(reinterpret_cast<const char *>(base + d->Name), dll) || !d->OriginalFirstThunk) continue;
        const auto *by_name = reinterpret_cast<const IMAGE_THUNK_DATA *>(base + d->OriginalFirstThunk);
        auto *slot = reinterpret_cast<IMAGE_THUNK_DATA *>(base + d->FirstThunk);
        for (; by_name->u1.AddressOfData; ++by_name, ++slot)
            if (!IMAGE_SNAP_BY_ORDINAL(by_name->u1.Ordinal) &&
                !std::strcmp(reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(base + by_name->u1.AddressOfData)->Name, name))
                return reinterpret_cast<void **>(&slot->u1.Function);
    }
    return nullptr;
}
bool put(void **slot, void *value) {
    DWORD was = 0;
    if (!VirtualProtect(slot, sizeof *slot, PAGE_EXECUTE_READWRITE, &was)) return false;
    *slot = value;
    VirtualProtect(slot, sizeof *slot, was, &was);
    return true;
}
void follow_game_mouse() {
    void **slot = import_slot(L"FFXiMain.dll", "user32.dll", "PeekMessageA");
    if (slot && *slot != reinterpret_cast<void *>(&peek)) {
        game_peek = reinterpret_cast<Peek>(*slot);
        if (put(slot, reinterpret_cast<void *>(&peek))) peek_slot = slot;
    }
    if (!peek_slot) xi12::log("native: panel: the game's mouse could not be followed: clicks on the panel reach the game too");
}
void unfollow_game_mouse() {
    if (peek_slot && *peek_slot == reinterpret_cast<void *>(&peek)) put(peek_slot, reinterpret_cast<void *>(game_peek));
    peek_slot = nullptr;   // (game_peek stays: the game's thread may still be inside peek)
}

std::wstring windows_fonts_dir() {
    wchar_t fonts[MAX_PATH]{};
    const UINT n = GetWindowsDirectoryW(fonts, MAX_PATH);
    return std::wstring(fonts, n < MAX_PATH ? n : 0) + L"\\Fonts\\";
}
ImFont *load_base_font() {
    ImGuiIO &io = ImGui::GetIO();
    const std::wstring segoe = windows_fonts_dir() + L"segoeui.ttf";
    ImFont *f = GetFileAttributesW(segoe.c_str()) != INVALID_FILE_ATTRIBUTES
                    ? io.Fonts->AddFontFromFileTTF(narrow(segoe).c_str(), 16.0f)
                    : nullptr;
    return f ? f : io.Fonts->AddFontDefault();
}
ImFont *load_cjk_font(std::initializer_list<const wchar_t *> cjk_fonts) {
    ImGuiIO &io = ImGui::GetIO();
    ImFont *f = load_base_font();
    const std::wstring dir = windows_fonts_dir();
    ImFontConfig merge{};
    merge.MergeMode = true;
    for (const wchar_t *name : cjk_fonts) {
        const std::wstring path = dir + name;
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES &&
            io.Fonts->AddFontFromFileTTF(narrow(path).c_str(), 16.0f, &merge) != nullptr)
            break;
    }
    return f;
}
void select_locale_font() {
    ImGuiIO &io = ImGui::GetIO();
    const Lang lang = active_lang();
    if (lang == Lang::ZhCN) {
        if (!font_zh) font_zh = load_cjk_font({L"msyh.ttc", L"simhei.ttf", L"Deng.ttf"});
        io.FontDefault = font_zh ? font_zh : font_en;
    } else if (lang == Lang::Ja) {
        if (!font_ja) font_ja = load_cjk_font({L"YuGothM.ttc", L"YuGothR.ttc", L"meiryo.ttc", L"msgothic.ttc", L"msyh.ttc"});
        io.FontDefault = font_ja ? font_ja : font_en;
    } else {
        io.FontDefault = font_en;
    }
}
void make_context() {
    IMGUI_CHECKVERSION();
    context = ImGui::CreateContext();
    panel_made = false;
    ImGuiIO &io = ImGui::GetIO();
    layout = narrow(folder + L"panel-layout.ini");
    io.IniFilename = layout.c_str();
    io.LogFilename = nullptr;
    io.BackendRendererName = "xiris_d3d8";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    font_en = load_base_font();
    font_zh = font_ja = nullptr;
    io.FontDefault = font_en;
    QueryPerformanceFrequency(&ticks_per_second);
    QueryPerformanceCounter(&last_tick);
}
// As big as Windows' display scaling for the game's screen makes other programs, times Panel Size. The window's DPI is
// that scaling where the game knows of it, and 96 where Windows itself stretches the game's window by it. Drawn in the
// interface's pixels: by their size against the window's.
void scale_to(unsigned height) {
    static const auto dpi_of = reinterpret_cast<UINT(WINAPI *)(HWND)>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    LONG lines = LONG(height);   // the window's height in its own pixels
    if (window) {
        RECT client{};
        if (GetClientRect(window, &client) && client.bottom > 0) lines = client.bottom;
        else if (scale_now) return;   // (minimized: as it was)
    }
    const UINT dpi = dpi_of && window ? dpi_of(window) : 0;
    // (as the FPS counter: the panel's own, at once; held to the row's 50% to 200%, whatever the file says)
    const double saved_size = num(saved, "panel_size"), size = saved_size > 0 ? std::clamp(saved_size, 50.0, 200.0) : 100;
    const float s = (std::max)(0.25f, (dpi ? dpi : 96) / 96.0f * float(height) / float(lines) * float(size) / 100.0f);
    if (std::fabs(s - scale_now) < 0.01f) return;
    scale_now = s;
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    style.ScaleAllSizes(s);
    style.FontSizeBase = 16.0f;
    style.FontScaleMain = s;
    ImGui::GetStyle() = style;
}
void mouse_in(unsigned width, unsigned height) {
    ImGuiIO &io = ImGui::GetIO();
    POINT at{};
    RECT client{};
    // (over the game's window even while it is behind another: the click that brings it forward is the panel's too)
    if (GetCursorPos(&at) && WindowFromPoint(at) == window && ScreenToClient(window, &at) && GetClientRect(window, &client) &&
        client.right > 0 && client.bottom > 0 && PtInRect(&client, at))
        io.AddMousePosEvent(at.x * float(width) / client.right, at.y * float(height) / client.bottom);   // (the interface's pixels)
    else
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    std::vector<Event> now;
    { std::lock_guard<std::mutex> lock(event_mutex); now.swap(events); }
    // Under Windower its add-on keeps clicks on the panel from the game, and so from the game's message loop here too
    // (Windower sees them first): the buttons are read as they are instead, a press and release between two frames included.
    const bool read_buttons = !mouse_file.empty();
    for (const Event &e : now) {
        if (e.button < 0) io.AddMouseWheelEvent(0, e.wheel);
        else if (!read_buttons) io.AddMouseButtonEvent(e.button, e.down);
    }
    if (read_buttons) {
        const bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0;   // (the keys are the physical buttons)
        const int keys[3] = {swapped ? VK_RBUTTON : VK_LBUTTON, swapped ? VK_LBUTTON : VK_RBUTTON, VK_MBUTTON};
        for (int b = 0; b < 3; ++b) {
            const SHORT state = GetAsyncKeyState(keys[b]);
            if ((state & 1) && !(state & 0x8000)) io.AddMouseButtonEvent(b, true);
            io.AddMouseButtonEvent(b, (state & 0x8000) != 0);
        }
    }
}

void help(const std::string &text) {
    if (text.empty()) return;
    ImGui::SameLine();
    ImGui::TextDisabled("?");   // (small, after the name: hovering it shows the help)
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}
bool right_clicked(const Row &r) { return !r.off && ImGui::IsItemClicked(ImGuiMouseButton_Right); }
// A value as its row shows it: a slider's through its format, a switch's on or off, a choice's or a mode's name.
std::string shown(const Row &r, const std::string &v) {
    double n = 0;
    if (!number(v, n)) return v;
    char s[96];
    switch (r.kind) {
    case Kind::Toggle: return tr(n != 0 ? "On" : "Off");
    case Kind::Slider: snprintf(s, sizeof s, r.fmt.empty() ? "%.3g" : r.fmt.c_str(), n * r.scale); return s;
    case Kind::Modes: return n == 1 && !r.dlaa.empty() ? r.dlaa : n >= 0 && n <= 4 ? tr(DLSS_NAMES[int(n)]) : v;
    case Kind::Choice:
        for (const Item &it : r.items) if (it.value == n) return it.label;
        return v;
    default: return v;
    }
}
// The reset mark beside a setting changed from its default, or beside a row with settings under it changed: a small
// circling arrow; a click puts the default back (reset).
void reset_mark(const Row &r) {
    if (!r.reset) return;
    ImGui::SameLine();
    const float size = ImGui::GetTextLineHeight(), height = ImGui::GetFrameHeight();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool hit = ImGui::InvisibleButton(("##reset_" + r.key).c_str(), ImVec2(size, height));
    const bool hover = ImGui::IsItemHovered();
    ImDrawList *draw = ImGui::GetWindowDrawList();
    const ImU32 colour = ImGui::GetColorU32(hover ? ImGuiCol_Text : ImGuiCol_TextDisabled);
    const ImVec2 mid(at.x + size * 0.5f, at.y + height * 0.5f);
    const float pi = 3.14159265f, radius = size * 0.3f, from = -pi * 0.5f + 0.7f, line = (std::max)(1.0f, size * 0.09f);
    draw->PathArcTo(mid, radius, from, from + pi * 1.6f, 16);
    draw->PathStroke(colour, 0, line);
    // the arrow at the arc's start, pointing back along it (anticlockwise)
    const ImVec2 tip(mid.x + radius * std::cos(from), mid.y + radius * std::sin(from));
    const ImVec2 along(std::sin(from), -std::cos(from)), out(std::cos(from), std::sin(from));
    const float a = size * 0.22f;
    draw->AddTriangleFilled(ImVec2(tip.x + along.x * a, tip.y + along.y * a), ImVec2(tip.x + out.x * a * 0.7f, tip.y + out.y * a * 0.7f),
                            ImVec2(tip.x - out.x * a * 0.7f, tip.y - out.y * a * 0.7f), colour);
    const std::string start = local(r.key) ? local_start(r.key) : r.key == "panel_lang" ? "0" : value("default_" + r.key);
    if (hover) {
        const bool own = std::find(r.resets.begin(), r.resets.end(), r.key) != r.resets.end();   // (a slider's)
        char tip_text[256];
        if (r.resets.empty()) snprintf(tip_text, sizeof tip_text, tr("Reset to %s"), shown(r, start).c_str());
        else snprintf(tip_text, sizeof tip_text, own ? tr("Reset %s and the settings under it") : tr("Reset the settings under %s"), r.label.c_str());
        ImGui::SetTooltip("%s", tip_text);
    }
    if (hit) reset(r);
}
const Set set_fn = [](const std::string &key, const std::string &v) { set(key, v); };
const Send send_fn = [](const std::string &line) { send(line); };

// A dim line that wraps at the panel's edge rather than widening it (the panel sizes itself to its settings).
void dim_line(const std::string &text) {
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextDisabled("%s", text.c_str());
    ImGui::PopTextWrapPos();
}
// Every dropdown one width: the longest choice in any of the panel's dropdowns, with room for its arrow and a little more.
// Worked out again each second and when the text's size changes (some choices follow the values, the language changes
// them all).
float combo_width() {
    static float width = 0, font = 0;
    static double at = -10;
    const double now = ImGui::GetTime();
    if (font == ImGui::GetFontSize() && now - at < 1) return width;
    font = ImGui::GetFontSize(), at = now;
    float most = 0;
    const auto take = [&](const std::string &s) { most = (std::max)(most, ImGui::CalcTextSize(s.c_str()).x); };
    std::vector<std::string> pages = { "top" };
    for (const Tab &t : tabs()) if (t.word != "lighting") pages.push_back(t.word);
    for (const Tab &t : subtabs()) pages.push_back(t.word);
    pages.push_back("effect_lights");
    for (const std::string &p : pages)
        for (const Row &r : rows(p, values))
            if (r.kind == Kind::Choice) {
                take(r.none);
                for (const Item &it : r.items) take(it.label);
            }
    for (const std::string &n : others_list) take(n);
    return width = most + 2 * ImGui::GetStyle().FramePadding.x + ImGui::GetFrameHeight() + font * 0.5f;
}
void row(const Row &r) {
    if (r.kind == Kind::Heading) { ImGui::Spacing(); ImGui::SeparatorText(r.label.c_str()); return; }
    if (r.kind == Kind::State) { dim_line(r.label); return; }
    if (r.pair) {   // beside the switch before it, at the panel's middle when that is free
        ImGui::SameLine();
        const float x = ImGui::GetWindowPos().x + ImGui::GetStyle().WindowPadding.x + 300 * scale_now;
        if (ImGui::GetCursorScreenPos().x < x) ImGui::SetCursorScreenPos(ImVec2(x, ImGui::GetCursorScreenPos().y));
    }
    const float indent = r.pair ? 0 : r.indent * 16 * scale_now;
    if (indent > 0) ImGui::Indent(indent);
    ImGui::BeginDisabled(r.off);
    const double current = num(values, r.key);
    switch (r.kind) {
    case Kind::Toggle: {
        bool on = current != 0;
        if (ImGui::Checkbox(r.label.c_str(), &on)) set(r.key, on ? "1" : "0");
        if (right_clicked(r)) reset(r);
        break;
    }
    case Kind::Slider: {
        float t = float(current * r.scale);
        if (ImGui::SliderFloat(r.label.c_str(), &t, float(r.lo), float(r.hi), r.fmt.empty() ? nullptr : r.fmt.c_str(), ImGuiSliderFlags_AlwaysClamp))
            set(r.key, text(t / r.scale), false);
        if (ImGui::IsItemDeactivatedAfterEdit()) remember(r.key);
        if (right_clicked(r)) reset(r);
        break;
    }
    case Kind::Choice: {
        std::string preview = r.none.empty() ? text(current) : r.none;
        for (const Item &it : r.items) if (it.value == current) preview = it.label;
        ImGui::SetNextItemWidth(combo_width());
        const bool opened = ImGui::BeginCombo(r.label.c_str(), preview.c_str());
        if (right_clicked(r)) reset(r);
        if (opened) {
            for (const Item &it : r.items)
                if (ImGui::Selectable(it.label.c_str(), it.value == current, it.off ? ImGuiSelectableFlags_Disabled : 0)) pick(r.key, it.value);
            ImGui::EndCombo();
        }
        break;
    }
    case Kind::Modes: {
        ImGui::TextUnformatted(r.label.c_str());
        for (int i = r.first; i < 5; ++i) {
            const std::string name = (i == 1 && !r.dlaa.empty() ? r.dlaa : std::string(tr(DLSS_NAMES[i]))) + "##" + r.key;   // (FSR's Native AA in DLAA's place)
            if (ImGui::RadioButton(name.c_str(), current == i)) pick(r.key, i);
            if (right_clicked(r)) reset(r);
            if (i < 4) ImGui::SameLine();
        }
        break;
    }
    case Kind::View: {
        ImGui::Text("%s:", r.label.c_str());
        int n = 0;   // (three a line, each group on its own lines under its name)
        for (const Item &it : r.items) {
            if (!it.group.empty()) { ImGui::TextDisabled("%s", it.group.c_str()); n = 0; }
            if (n++ % 3) ImGui::SameLine();
            if (ImGui::RadioButton((it.label + "##view").c_str(), current == it.value) && current != it.value) send("view " + it.word);
        }
        break;
    }
    case Kind::Button:
        if (ImGui::Button(r.label.c_str()) && r.act) r.act(set_fn, send_fn);
        break;
    default: break;
    }
    ImGui::EndDisabled();
    help(r.help);
    reset_mark(r);
    if (!r.note.empty()) {
        const float in = ImGui::CalcTextSize("    ").x;
        ImGui::Indent(in);
        dim_line(r.note);
        ImGui::Unindent(in);
    }
    if (indent > 0) ImGui::Unindent(indent);
}

void draw(const std::vector<Row> &list) { for (const Row &r : list) row(r); }
// A tab's rows in a part of their own that scrolls when the panel would grow past 85% of the screen's height: what is
// over the tabs and the lines under them stay in view.
// As wide as the panel's other lines (the top, the tabs, and the footer as last drawn), so its headings reach the panel's
// edge; never from the panel's own width, or the panel could not narrow again (another tab, a smaller Panel Size).
float footer_right = 0, footer_seen = 0;   // where the footer's lines end, from the panel's left: the frame before, this one
void footer_end() { footer_seen = (std::max)(footer_seen, ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x); }
void page(const std::vector<Row> &list) {
    const ImGuiStyle &s = ImGui::GetStyle();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float over = at.y - ImGui::GetWindowPos().y;
    const float under = 2 * ImGui::GetFrameHeightWithSpacing() + 2 * s.ItemSpacing.y + s.WindowPadding.y;   // (the footer)
    const float most = (std::max)(160 * scale_now, ImGui::GetIO().DisplaySize.y * 0.85f - over - under);
    const float wide = (std::max)(ImGui::GetCurrentWindow()->DC.CursorMaxPos.x, ImGui::GetWindowPos().x + footer_right) - at.x;
    ImGui::SetNextWindowSizeConstraints(ImVec2((std::max)(0.f, wide), 0), ImVec2(FLT_MAX, (std::max)(0.f, most)));
    if (ImGui::BeginChild("##xiris_page", ImVec2(0, 0), ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY)) draw(list);
    ImGui::EndChild();
}

void copy_row(ULONGLONG now) {
    if (character.empty()) return;
    ImGui::TextDisabled(tr("Settings for %s."), character.c_str());
    footer_end();
    // A settings code to post online, and one from someone else: through the clipboard.
    ImGui::SameLine();
    if (ImGui::Button((std::string(tr("Share")) + "##xiris_share").c_str())) ImGui::SetClipboardText(to_code(saved, 3).c_str());
    help(tr("Puts a settings code for your look on the clipboard, to post for others. Frame rate, upscaling, DLSS, frame generation and VR settings are left out, and so are HDR's switch and its two brightness values, which are your screen's."));
    ImGui::SameLine();
    // Import reads the clipboard only when Paste is pressed, keeps only the code's own settings (never other text that was
    // copied), and shows them before anything changes.
    static std::string pasted;
    static bool no_code = false;
    if (ImGui::Button((std::string(tr("Import")) + "##xiris_import").c_str())) pasted.clear(), no_code = false, ImGui::OpenPopup("##xiris_import");
    help(tr("Takes a settings code someone posted: copy it, press Import, then Paste. Your frame rate, upscaling, DLSS, frame generation and VR settings are kept, and so are HDR's switch and its two brightness values."));
    footer_end();
    if (ImGui::BeginPopup("##xiris_import")) {
        if (pasted.empty()) {
            ImGui::TextUnformatted(no_code ? tr("No XIris settings code on the clipboard.") : tr("Copy a settings code, then press Paste."));
            if (ImGui::Button((std::string(tr("Paste")) + "##xiris_import").c_str())) {
                const char *clip = ImGui::GetClipboardText();
                const std::string lines = from_code(clip ? clip : "");
                pasted.clear(), no_code = lines.empty();
                if (!no_code) {
                    pasted = "XIris:" + lines;
                    std::replace(pasted.begin(), pasted.end(), '\n', ';');
                    pasted.pop_back();   // (the last line's)
                }
            }
        } else {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30);
            ImGui::TextUnformatted(pasted.c_str());
            ImGui::PopTextWrapPos();
            ImGui::Text(tr("Replace %s's settings with this code?"), character.c_str());
            if (ImGui::Button((std::string(tr("Apply")) + "##xiris_import").c_str())) { import_code(pasted); ImGui::CloseCurrentPopup(); }
        }
        ImGui::SameLine();
        if (ImGui::Button((std::string(tr("Cancel")) + "##xiris_import").c_str())) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    const auto &list = others(now);
    if (list.empty()) return;
    if (std::find(list.begin(), list.end(), copy_from) == list.end()) copy_from = list[0];
    ImGui::SameLine();
    ImGui::SetNextItemWidth(combo_width());
    if (ImGui::BeginCombo((std::string(tr("Copy From")) + "##xiris_copy").c_str(), copy_from.c_str())) {
        for (const auto &n : list) if (ImGui::Selectable(n.c_str(), n == copy_from)) copy_from = n;
        ImGui::EndCombo();
    }
    help(tr("Another character's saved settings: the characters that changed a setting in XIris on this PC."));
    ImGui::SameLine();
    if (ImGui::Button((std::string(tr("Copy")) + "##xiris_copy").c_str())) ImGui::OpenPopup("##xiris_copy");
    {
        char tip[512];
        snprintf(tip, sizeof tip, tr("Replaces %s's look with the chosen character's, at once and at every login. %s's frame rate, upscaling, DLSS, frame generation and VR settings are kept, and so are HDR's switch and its two brightness values."),
                 character.c_str(), character.c_str());
        help(tip);
        footer_end();
    }
    if (ImGui::BeginPopup("##xiris_copy")) {
        ImGui::Text(tr("Replace %s's settings with %s's?"), character.c_str(), copy_from.c_str());
        if (ImGui::Button((std::string(tr("Copy Settings")) + "##xiris_copy").c_str())) { copy_settings(copy_from); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button((std::string(tr("Cancel")) + "##xiris_copy").c_str())) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

ImVec2 panel_right;   // (beside the panel's right edge: where Effect Lighting's window first opens)
void panel_window(ULONGLONG now) {
    footer_right = footer_seen, footer_seen = 0;
    ImGui::SetNextWindowSize(ImVec2(560 * scale_now, 0), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("XIris", &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        // ImGui measures a window it makes on one hidden frame, at almost no width when a saved size is in
        // panel-layout.ini: the lines that wrap at the panel's edge break after every word there, so the first frame
        // shown would be far too tall. More hidden frames measure them at the panel's own width, and let the tab's
        // scrolling part (page) take its size before the panel takes it from that.
        if (!panel_made) ImGui::GetCurrentWindow()->HiddenFramesCannotSkipItems = 3, panel_made = true;
        if (value("ready") != "1") {
            ImGui::TextUnformatted(tr("XIris is starting."));
        } else {
            // What the game itself lacks, in the renderer's words: a zone it could not load, a game with 2 GB of memory.
            for (const char *k : {"state_zone_notice", "state_memory_notice"})
                if (const auto t = value(k); !t.empty()) ImGui::TextWrapped("%s", t.c_str());
            // The renderer's second program (lighting and upscaling) stopped: it starts again by itself, three times at most.
            if (value("state_helper") == "stopped") {
                bool restart = false;
                const std::string t = helper_stopped(values, restart);
                ImGui::TextWrapped("%s", t.c_str());
                if (restart && ImGui::Button(tr("Restart Lighting & Upscaling"))) send("helper on");
            }
            draw(rows("top", values));   // XIris Graphics, Lighting, Quality
            ImGui::Spacing();
            const int mode = lighting(values);
            bool sub_drawn = false;
            if (ImGui::BeginTabBar("##xiris_tabs")) {
                const auto &all = tabs();
                for (int i = 0; i < int(all.size()); ++i) {
                    const bool lit = all[i].word == "lighting";   // (the lighting chosen: its name, and no tab while it is Off)
                    if (lit && !mode) continue;
                    const bool away = all[i].vr && value("state_vr") != "1";   // (the VR tab outside the headset: there, greyed)
                    ImGui::BeginDisabled(away);
                    const std::string tab_label = (lit ? lighting_name(mode) : all[i].title) + "###tab_" + all[i].word;
                    const bool shown = ImGui::BeginTabItem(tab_label.c_str(), nullptr, select_tab == i ? ImGuiTabItemFlags_SetSelected : 0);
                    ImGui::EndDisabled();
                    if (!shown) continue;
                    if (lit && ImGui::BeginTabBar("##xiris_lighting")) {
                        sub_drawn = true;
                        const auto &subs = subtabs();
                        for (int j = 0; j < int(subs.size()); ++j) {
                            if (subs[j].word == "quality" && mode != 3) continue;   // (path tracing's own)
                            const std::string sub_label = subs[j].title + "###sub_" + subs[j].word;
                            if (ImGui::BeginTabItem(sub_label.c_str(), nullptr, select_sub == j ? ImGuiTabItemFlags_SetSelected : 0)) {
                                page(rows(subs[j].word, values));
                                ImGui::EndTabItem();
                            }
                        }
                        ImGui::EndTabBar();
                    } else if (!lit) {
                        page(rows(all[i].word, values));
                    }
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
            // An inner tab asked for with the lighting tab waits until that tab's contents show: ImGui shows a newly picked
            // tab's contents the frame after (with Lighting Off there is none to wait for).
            select_tab = -1;
            if (sub_drawn || !mode) select_sub = -1;
            ImGui::Separator();
            ImGui::TextDisabled("%s", save_failed ? tr("Changes could not be saved for the next start.")
                                      : character.empty() ? tr("Changes apply at once, until you log in: then your character's saved settings load.")
                                      : tr("Changes apply at once and are saved. Right-click a setting to reset it."));
            ImGui::SameLine();
            if (ImGui::Button(tr("Reset to Defaults"))) ImGui::OpenPopup("##xiris_reset");
            help(tr("Every setting back to XIris's starting values, at once and at the next start. The VR tab's headset placement settings are kept."));
            footer_end();
            if (ImGui::BeginPopup("##xiris_reset")) {
                ImGui::TextUnformatted(tr("Put every setting back to XIris's starting values?"));
                if (ImGui::Button((std::string(tr("Reset Everything")) + "##xiris_reset").c_str())) { reset_all(); ImGui::CloseCurrentPopup(); }
                ImGui::SameLine();
                if (ImGui::Button((std::string(tr("Cancel")) + "##xiris_reset").c_str())) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            copy_row(now);
        }
        if (!ImGui::GetCurrentWindow()->Hidden)   // (not on its measuring frames)
            panel_right = ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowSize().x + 8 * scale_now, ImGui::GetWindowPos().y);
    }
    ImGui::End();
}

constexpr ImGuiWindowFlags CORNER = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar |
    ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
// The FPS counter (panel fps): the game's frames over each half second, and under them what reaches the eye beside them,
// as the renderer counts it: frame generation's frames (FG) or the headset's moved pictures (SW, spacewarp).
// Effect Lighting's own window, from its button on the Lighting tab, while the panel is open.
void effects_window() {
    if (panel_right.x <= 0) return;   // (until the panel has been measured: it opens beside it)
    ImGui::SetNextWindowSize(ImVec2(460 * scale_now, 0), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(panel_right, ImGuiCond_FirstUseEver);
    const std::string title = std::string(tr("Effect Lighting")) + "###xiris_effects";
    if (ImGui::Begin(title.c_str(), &effects_open, ImGuiWindowFlags_AlwaysAutoResize)) draw(rows("effect_lights", values));
    ImGui::End();
}
void fps_window() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    const double s = double(t.QuadPart) / ticks_per_second.QuadPart;
    if (fps_since < 0) fps_since = s, fps_frames = 0;
    ++fps_frames;
    if (s - fps_since >= 0.5) {
        char line[64];
        int n = snprintf(line, sizeof line, "FPS %.0f", fps_frames / (s - fps_since));
        const std::string kind = value("state_shown");
        const double shown = num(values, "state_shown_fps");
        if ((kind == "fg" || kind == "sw") && shown > 0) snprintf(line + n, sizeof line - n, "\n%s %.0f", kind == "fg" ? "FG" : "SW", shown);
        fps_text = line, fps_since = s, fps_frames = 0;
    }
    if (fps_text.empty()) return;
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.6f);
    if (ImGui::Begin("##xiris_fps", nullptr, CORNER | ImGuiWindowFlags_AlwaysAutoResize)) ImGui::TextUnformatted(fps_text.c_str());
    ImGui::End();
}
// A zone the game could not load is said on the screen too, with the panel shut.
void notice_window(const std::string &notice) {
    ImGui::SetNextWindowPos(ImVec2(10, 60 * scale_now), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(420 * scale_now, 0), ImGuiCond_Always);
    if (ImGui::Begin("##xiris_notice", nullptr, CORNER)) ImGui::TextWrapped("%s", notice.c_str());
    ImGui::End();
}
}

void init(HWND w, const std::wstring &dll_folder) {
    window = w;
    folder = dll_folder + L"\\xiris\\settings\\";
    CreateDirectoryW((dll_folder + L"\\xiris").c_str(), nullptr);
    CreateDirectoryW(folder.c_str(), nullptr);
    CreateDirectoryW((folder + L"characters").c_str(), nullptr);
    init_i18n(dll_folder);
    mouse_file_name = xi12::layout::folder(dll_folder, L"commands") + L"look-command-" + std::to_wstring(GetCurrentProcessId()) + L".txt.mouse";   // (look_settings.cpp's own_file)
    follow_game_mouse();
    xi12::native::look_settings_panel(&command);
    applied = false, next_try = 0;   // a new graphics device starts from the start values: the character's are sent again
}

void shutdown() {
    xi12::native::look_settings_panel(nullptr);
    active = false, mouse_taken = false;
    unfollow_game_mouse();
    if (!mouse_file.empty()) DeleteFileW(mouse_file.c_str());
    mouse_file.clear(), mouse_written = -1;
    if (context) ImGui::DestroyContext(context);
    context = nullptr, font_en = font_zh = font_ja = nullptr, scale_now = 0, window = nullptr;
}

bool character_applied() { return applied && !character.empty(); }

int command(const char *words) {
    std::string w = words ? words : "";
    while (!w.empty() && (w.back() == ' ' || w.back() == '\r' || w.back() == '\n')) w.pop_back();
    if (!w.compare(0, 9, "character") && (w.size() == 9 || w[9] == ' ') && !valid_name(w.size() > 10 ? w.substr(10) : "")) return 0;
    std::lock_guard<std::mutex> lock(queue_mutex);
    queue.push_back(std::move(w));
    return 1;
}

ImDrawData *frame(unsigned width, unsigned height) {
    std::vector<std::string> now_queue;
    { std::lock_guard<std::mutex> lock(queue_mutex); now_queue.swap(queue); }
    for (const auto &words : now_queue) run(words);
    const ULONGLONG now = GetTickCount64();
    apply_saved(now);
    auto fps = saved.find("show_fps");
    const bool fps_on = fps != saved.end() && fps->second == "1";
    if (!values_at || now - values_at >= (open ? 250u : fps_on ? 500u : 1000u)) read_values();
    std::string notice = open ? std::string() : value("state_zone_notice");
    if (notice.empty() && !open && now < said_until) notice = said;   // (A's fork: what a light command did)
    const bool shows = open || fps_on || !notice.empty();
    active = shows;
    if (!shows || !width || !height) {
        mouse_taken = false, fps_since = -1;
        tell_mouse(false);
        return nullptr;
    }
    if (!context) make_context();
    ImGui::SetCurrentContext(context);
    select_locale_font();
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(width), float(height));
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    io.DeltaTime = (std::max)(1e-4f, float(double(t.QuadPart - last_tick.QuadPart) / ticks_per_second.QuadPart));
    last_tick = t;
    scale_to(height);
    mouse_in(width, height);
    ImGui::NewFrame();
    if (open) panel_window(now);
    if (open && effects_open && value("ready") == "1") effects_window();
    if (fps_on) fps_window();
    else fps_since = -1;
    if (!notice.empty()) notice_window(notice);
    ImGui::Render();
    mouse_taken = io.WantCaptureMouse;
    tell_mouse(mouse_taken);
    return ImGui::GetDrawData();
}
}
