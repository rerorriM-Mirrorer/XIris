#pragma once
// Panel localization (i18n): loads UTF-8 translation files from xiris\lang\<code>.txt (with optional user overrides in
// xiris\settings\lang\<code>.txt) and stores the language choice PC-wide in xiris\settings\language.txt.
// Plain C++ with no ImGui dependency so panel_rows.cpp and tests/panel-test.cpp can use and verify it offline.
#include <string>

namespace xi12::panel {
enum class Lang { En, ZhCN, Ja };

// Initializes shipped/override translation directories and loads the PC-wide language setting (0=Auto, 1=En, 2=ZhCN, 3=Ja).
void init_i18n(const std::wstring &dll_folder);

// PC-wide language setting (0..3) and its resolved concrete locale (never Auto).
int panel_lang_setting();
void set_panel_lang(int setting, bool save = true);
Lang active_lang();
int parse_lang_word(const std::string &word);   // "auto"->0, "en"->1, "zh"/"zh-cn"->2, "ja"/"jp"->3; -1 if unknown
unsigned lang_generation();                     // increments whenever active language or loaded translations change

// Verifies that `val` has identical printf format specifiers to `key` and introduces no lone or stray `%`.
bool format_safe(const char *key, const char *val);

// Gettext-style lookup: returns translated UTF-8 string for the active language, or `en` unchanged when English or missing.
const char *tr(const char *en);
std::string trs(const std::string &en);
}
