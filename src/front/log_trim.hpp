// The logs' size limit, one file each: a log past 10 MB keeps only its newest 8 MB, in place, so it never takes more than
// about 10 MB and nothing like xiris.old.log is left beside it. xiris.log is checked as it is written and cut on a pool
// thread (host.cpp), xiris-helper.log when the helper starts (look_role.cpp).
#pragma once
#include <windows.h>
#include <cstdio>
#include <io.h>
#include <share.h>
#include <string>

namespace xi12 {
constexpr long log_cap = 10L * 1024 * 1024, log_keep = 8L * 1024 * 1024;

// `f` is the log at `path`, open for writing in text mode ("w" or "a"). Past log_cap it is cut to its newest log_keep
// bytes, from a line's start, under a line that says so. Returns whether it was cut; a log that cannot be read back (or
// no memory for the copy) is left whole, and it is tried again at the next check. The kept bytes are written over the
// log's start as they are (their line ends already \r\n), then the file is shortened: at every moment the file still
// holds its newest lines, so a game that ends during a cut loses none of them.
inline bool trim_log(FILE *f, const wchar_t *path) {
    try {
        fflush(f);
        fseek(f, 0, SEEK_END);
        if (ftell(f) < log_cap)
            return false;
        std::string tail;
        size_t got = 0;
        if (FILE *r = _wfsopen(path, L"rb", _SH_DENYNO)) {   // read as bytes: a stray Ctrl-Z would end a text-mode read
            tail.resize(log_keep);
            if (!fseek(r, -log_keep, SEEK_END))
                got = fread(&tail[0], 1, tail.size(), r);
            fclose(r);
        }
        if (got != size_t(log_keep))   // (not read whole: the newest lines would go)
            return false;
        tail.erase(0, tail.find('\n') + 1);   // (no line end at all: npos + 1 is 0, nothing cut)
        if (tail.empty())
            return false;
        char note[96];
        const int n = snprintf(note, sizeof note, "(older lines dropped: past %ld MB this log keeps its newest %ld MB)\r\n",
                               log_cap >> 20, log_keep >> 20);
        // Straight to the file (the stream's text mode would add a second \r to each line end, and "a" would append).
        const HANDLE h = HANDLE(_get_osfhandle(_fileno(f)));
        DWORD a = 0, b = 0;
        const bool written = SetFilePointerEx(h, LARGE_INTEGER{}, nullptr, FILE_BEGIN) && WriteFile(h, note, DWORD(n), &a, nullptr) &&
                             WriteFile(h, tail.data(), DWORD(tail.size()), &b, nullptr) && a == DWORD(n) && b == tail.size();
        const bool cut = written && !_chsize_s(_fileno(f), n + tail.size());   // (else left longer: lines twice, none lost)
        fseek(f, 0, SEEK_END);
        return cut;
    } catch (...) {   // (no memory for the 8 MB copy in a 32-bit game)
        return false;
    }
}
}
