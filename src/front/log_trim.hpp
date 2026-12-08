// The logs' size limit, one file each: a log past 10 MB keeps only its newest 8 MB, in place, so it never takes more than
// about 10 MB and nothing like xiris.old.log is left beside it. xiris.log is checked as it is written (host.cpp),
// xiris-helper.log when the helper starts (look_role.cpp).
#pragma once
#include <algorithm>
#include <cstdio>
#include <io.h>
#include <share.h>
#include <string>

namespace xi12 {
constexpr long log_cap = 10L * 1024 * 1024, log_keep = 8L * 1024 * 1024;

// `f` is the log at `path`, open for writing in text mode ("w" or "a"). Past log_cap it is cut to its newest log_keep
// bytes, from a line's start, under a line that says so. Returns whether it was cut; a log that cannot be read back is
// left whole (it is tried again at the next check).
inline bool trim_log(FILE *f, const wchar_t *path) {
    fflush(f);
    fseek(f, 0, SEEK_END);
    if (ftell(f) < log_cap)
        return false;
    std::string tail;
    if (FILE *r = _wfsopen(path, L"rb", _SH_DENYNO)) {   // read as bytes: a stray Ctrl-Z would end a text-mode read
        tail.resize(log_keep);
        fseek(r, -log_keep, SEEK_END);
        tail.resize(fread(&tail[0], 1, tail.size(), r));
        fclose(r);
    }
    if (tail.empty())
        return false;
    tail.erase(0, tail.find('\n') + 1);   // (no line end at all: npos + 1 is 0, nothing cut)
    tail.erase(std::remove(tail.begin(), tail.end(), '\r'), tail.end());   // text mode writes each line end's \r again
    if (_chsize_s(_fileno(f), 0))
        return false;
    fseek(f, 0, SEEK_SET);
    fprintf(f, "(older lines dropped: past %ld MB this log keeps its newest %ld MB)\n", log_cap >> 20, log_keep >> 20);
    fwrite(tail.data(), 1, tail.size(), f);
    fflush(f);
    return true;
}
}
