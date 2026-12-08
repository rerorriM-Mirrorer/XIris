#include "panel_i18n.hpp"
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace xi12 { void log(const char *fmt, ...); }   // the renderer's log (src/front/host.cpp)
namespace xi12::panel {
namespace {
int current_setting = 0;   // 0 = Auto, 1 = En, 2 = ZhCN, 3 = Ja
Lang current_lang = Lang::En;
unsigned generation = 1;
std::wstring shipped_dir, override_dir, setting_file;
std::unordered_map<std::string, std::string> translations;

std::string narrow_utf8(const std::wstring &w) {
    if (w.empty()) return {};
    std::string s(w.size() * 3, '\0');
    s.resize(WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), int(s.size()), nullptr, nullptr));
    return s;
}

const char *lang_code(Lang lang) {
    switch (lang) {
    case Lang::ZhCN: return "zh-CN";
    case Lang::Ja: return "ja";
    default: return "en";
    }
}

Lang detect_system_lang() {
    const LANGID id = GetUserDefaultUILanguage();
    const WORD primary = PRIMARYLANGID(id), sub = SUBLANGID(id);
    if (primary == LANG_CHINESE && (sub == SUBLANG_CHINESE_SIMPLIFIED || sub == SUBLANG_CHINESE_SINGAPORE))
        return Lang::ZhCN;
    if (primary == LANG_JAPANESE) return Lang::Ja;
    return Lang::En;
}

Lang resolve_lang(int setting) {
    switch (setting) {
    case 1: return Lang::En;
    case 2: return Lang::ZhCN;
    case 3: return Lang::Ja;
    default: return detect_system_lang();
    }
}

// Strict printf-format scanner: records the entire specifier (flags, width, precision, length, conversion) and returns
// false on any lone or unrecognized `%` (including `%n` / `%p`).
bool parse_printf_sig(const char *s, std::string &sig) {
    sig.clear();
    if (!s) return true;
    for (const char *p = s; *p; ++p) {
        if (*p != '%') continue;
        const char *q = p + 1;
        if (*q == '%') { p = q; continue; }
        while (*q && std::strchr("-+0123456789.", *q)) ++q;
        if (*q == 'l' && q[1] == 'l') q += 2;
        if (!*q || !std::strchr("sdiuxXfgce", *q)) return false;
        sig.append(p, size_t(q - p + 1));
        sig.push_back('|');
        p = q;
    }
    return true;
}

std::string unescape(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            const char c = s[i + 1];
            if (c == 'n') { out.push_back('\n'); ++i; continue; }
            if (c == 't') { out.push_back('\t'); ++i; continue; }
            if (c == '\\') { out.push_back('\\'); ++i; continue; }
        }
        out.push_back(s[i]);
    }
    return out;
}

bool load_file(const std::wstring &path) {
    FILE *f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    std::string content;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) content.append(buf, n);
    fclose(f);
    size_t pos = content.size() >= 3 && static_cast<unsigned char>(content[0]) == 0xEF &&
                 static_cast<unsigned char>(content[1]) == 0xBB && static_cast<unsigned char>(content[2]) == 0xBF ? 3 : 0;
    unsigned dropped = 0;
    while (pos < content.size()) {
        size_t end = content.find('\n', pos);
        if (end == std::string::npos) end = content.size();
        size_t len = end - pos;
        if (len > 0 && content[pos + len - 1] == '\r') --len;
        std::string line = content.substr(pos, len);
        pos = end < content.size() ? end + 1 : end;
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        std::string key = unescape(line.substr(0, eq));
        std::string val = unescape(line.substr(eq + 1));
        if (key.empty() || val.empty()) continue;
        if (!format_safe(key.c_str(), val.c_str())) {
            if (dropped < 8)
                xi12::log("native: panel: %s: dropped unsafe format translation for '%s'", narrow_utf8(path).c_str(), key.c_str());
            ++dropped;
            continue;
        }
        translations[std::move(key)] = std::move(val);
    }
    if (dropped > 8) xi12::log("native: panel: %s: dropped %u translations with mismatched format specifiers in total", narrow_utf8(path).c_str(), dropped);
    return true;
}

