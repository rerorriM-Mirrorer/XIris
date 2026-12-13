// XIris's files in the game folder, offline (file_layout.hpp): what a version up to 1.0.14 left beside d3d8.dll is brought
// into the xiris folder at the first start. Nothing saved is lost, the logs and xiris.ini stay where they are, a second
// start changes nothing, and what the new places already hold is kept.
#include "file_layout.hpp"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace xi12::layout;

static int failed = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAILED line %d: %s\n", __LINE__, #c); ++failed; } } while (0)

static void put(const fs::path &path, const std::string &text) {
    FILE *f = _wfopen(path.c_str(), L"wb");
    fwrite(text.data(), 1, text.size(), f);
    fclose(f);
}
static std::string get(const fs::path &path) { return text_of(path.wstring()); }
// A shader cache file with these shaders (key, the bytes after "DXBC").
static std::string cache_of(std::vector<std::pair<uint64_t, std::string>> shaders) {
    std::vector<uint8_t> out(kCacheMagic, kCacheMagic + 8);
    for (const auto &[key, body] : shaders) {
        const std::string code = "DXBC" + body;
        append_shader(out, key, code.data(), static_cast<uint32_t>(code.size()));
    }
    return std::string(out.begin(), out.end());
}
static std::string body_of(const Shaders &s, uint64_t key) {
    const auto it = s.find(key);
    return it == s.end() ? "(none)" : std::string(it->second.begin() + 4, it->second.end());
}
// What a start's carry_over said, in order.
static std::vector<std::string> start(const fs::path &dll) {
    std::vector<std::string> said;
    carry_over(dll.wstring(), [&](const char *line) { said.push_back(line); });
    return said;
}
static bool said(const std::vector<std::string> &lines, const char *part) {
    return std::any_of(lines.begin(), lines.end(), [&](const std::string &l) { return l.find(part) != std::string::npos; });
}
static size_t files_in(const fs::path &folder) {
    size_t n = 0;
    for (const auto &e : fs::directory_iterator(folder))
        n += e.is_regular_file();
    return n;
}

