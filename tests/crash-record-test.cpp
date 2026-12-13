// The crash record, offline: the line's fault and its place as file+offset, and of the stack's words only the ones that
// follow a call (a data word and a code address with no call before it are left out); then a real crash in a copy of
// this program (run with --crash), whose handler must write the line before the process ends.
#include "crash_record.hpp"
#include <intrin.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

namespace xi12 {   // the log goes to the console here
static void print(const char *fmt, va_list ap) { std::vprintf(fmt, ap); std::printf("\n"); std::fflush(stdout); }
void log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); print(fmt, ap); va_end(ap); }
bool log_unless_busy(const char *fmt, ...) { va_list ap; va_start(ap, fmt); print(fmt, ap); va_end(ap); return true; }
}

static int failed = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAILED line %d: %s\n", __LINE__, #c); ++failed; } } while (0)

__declspec(noinline) static uintptr_t return_here() { return uintptr_t(_ReturnAddress()); }
static DWORD WINAPI crash_here(void *) { volatile int *nowhere = nullptr; return *nowhere; }

// A copy of this program run with --crash (on the thread that installed the record) or --crash-thread (on another).
static std::string crash_copy(const char *how, int &code) {
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    const std::string command = std::string("\"\"") + self + "\" " + how + "\"";   // (cmd /c strips the outer quotes)
    std::string output;
    code = -1;
    if (FILE *child = _popen(command.c_str(), "r")) {
        char chunk[512];
        while (std::fgets(chunk, sizeof chunk, child)) output += chunk;
        code = _pclose(child);
    }
    std::printf("%s", output.c_str());
    return output;
}

// The game's thread stuck in a loop of its own for `ms` (no frame shown meanwhile).
__declspec(noinline) static void stuck_here(DWORD ms) {
    const ULONGLONG end = GetTickCount64() + ms;
    volatile unsigned spin = 0;
    while (GetTickCount64() < end) ++spin;
}

int main(int argc, char **argv) {
    using xi12::native::crash_record::describe;
    if (argc > 1 && !std::strcmp(argv[1], "--freeze")) {
        // The freeze record in a copy: a frame, a freeze of 3.5 s (the watcher at 1 s must name this program), frames again.
        xi12::native::crash_record::install();
        xi12::native::crash_record::watch_frames(1);
        xi12::native::crash_record::frame_shown();
        stuck_here(3500);
        for (int i = 0; i < 25; ++i) { xi12::native::crash_record::frame_shown(); Sleep(100); }
        return 0;
    }
    if (argc > 1 && (!std::strcmp(argv[1], "--crash") || !std::strcmp(argv[1], "--crash-thread"))) {
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);   // no Windows crash window for the copy
        xi12::native::crash_record::install();
        if (!std::strcmp(argv[1], "--crash-thread")) {
            const HANDLE other = CreateThread(nullptr, 0, crash_here, nullptr, 0, nullptr);
            WaitForSingleObject(other, INFINITE);
        }
        return int(crash_here(nullptr));
    }
    const uintptr_t back = return_here();   // a real return address in this program, right after a call
    const uintptr_t base = uintptr_t(GetModuleHandleW(nullptr));
    const uintptr_t code_start = base + 0x1000;   // the code section's first byte: the headers' zeros before it, no call
    char expected[64];
    std::snprintf(expected, sizeof expected, "crash-record-tests.exe+0x%llx", static_cast<unsigned long long>(back - base));

    EXCEPTION_RECORD r{};
    r.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
    r.ExceptionAddress = reinterpret_cast<void *>(back);
    r.NumberParameters = 2;
    r.ExceptionInformation[0] = 0;
    r.ExceptionInformation[1] = 0x10;
    uintptr_t stack[] = {0x1234, code_start, back, 0};
    char line[2048];
    describe(r, uintptr_t(stack), uintptr_t(stack + 4), line, sizeof line);
    std::printf("%s\n", line);
    CHECK(std::strstr(line, "access violation (c0000005) reading "));
    const char *in = std::strstr(line, " in ");
    CHECK(in && std::strncmp(in + 4, expected, std::strlen(expected)) == 0);
    const char *calls = std::strstr(line, "nearest first: ");
    CHECK(calls && std::strcmp(calls + std::strlen("nearest first: "), expected) == 0);   // the one call, nothing else

    uintptr_t empty[4] = {};
    describe(r, uintptr_t(empty), uintptr_t(empty + 4), line, sizeof line);
    CHECK(std::strstr(line, "nearest first: none found"));

    r.ExceptionCode = EXCEPTION_STACK_OVERFLOW;
    r.NumberParameters = 0;
    r.ExceptionAddress = reinterpret_cast<void *>(0x10);   // outside every file: the bare address
    describe(r, uintptr_t(empty), uintptr_t(empty + 4), line, sizeof line);
    std::printf("%s\n", line);
    CHECK(std::strstr(line, "stack overflow (c00000fd) in ") && !std::strstr(line, ".exe+"));

    char cut[24];   // a short buffer is cut, never overrun
    describe(r, uintptr_t(stack), uintptr_t(stack + 4), cut, sizeof cut);
    CHECK(std::strlen(cut) == sizeof cut - 1);

    // A real crash: the copy's console output must end with the line, and the process with the fault's code.
    int code = -1;
    std::string output = crash_copy("--crash", code);
    CHECK(output.find("native: crash record ready") != std::string::npos);
    CHECK(output.find("native: CRASH on thread ") != std::string::npos && output.find("(the game's thread): ") != std::string::npos);
    CHECK(output.find("access violation (c0000005) reading 00000000 in crash-record-tests.exe+0x") != std::string::npos);
    CHECK(unsigned(code) == 0xC0000005u);
    // On a thread of its own: named by where it started (here crash_here, in this program).
    output = crash_copy("--crash-thread", code);
    CHECK(output.find("(a thread that started in crash-record-tests.exe+0x") != std::string::npos);
    CHECK(output.find("access violation (c0000005) reading 00000000 in crash-record-tests.exe+0x") != std::string::npos);
    CHECK(unsigned(code) == 0xC0000005u);

    // The freeze line (KraturLabs/XIris#237): the place, then the one call among the copied words.
    xi12::native::crash_record::describe_stop(back, stack, 4, line, sizeof line);
    std::printf("%s\n", line);
    CHECK(std::strncmp(line, "in ", 3) == 0 && std::strncmp(line + 3, expected, std::strlen(expected)) == 0);
    calls = std::strstr(line, "nearest first: ");
    CHECK(calls && std::strcmp(calls + std::strlen("nearest first: "), expected) == 0);
    xi12::native::crash_record::describe_stop(back, empty, 4, line, sizeof line);
    CHECK(std::strstr(line, "nearest first: none found"));
    // A real freeze in a copy: the line names this program as where the game's thread stands, and the end of the freeze.
    output = crash_copy("--freeze", code);
    CHECK(output.find("native: freeze record ready: 1 s") != std::string::npos);
    CHECK(output.find("native: FROZEN: no frame for ") != std::string::npos);
    // (in this program, or in the clock's call it makes, with this program among the calls on the stack)
    const size_t frozen = output.find("native: FROZEN");
    CHECK(frozen != std::string::npos && output.find(" stands in ", frozen) != std::string::npos &&
          output.find("crash-record-tests.exe+0x", frozen) < output.find('\n', frozen));
    CHECK(output.find("native: frames again after about ") != std::string::npos);
    CHECK(output.find("native: FROZEN") == output.rfind("native: FROZEN"));   // once per freeze
    CHECK(code == 0);

    std::printf(failed ? "%d failed\n" : "crash record: all passed\n", failed);
    return failed;
}