void reload_translations() {
    translations.clear();
    const char *code = lang_code(current_lang);
    const std::wstring file = std::wstring(code, code + std::strlen(code)) + L".txt";
    if (current_lang != Lang::En && !shipped_dir.empty()) load_file(shipped_dir + L"\\" + file);
    if (!override_dir.empty()) load_file(override_dir + L"\\" + file);
}

int read_saved_setting() {
    if (setting_file.empty()) return 0;
    FILE *f = _wfopen(setting_file.c_str(), L"r");
    if (!f) return 0;
    char buf[64]{};
    const bool got = fgets(buf, sizeof buf, f) != nullptr;
    fclose(f);
    if (!got) return 0;
    char *end = nullptr;
    const long v = std::strtol(buf, &end, 10);
    return end != buf && v >= 0 && v <= 3 ? int(v) : 0;
}

void write_saved_setting(int setting) {
    if (setting_file.empty()) return;
    const std::wstring aside = setting_file + L".tmp";
    FILE *f = _wfopen(aside.c_str(), L"w");
    if (!f) return;
    fprintf(f, "%d\n", setting);
    if (fclose(f) == 0) MoveFileExW(aside.c_str(), setting_file.c_str(), MOVEFILE_REPLACE_EXISTING);
}

void apply_setting(int setting, bool force_reload, bool save) {
    const int clamped = setting >= 0 && setting <= 3 ? setting : 0;
    const Lang resolved = resolve_lang(clamped);
    const bool changed = clamped != current_setting || resolved != current_lang;
    current_setting = clamped;
    current_lang = resolved;
    if (save) write_saved_setting(clamped);
    if (force_reload || changed) {
        reload_translations();
        ++generation;
    }
}
}

void init_i18n(const std::wstring &dll_folder) {
    shipped_dir = dll_folder + L"\\xiris\\lang";
    override_dir = dll_folder + L"\\xiris\\settings\\lang";
    setting_file = dll_folder + L"\\xiris\\settings\\language.txt";
    apply_setting(read_saved_setting(), true, false);
}

int panel_lang_setting() { return current_setting; }
void set_panel_lang(int setting, bool save) { apply_setting(setting, false, save); }
Lang active_lang() { return current_lang; }
unsigned lang_generation() { return generation; }

int parse_lang_word(const std::string &word) {
    std::string w = word;
    std::transform(w.begin(), w.end(), w.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (w == "auto" || w == "system") return 0;
    if (w == "en" || w == "en-us" || w == "english") return 1;
    if (w == "zh" || w == "zh-cn" || w == "cn" || w == "chinese") return 2;
    if (w == "ja" || w == "jp" || w == "ja-jp" || w == "japanese") return 3;
    return -1;
}

bool format_safe(const char *key, const char *val) {
    if (!key || !val) return false;
    std::string key_sig, val_sig;
    const bool key_valid = parse_printf_sig(key, key_sig);
    const bool key_is_printf = key_valid && (!key_sig.empty() || std::strstr(key, "%%") != nullptr);
    if (key_is_printf) return parse_printf_sig(val, val_sig) && val_sig == key_sig;
    // Plain-text key (not passed to printf): allow natural percentages like "100%", but reject lone `%` or stray specifiers.
    for (const char *p = val; *p; ++p) {
        if (*p != '%') continue;
        const bool after_digit = p > val && std::isdigit(static_cast<unsigned char>(p[-1])) != 0;
        const char *q = p + 1;
        while (*q && std::strchr("-+0123456789.", *q)) ++q;
        if (*q == 'l' && q[1] == 'l') q += 2;
        if (*q && std::strchr("sdiuxXfgcenp", *q)) return false;
        if (!after_digit) return false;
    }
    return true;
}

const char *tr(const char *en) {
    if (!en || !*en) return en ? en : "";
    if (!translations.empty()) {
        if (auto it = translations.find(en); it != translations.end()) return it->second.c_str();
    }
    return en;
}

std::string trs(const std::string &en) {
    if (en.empty()) return {};
    return tr(en.c_str());
}
}