int main() {
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    const fs::path root = fs::path(temp) / (L"xiris-file-layout-test-" + std::to_wstring(GetCurrentProcessId()));
    fs::remove_all(root);

    {   // 1. An install of 1.0.14 that has been played, never updated by hand: everything of ours is beside d3d8.dll.
        const fs::path dll = root / "played";
        fs::create_directories(dll / "xiris" / "settings" / "characters");
        const std::string cache = cache_of({{1, "one"}, {2, "two"}});
        const std::string lamps = "0000000000000001 00000001 0 0 1 2 3\n0000000000000001 00000002 0 0 4 5 6\n";
        put(dll / "shader-cache.bin", cache);
        put(dll / "lamp-places.txt", lamps);
        put(dll / "vr-settings.ini", "[vr]\nscale=1.25\n");
        put(dll / "xiris.log", "log");
        put(dll / "xiris-2.log", "log 2");
        put(dll / "xiris-helper.log", "helper log");
        put(dll / "xiris.ini", "native.vsync = 1\n");
        put(dll / "material-labels.bin", "table");
        put(dll / "material-labels-NextHD.bin", "table, NextHD");
        put(dll / "xiris" / "settings" / "characters" / "Name.txt", "format=4\n");
        for (const char *name : {"look-command.txt.done", "look-command.txt.result", "look-command.txt.values", "look-command-4242.txt",
                                 "look-command-4242.txt.done", "look-command-4242.txt.result", "look-command-4242.txt.mouse",
                                 "vr-command.txt.done", "vr-command.txt.result"})
            put(dll / name, "ok\n");
        put(dll / "look-commands.txt", "a player's own notes");   // (not one of ours: its name only begins alike)
        put(dll / "look-command-notes.txt", "another");

        const auto first = start(dll);
        CHECK(first.size() == 4);
        // moved whole, to the byte
        CHECK(said(first, "shader-cache.bin moved") && !fs::exists(dll / "shader-cache.bin") && get(dll / "xiris" / "cache" / "shader-cache.bin") == cache);
        CHECK(said(first, "lamp-places.txt moved") && !fs::exists(dll / "lamp-places.txt") && get(dll / "xiris" / "cache" / "lamp-places.txt") == lamps);
        CHECK(said(first, "vr-settings.ini moved") && !fs::exists(dll / "vr-settings.ini") &&
              get(dll / "xiris" / "settings" / "vr-settings.ini") == "[vr]\nscale=1.25\n");
        // the old command files are gone, and nothing else whose name begins alike
        CHECK(said(first, "9 old command files"));
        CHECK(get(dll / "look-commands.txt") == "a player's own notes" && get(dll / "look-command-notes.txt") == "another");
        // the logs, xiris.ini, the old material tables and the character's settings are where they were, unchanged
        CHECK(get(dll / "xiris.log") == "log" && get(dll / "xiris-2.log") == "log 2" && get(dll / "xiris-helper.log") == "helper log");
        CHECK(get(dll / "xiris.ini") == "native.vsync = 1\n");
        CHECK(get(dll / "material-labels.bin") == "table" && get(dll / "material-labels-NextHD.bin") == "table, NextHD");
        CHECK(get(dll / "xiris" / "settings" / "characters" / "Name.txt") == "format=4\n");
        CHECK(files_in(dll) == 8);   // three logs, xiris.ini, two tables, the player's two notes

        // 2. The next start finds nothing to do and changes nothing.
        CHECK(start(dll).empty());
        CHECK(get(dll / "xiris" / "cache" / "shader-cache.bin") == cache && get(dll / "xiris" / "cache" / "lamp-places.txt") == lamps);
        CHECK(files_in(dll) == 8 && files_in(dll / "xiris" / "cache") == 2);
    }

    {   // 3. Updated the usual way: the new download's xiris folder copied in, with its own filled shader cache. The old
        // cache's shaders the new one does not hold are added to it; one both hold stays the new one's.
        const fs::path dll = root / "updated";
        fs::create_directories(dll / "xiris" / "cache");
        put(dll / "shader-cache.bin", cache_of({{1, "old one"}, {2, "the player's own"}, {3, "another of theirs"}}));
        const std::string shipped = cache_of({{1, "new one"}, {9, "new nine"}});
        put(dll / "xiris" / "cache" / "shader-cache.bin", shipped);
        const auto lines = start(dll);
        CHECK(lines.size() == 1 && said(lines, "its 2 shaders that xiris\\cache did not hold added there (1 were there)"));
        CHECK(!fs::exists(dll / "shader-cache.bin"));
        Shaders now;
        CHECK(read_shaders((dll / "xiris" / "cache" / "shader-cache.bin").wstring(), now) && now.size() == 4);
        CHECK(body_of(now, 1) == "new one" && body_of(now, 9) == "new nine" && body_of(now, 2) == "the player's own" &&
              body_of(now, 3) == "another of theirs");
        // (added at the end: what the download brought is untouched in front)
        CHECK(get(dll / "xiris" / "cache" / "shader-cache.bin").compare(0, shipped.size(), shipped) == 0);
        CHECK(start(dll).empty());
    }

    {   // 4. Back on an older version for a while, then updated again: both places hold files. The lamp places' old lines
        // go in front (a later line replaces an earlier one), the headset's newer settings win and the old file is left.
        const fs::path dll = root / "both";
        fs::create_directories(dll / "xiris" / "cache");
        fs::create_directories(dll / "xiris" / "settings");
        put(dll / "lamp-places.txt", "old line\n");
        put(dll / "xiris" / "cache" / "lamp-places.txt", "new line\n");
        put(dll / "vr-settings.ini", "[vr]\nscale=1\n");
        put(dll / "xiris" / "settings" / "vr-settings.ini", "[vr]\nscale=2\n");
        const auto lines = start(dll);
        CHECK(lines.size() == 2 && said(lines, "lamp-places.txt beside d3d8.dll: its lines put in front") && said(lines, "vr-settings.ini beside d3d8.dll left"));
        CHECK(!fs::exists(dll / "lamp-places.txt") && get(dll / "xiris" / "cache" / "lamp-places.txt") == "old line\nnew line\n");
        CHECK(get(dll / "vr-settings.ini") == "[vr]\nscale=1\n" && get(dll / "xiris" / "settings" / "vr-settings.ini") == "[vr]\nscale=2\n");
        CHECK(files_in(dll / "xiris" / "cache") == 1);   // (no .tmp left)
    }

    {   // 5. A new shader cache damaged at its end (a game died mid-write): the renderer writes it anew first, so the old
        // one is left for the next start, when it is added. An old one damaged at its end gives what came before the damage.
        const fs::path dll = root / "damaged";
        fs::create_directories(dll / "xiris" / "cache");
        const std::string old = cache_of({{5, "five"}, {6, "six"}});
        put(dll / "shader-cache.bin", old.substr(0, old.size() - 2));
        put(dll / "xiris" / "cache" / "shader-cache.bin", cache_of({{7, "seven"}}) + "half an ent");
        CHECK(start(dll).empty() && fs::exists(dll / "shader-cache.bin"));
        put(dll / "xiris" / "cache" / "shader-cache.bin", cache_of({{7, "seven"}}));   // (as the renderer leaves it)
        CHECK(said(start(dll), "its 1 shaders") && !fs::exists(dll / "shader-cache.bin"));
        Shaders now;
        CHECK(read_shaders((dll / "xiris" / "cache" / "shader-cache.bin").wstring(), now) && now.size() == 2 && body_of(now, 5) == "five" &&
              body_of(now, 7) == "seven");
    }

    {   // 6. A new install: nothing beside d3d8.dll, nothing said, the folders made.
        const fs::path dll = root / "new";
        fs::create_directories(dll);
        CHECK(start(dll).empty());
        CHECK(fs::is_directory(dll / "xiris" / "cache") && fs::is_directory(dll / "xiris" / "settings") && files_in(dll) == 0);
        CHECK(folder(dll.wstring(), L"commands") == (dll / "xiris" / "commands").wstring() + L"\\" && fs::is_directory(dll / "xiris" / "commands"));
    }

    fs::remove_all(root);
    if (failed) { std::printf("%d checks failed\n", failed); return 1; }
    std::printf("file layout: an older version's files are brought into the xiris folder whole, once\n");
    return 0;
}
