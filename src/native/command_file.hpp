#pragma once
// A command file (in xiris\commands: file_layout.hpp), for scripted tests and the Windower panel: one line, claimed by renaming the file
// to <file>.done (so a writer never races the reader), answered in <file>.result ("ok" or "rejected"), for the look's
// file after every value is written to <file>.values. Polled by the render thread only.
#include <windows.h>
#include <cstdio>
#include <string>

namespace xi12::native {
struct CommandFile {
    std::wstring file, done, result;
    ULONGLONG next_poll = 0;
    // A command left from before this start is set aside (moved to <file>.done), never applied: true when one was.
    bool open(const std::wstring &path) {
        file = path; done = path + L".done"; result = path + L".result"; next_poll = 0;
        if (file.empty()) return false;
        DeleteFileW(result.c_str());
        return MoveFileExW(file.c_str(), done.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    }
    // At most every 250 ms: the claimed line (without its line end), or false when there is none or it is malformed.
    bool claim(char (&line)[256]) {
        line[0] = 0;
        if (file.empty() || GetTickCount64() < next_poll) return false;
        next_poll = GetTickCount64() + 250;
        if (!MoveFileExW(file.c_str(), done.c_str(), MOVEFILE_REPLACE_EXISTING)) return false;
        size_t bytes = 0;
        if (FILE *f = _wfopen(done.c_str(), L"rb")) {
            bytes = fread(line, 1, sizeof line - 1, f);
            if (fgetc(f) != EOF) bytes = 0;   // longer than one command: refused whole
            fclose(f);
        }
        while (bytes && (line[bytes - 1] == '\n' || line[bytes - 1] == '\r')) --bytes;
        line[bytes] = 0;
        return true;
    }
    // Each written aside, then renamed, so a reader never sees one half written; the values (when given) first, so they
    // are this command's once the answer is there.
    void answer(bool ok, const char *values = nullptr) const {
        if (values) put(file + L".values", values);
        put(result, ok ? "ok\n" : "rejected\n");
    }
    static void put(const std::wstring &path, const char *text) {
        const std::wstring tmp = path + L".tmp";
        if (FILE *f = _wfopen(tmp.c_str(), L"wb")) { fputs(text, f); fclose(f); }
        MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
};
}
