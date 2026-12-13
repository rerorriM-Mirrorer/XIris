// Where XIris keeps its files. Beside d3d8.dll: d3d8.dll itself, the logs (xiris.log, xiris-helper.log) and the player's own
// xiris.ini. Everything else is in the xiris folder there:
//   xiris\              the helper, NVIDIA's and AMD's DLLs and the material tables (the download's), lang\
//   xiris\settings\     what the panel saves, the helper's start note, vr-settings.ini
//   xiris\cache\        shader-cache.bin, lamp-places.txt: safe to delete, XIris makes them again
//   xiris\commands\     the command files (command_file.hpp): the Windower add-on's and scripted tests'
// Versions up to 1.0.14 kept the shader cache, the lamp places, the headset's settings and the command files beside
// d3d8.dll: carry_over brings them here at the first start. Read by the renderer and by its offline test.
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <string>
#include <unordered_map>
#include <vector>

namespace xi12::layout {
// <dll>\xiris\<sub>\, made when missing; with its last backslash.
inline std::wstring folder(const std::wstring &dll, const wchar_t *sub) {
    std::wstring path = dll + L"\\xiris";
    CreateDirectoryW(path.c_str(), nullptr);
    path += L"\\";
    path += sub;
    CreateDirectoryW(path.c_str(), nullptr);
    return path + L"\\";
}

// ---- the shader cache's file: "XI12SC1\0", then (u64 key, u32 size, bytes) per compiled shader (pipeline.cpp) ----------
using Shaders = std::unordered_map<uint64_t, std::vector<uint8_t>>;
constexpr char kCacheMagic[8] = {'X', 'I', '1', '2', 'S', 'C', '1', 0};

inline void append_shader(std::vector<uint8_t> &out, uint64_t key, const void *bytes, uint32_t size) {
    const auto *k = reinterpret_cast<const uint8_t *>(&key), *n = reinterpret_cast<const uint8_t *>(&size);
    out.insert(out.end(), k, k + 8);
    out.insert(out.end(), n, n + 4);
    out.insert(out.end(), static_cast<const uint8_t *>(bytes), static_cast<const uint8_t *>(bytes) + size);
}
// The file's shaders into `into`. False when it did not parse to its end (the game died mid-write): what came before the
// damage is still taken. A file that is not there is whole, and empty.
inline bool read_shaders(const std::wstring &path, Shaders &into) {
    FILE *f = _wfopen(path.c_str(), L"rb");
    if (!f)
        return true;
    char magic[8] = {};
    bool clean = fread(magic, 1, 8, f) == 8 && memcmp(magic, kCacheMagic, 8) == 0;
    while (clean) {
        uint64_t key = 0;
        uint32_t size = 0;
        if (fread(&key, 8, 1, f) != 1)
            break;   // end of file at an entry boundary
        if (fread(&size, 4, 1, f) != 1 || size < 4 || size > (16u << 20)) {
            clean = false;
            break;
        }
        std::vector<uint8_t> bytes(size);
        if (fread(bytes.data(), 1, size, f) != size || memcmp(bytes.data(), "DXBC", 4) != 0) {
            clean = false;
            break;
        }
        into[key] = std::move(bytes);
    }
    fclose(f);
    return clean;
}

// ---- carried over from beside d3d8.dll, once ----------------------------------------------------------------------------
inline bool exists(const std::wstring &path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }
inline std::string text_of(const std::wstring &path) {
    std::string s;
    if (FILE *f = _wfopen(path.c_str(), L"rb")) {
        char part[4096];
        for (size_t n; (n = fread(part, 1, sizeof part, f)) > 0;)
            s.append(part, n);
        fclose(f);
    }
    return s;
}
// A command file's name beside d3d8.dll: look-command.txt, look-command-<process id>.txt, vr-command.txt, and what
// command_file.hpp and the tools put after them (.done, .result, .values, .mouse, .tmp, .new).
inline bool command_file_name(const wchar_t *name) {
    const wchar_t *rest = nullptr;
    if (!_wcsnicmp(name, L"vr-command", 10))
        rest = name + 10;
    else if (!_wcsnicmp(name, L"look-command", 12)) {
        rest = name + 12;
        if (*rest == L'-')
            for (++rest; iswdigit(*rest); ++rest) {}
    }
    return rest && !_wcsnicmp(rest, L".txt", 4);
}

// Each file an older version left beside d3d8.dll goes to its new place, and `say` is told (one line each). Nothing saved
// is lost: a file is moved whole where the new place is empty, added to what is there where it is not, and only then
// removed. A second call finds nothing to do. Several games starting from one folder at once (multiboxing) may all run it.
template <class Say> void carry_over(const std::wstring &dll, Say say) {
    const std::wstring beside = dll + L"\\", cache = folder(dll, L"cache"), settings = folder(dll, L"settings");

    // The shader cache: the download brings a filled one for its own build, so the old one's other shaders are added to it
    // (those the player's PC compiled that this build still asks for are then not compiled again).
    {
        const std::wstring old = beside + L"shader-cache.bin", now = cache + L"shader-cache.bin";
        if (MoveFileW(old.c_str(), now.c_str()))
            say("shader-cache.bin moved into xiris\\cache");
        else if (exists(old)) {
            Shaders have, was;
            // (a new file damaged at its end is first written anew by the renderer: the old one waits for the next start)
            if (read_shaders(now, have)) {
                read_shaders(old, was);
                std::vector<uint8_t> more;
                size_t added = 0;
                for (const auto &[key, bytes] : was)
                    if (!have.count(key)) {
                        append_shader(more, key, bytes.data(), static_cast<uint32_t>(bytes.size()));
                        ++added;
                    }
                // (appended with one write, as the renderer adds a shader: whole even beside another game's)
                HANDLE f = CreateFileW(now.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL, nullptr);
                DWORD written = 0;
                const bool kept = f != INVALID_HANDLE_VALUE &&
                                  (more.empty() || (WriteFile(f, more.data(), static_cast<DWORD>(more.size()), &written, nullptr) &&
                                                    written == more.size()));
                if (f != INVALID_HANDLE_VALUE)
                    CloseHandle(f);
                if (kept && DeleteFileW(old.c_str())) {
                    char line[160];
                    snprintf(line, sizeof line, "shader-cache.bin beside d3d8.dll: its %zu shaders that xiris\\cache did not hold added there (%zu were there)",
                             added, was.size() - added);
                    say(line);
                }
            }
        }
    }
    // The lamps' learned places: a later line replaces an earlier one (lamps.cpp), so the old file's lines go in front.
    {
        const std::wstring old = beside + L"lamp-places.txt", now = cache + L"lamp-places.txt", aside = now + L".tmp";
        if (MoveFileW(old.c_str(), now.c_str()))
            say("lamp-places.txt moved into xiris\\cache");
        else if (exists(old)) {
            const std::string all = text_of(old) + text_of(now);
            FILE *f = _wfopen(aside.c_str(), L"wb");
            const bool whole = f && fwrite(all.data(), 1, all.size(), f) == all.size();
            if (f && fclose(f) == 0 && whole && MoveFileExW(aside.c_str(), now.c_str(), MOVEFILE_REPLACE_EXISTING) && DeleteFileW(old.c_str()))
                say("lamp-places.txt beside d3d8.dll: its lines put in front of those in xiris\\cache");
            else
                DeleteFileW(aside.c_str());
        }
    }
    // The headset's saved settings: the ones already in the new place are the newer.
    {
        const std::wstring old = beside + L"vr-settings.ini", now = settings + L"vr-settings.ini";
        if (MoveFileW(old.c_str(), now.c_str()))
            say("vr-settings.ini moved into xiris\\settings");
        else if (exists(old))
            say("vr-settings.ini beside d3d8.dll left where it is: xiris\\settings holds one already");
    }
    // Command files hold nothing to keep (a command left from before a start is never applied): the old ones go.
    {
        WIN32_FIND_DATAW found;
        size_t removed = 0;
        for (const wchar_t *pattern : {L"look-command*", L"vr-command*"}) {
            HANDLE find = FindFirstFileW((beside + pattern).c_str(), &found);
            if (find == INVALID_HANDLE_VALUE)
                continue;
            do {
                if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && command_file_name(found.cFileName) &&
                    DeleteFileW((beside + found.cFileName).c_str()))
                    ++removed;
            } while (FindNextFileW(find, &found));
            FindClose(find);
        }
        if (removed) {
            char line[96];
            snprintf(line, sizeof line, "%zu old command files beside d3d8.dll removed (they are in xiris\\commands now)", removed);
            say(line);
        }
    }
}
}
