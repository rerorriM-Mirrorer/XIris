#pragma once
// xiris\settings\helper-start.txt (in XIris's own settings folder beside d3d8.dll, with what the panel saves): whether
// the last game here used the look helper, and NVIDIA's part of it (DLSS, Ray Reconstruction, frame generation). A
// character's look arrives only at login, so without the note the helper's start (under a second, several the first
// time after an update) and NVIDIA's own (2 s) begin at the first frames in the world. With it the next game starts
// them with itself (look_helper.inl). One line, "helper 1 nvidia 1 light 7"; absent or not understood: neither. `light`:
// the parts of the light it used, which the next helper opens at its start (look::EarlySun 1, EarlyBounce 2, EarlyTraced
// 4); the rest at their first use. A note without it (an older XIris's): all three, as that XIris did.
#include <windows.h>
#include <cstdio>
#include <string>

namespace xi12::native {
struct HelperStartNote {
    bool helper = false, nvidia = false;
    unsigned light = 7;
    bool operator==(const HelperStartNote &o) const { return helper == o.helper && nvidia == o.nvidia && (!helper || light == o.light); }
};

inline HelperStartNote read_helper_start_note(const std::wstring &file) {
    HelperStartNote note;
    if (FILE *f = _wfopen(file.c_str(), L"r")) {
        int helper = 0, nvidia = 0;
        unsigned light = 7;
        const int got = fscanf_s(f, "helper %d nvidia %d light %u", &helper, &nvidia, &light);
        if (got >= 2)
            note = {helper == 1, helper == 1 && nvidia == 1, got == 3 ? light & 7u : 7u};
        fclose(f);
    }
    return note;
}

// (The panel makes xiris\settings when the game's device is made; the note makes its folder and the one above itself
// where they are missing, so it does not rest on that.)
inline bool write_helper_start_note(const std::wstring &file, HelperStartNote note) {
    FILE *f = _wfopen(file.c_str(), L"w");
    if (!f) {
        const size_t folder = file.find_last_of(L"\\/"), above = folder && folder != std::wstring::npos ? file.find_last_of(L"\\/", folder - 1) : std::wstring::npos;
        if (above != std::wstring::npos) {
            CreateDirectoryW(file.substr(0, above).c_str(), nullptr);
            CreateDirectoryW(file.substr(0, folder).c_str(), nullptr);
            f = _wfopen(file.c_str(), L"w");
        }
    }
    if (!f)
        return false;
    const bool written = fprintf(f, "helper %d nvidia %d light %u\n", int(note.helper), int(note.helper && note.nvidia), note.light & 7u) > 0;
    return fclose(f) == 0 && written;
}

// Whether no other game runs from this folder (several do when multiboxing): each game holds a named mutex for the
// note's path until it ends, so the first sees none and every later one sees it, after the first has ended too. Only a
// game alone starts ahead and writes the note: it is one character's, and six games starting DLSS together at the title
// screen for its sake would load the card at once. Ask once a game (a second ask in the same game finds its own).
inline bool alone_on_note(const std::wstring &file) {
    std::wstring key = file;
    CharLowerBuffW(key.data(), DWORD(key.size()));
    unsigned long long h = 14695981039346656037ull;   // (FNV-1a of the path: the path itself can be too long for a name)
    for (wchar_t c : key)
        h = (h ^ c) * 1099511628211ull;
    wchar_t name[64];
    swprintf_s(name, L"Local\\XIris-game-%016llx", h);
    const HANDLE held = CreateMutexW(nullptr, FALSE, name);   // (never closed: it goes when the game ends)
    return held && GetLastError() != ERROR_ALREADY_EXISTS;
}
}
