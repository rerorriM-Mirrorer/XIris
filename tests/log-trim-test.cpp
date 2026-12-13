// The logs' size limit, offline: a log under 10 MB is left alone; past it, written ("w") or appended to ("a", the
// helper's), it keeps its newest 8 MB from a whole line, byte for byte, under the note, with Windows line ends and later
// lines after it; and while it is cut (on a thread of its own, as xiris.log's is) its newest line is never missing.
#include "log_trim.hpp"
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

static int failed = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAILED line %d: %s\n", __LINE__, #c); ++failed; } } while (0)

static std::string read_all(const wchar_t *path) {
    std::string s;
    if (FILE *f = _wfopen(path, L"rb")) {
        fseek(f, 0, SEEK_END);
        s.resize(ftell(f));
        fseek(f, 0, SEEK_SET);
        s.resize(fread(&s[0], 1, s.size(), f));
        fclose(f);
    }
    return s;
}

// Lines "line 0000001 xxx...\n" until the log passes `bytes` (one of them with a lone \r, as a game's text can hold);
// returns the last line's number.
static int fill(FILE *f, long bytes) {
    int n = 0;
    while (ftell(f) < bytes) {
        ++n;
        fprintf(f, n == 70000 ? "line %07d %s lone \r inside\n" : "line %07d %s\n", n, std::string(90, 'x').c_str());
    }
    return n;
}

// The last line's number in the log as it is on disk now (0: none found; -1: not read whole, as when the file is cut
// shorter between this seek and this read).
static int last_line(const wchar_t *path) {
    int n = -1;
    if (FILE *r = _wfsopen(path, L"rb", _SH_DENYNO)) {
        char end[256] = {};
        if (!fseek(r, -long(sizeof end - 1), SEEK_END) && fread(end, 1, sizeof end - 1, r) == sizeof end - 1) {
            n = 0;
            for (const char *at = strstr(end, "\r\nline "); at; at = strstr(at + 2, "\r\nline "))
                sscanf_s(at + 2, "line %d ", &n);
        }
        fclose(r);
    }
    return n;
}

static void check_cut(const wchar_t *path, int last) {
    const std::string s = read_all(path);
    const std::string note = "(older lines dropped: past 10 MB this log keeps its newest 8 MB)\r\n";
    CHECK(s.compare(0, note.size(), note) == 0);
    CHECK(s.size() <= xi12::log_keep + note.size() + 2 * 2 * 1024);
    CHECK(s.size() > xi12::log_keep - 1024);
    int first = 0;
    CHECK(sscanf_s(s.c_str() + note.size(), "line %d ", &first) == 1);
    char whole[128];   // the first line kept is a whole one
    sprintf_s(whole, "line %07d %s\r\n", first, std::string(90, 'x').c_str());
    CHECK(s.compare(note.size(), strlen(whole), whole) == 0);
    char lastline[32];
    sprintf_s(lastline, "line %07d ", last);
    CHECK(s.find(lastline) != std::string::npos);
    CHECK(s.size() > 7 && s.compare(s.size() - 7, 7, "after\r\n") == 0);
    CHECK(s.find("\r\r") == std::string::npos);
    size_t bare = 0;
    for (size_t i = 0; i < s.size(); ++i)
        bare += s[i] == '\n' && (i == 0 || s[i - 1] != '\r');
    CHECK(bare == 0);
}

int main() {
    wchar_t dir[MAX_PATH];
    GetTempPathW(MAX_PATH, dir);
    const std::wstring path = std::wstring(dir) + L"xiris-log-trim-test.log";

    // Under the cap: nothing cut.
    FILE *f = _wfsopen(path.c_str(), L"w", _SH_DENYWR);
    CHECK(f != nullptr);
    fill(f, 1024 * 1024);
    const long under = ftell(f);
    CHECK(!xi12::trim_log(f, path.c_str()));
    fclose(f);
    CHECK(read_all(path.c_str()).size() == size_t(under));
    CHECK(read_all(path.c_str()).compare(0, 13, "line 0000001 ") == 0);

    // xiris.log: written ("w", shut to other writers as host.cpp opens it), cut as it passes the cap on a thread of its
    // own, written on after. Meanwhile the file is read again and again, as a game that ended mid-cut would leave it: its
    // newest line is there every time. The kept part is the old log's newest bytes as they were.
    f = _wfsopen(path.c_str(), L"w", _SH_DENYWR);
    int last = fill(f, xi12::log_cap);
    fflush(f);
    const std::string before = read_all(path.c_str());
    LARGE_INTEGER t0, t1, hz;
    QueryPerformanceFrequency(&hz);
    std::atomic<bool> done{false};
    bool cut = false;
    QueryPerformanceCounter(&t0);
    std::thread cutter([&] { cut = xi12::trim_log(f, path.c_str()); QueryPerformanceCounter(&t1); done = true; });
    int reads = 0, missing = 0;
    while (!done) {
        const int n = last_line(path.c_str());
        reads += n >= 0;
        missing += n >= 0 && n != last;
    }
    cutter.join();
    CHECK(cut);
    std::printf("a 10 MB log cut in %.1f ms; read %d times meanwhile, its newest line missing %d times\n",
                1000.0 * (t1.QuadPart - t0.QuadPart) / hz.QuadPart, reads, missing);
    CHECK(reads > 10);
    CHECK(missing == 0);
    const std::string kept = read_all(path.c_str());
    const size_t note = kept.find('\n') + 1;
    CHECK(kept.size() > note && before.size() >= kept.size() - note);
    CHECK(before.compare(before.size() - (kept.size() - note), kept.size() - note, kept, note, std::string::npos) == 0);
    CHECK(kept.find("lone \r inside\r\n") != std::string::npos);
    fprintf(f, "after\n");
    fclose(f);
    check_cut(path.c_str(), last);

    // xiris-helper.log: appended to ("a"), cut when the helper opens it.
    f = _wfsopen(path.c_str(), L"w", _SH_DENYWR);
    last = fill(f, xi12::log_cap + 5 * 1024 * 1024);
    fclose(f);
    f = _wfsopen(path.c_str(), L"a", _SH_DENYWR);
    CHECK(xi12::trim_log(f, path.c_str()));
    fprintf(f, "after\n");
    fclose(f);
    check_cut(path.c_str(), last);

    DeleteFileW(path.c_str());
    std::printf(failed ? "%d failed\n" : "all passed\n", failed);
    return failed;
}
