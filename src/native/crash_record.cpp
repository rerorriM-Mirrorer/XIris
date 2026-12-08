// The crash record. A crash during play used to end xiris.log without a word, so a report could not say whether the game,
// XIris or another program crashed. Now the last line names the fault and the file it happened in, and lists the return
// addresses a scan finds on that thread's stack, with their offsets (XIris's own resolve with its .pdb). A scan, not a
// walk: 32-bit code without frame pointers cannot be walked without symbols, so words left in unused stack space by
// earlier calls show up too; the line says so. No dump file: a dump holds the game's memory, the player's login among
// it, and reports are often posted on public pages.
#include "crash_record.hpp"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace xi12 {
void log(const char *fmt, ...);
bool log_unless_busy(const char *fmt, ...);   // (src/front/host.cpp: never waits long for the log's lock)
}

namespace xi12::native::crash_record {
namespace {
LPTOP_LEVEL_EXCEPTION_FILTER previous = nullptr;
volatile LONG entered = 0;
DWORD game_thread = 0;   // the thread that installed the record: the game's own, which makes the device

void append(char *out, size_t size, size_t &used, const char *fmt, ...) {
    if (used + 1 >= size) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(out + used, size - used, fmt, ap);
    va_end(ap);
    if (n > 0) used = (std::min)(size - 1, used + size_t(n));
}
// "FFXiMain.dll+0x1a2b", or the bare address outside every file the process loaded.
void place(char *out, size_t size, uintptr_t address) {
    // The wide call: the narrow one takes memory from the heap to convert the name, and a crash inside a damaged or
    // locked heap would then fault or hang here, with nothing written for the very crashes that most need a record.
    HMODULE module = nullptr;
    wchar_t path[MAX_PATH];
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(address), &module) && GetModuleFileNameW(module, path, MAX_PATH)) {
        const wchar_t *name = wcsrchr(path, L'\\');
        snprintf(out, size, "%ls+0x%llx", name ? name + 1 : path, static_cast<unsigned long long>(address - uintptr_t(module)));
    } else snprintf(out, size, "%p", reinterpret_cast<void *>(address));
}
bool in_code(uintptr_t address) {
    MEMORY_BASIC_INFORMATION m{};
    return VirtualQuery(reinterpret_cast<const void *>(address), &m, sizeof m) && m.State == MEM_COMMIT && m.Type == MEM_IMAGE &&
        (m.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
}
// A stack word is taken for a call's return address only when a call instruction ends right before it: E8 and four bytes,
// or FF /2 (through a register or memory) two, three, six or seven bytes long. Other code addresses on the stack are not.
bool after_call(uintptr_t address) {
    static const int lengths[] = {2, 3, 6, 7};
    __try {
        const auto *p = reinterpret_cast<const unsigned char *>(address);
        if (p[-5] == 0xE8) return true;
        for (const int n : lengths)
            if (p[-n] == 0xFF && ((p[-n + 1] >> 3) & 7) == 2) return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}
const char *name_of(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "division by zero";
    case EXCEPTION_IN_PAGE_ERROR: return "page read error";
    case EXCEPTION_BREAKPOINT: return "breakpoint";
    case 0xC0000374: return "heap damage";
    case 0xE06D7363: return "C++ exception";
    default: return "exception";
    }
}
LONG WINAPI filter(EXCEPTION_POINTERS *e) {
    if (e && e->ExceptionRecord && e->ContextRecord && !InterlockedExchange(&entered, 1)) {
        static char line[2048];   // (static: after a stack overflow little stack is left)
#if defined(_M_IX86)
        const uintptr_t stack = e->ContextRecord->Esp;
#else
        const uintptr_t stack = e->ContextRecord->Rsp;
#endif
        const auto *tib = reinterpret_cast<const NT_TIB *>(NtCurrentTeb());
        describe(*e->ExceptionRecord, stack, uintptr_t(tib->StackBase), line, sizeof line);
        // Which thread: the game's, or where another one started (a driver's or an add-on's own thread, say).
        static char thread[MAX_PATH + 64];
        uintptr_t start = 0;
        using Query = LONG(NTAPI *)(HANDLE, int, void *, ULONG, ULONG *);
        const auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
        if (GetCurrentThreadId() == game_thread)
            strcpy_s(thread, "the game's thread");
        else if (query && query(GetCurrentThread(), 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof start, nullptr) >= 0 && start) {
            strcpy_s(thread, "a thread that started in ");
            place(thread + strlen(thread), sizeof thread - strlen(thread), start);
        } else
            strcpy_s(thread, "a thread of unknown start");
        log_unless_busy("native: CRASH on thread %lu (%s): %s", GetCurrentThreadId(), thread, line);
    }
    return previous ? previous(e) : EXCEPTION_CONTINUE_SEARCH;   // the game's own crash handling goes on as before
}
}

void describe(const EXCEPTION_RECORD &r, uintptr_t stack, uintptr_t stack_end, char *out, size_t size) {
    if (!size) return;
    size_t used = 0;
    out[0] = 0;
    char where[MAX_PATH + 32];
    place(where, sizeof where, uintptr_t(r.ExceptionAddress));
    append(out, size, used, "%s (%08lx)", name_of(r.ExceptionCode), r.ExceptionCode);
    if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2)
        append(out, size, used, " %s %p", r.ExceptionInformation[0] == 0 ? "reading" : r.ExceptionInformation[0] == 8 ? "running" : "writing",
            reinterpret_cast<void *>(r.ExceptionInformation[1]));
    append(out, size, used, " in %s; return addresses on its stack (a scan: some may be left over from earlier calls), nearest first:", where);
    // The first 8 KB of the stack, at most 32 addresses: enough to see which program called into the fault, past another
    // program's own calls (16 were all Windower's and a driver's in KraturLabs/XIris#9).
    unsigned found = 0;
    for (uintptr_t p = stack; found < 32 && p < stack + 8192 && p + sizeof(uintptr_t) <= stack_end; p += sizeof(uintptr_t)) {
        uintptr_t value = 0;
        __try { value = *reinterpret_cast<const uintptr_t *>(p); } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
        if (!in_code(value) || !after_call(value)) continue;
        place(where, sizeof where, value);
        append(out, size, used, "%s %s", found ? "," : "", where);
        ++found;
    }
    if (!found) append(out, size, used, " none found");
}

void install() {
    static bool installed = false;
    if (installed) return;
    installed = true;
    game_thread = GetCurrentThreadId();
    // The handler must outlive the device: this file stays loaded until the process ends.
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(&filter), &self);
    previous = SetUnhandledExceptionFilter(filter);
    // A second call returns ours unless something (an add-on loader, say) keeps the slot for itself.
    const bool taken = SetUnhandledExceptionFilter(filter) == filter;
    char before[MAX_PATH + 32] = "none";
    if (previous) place(before, sizeof before, uintptr_t(previous));
    log(taken ? "native: crash record ready: a crash during play is named here (the crash handler before ours: %s)"
              : "native: crash record NOT installed: another program keeps the crash handler (%s)", before);
}
}
