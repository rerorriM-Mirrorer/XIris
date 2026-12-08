#include "shutdown_diagnostics.hpp"
#include <windows.h>
#include <dbghelp.h>
#include <cstdio>
#include <cstring>

namespace xi12::native::shutdown_diagnostics {
namespace {
HANDLE trace = INVALID_HANDLE_VALUE;
wchar_t dump_path[MAX_PATH]{};
volatile LONG active = 0;
volatile LONG dumping = 0;
void *volatile current_stage = const_cast<char *>("startup");
using DumpFn = BOOL (WINAPI *)(HANDLE,DWORD,HANDLE,MINIDUMP_TYPE,
    PMINIDUMP_EXCEPTION_INFORMATION,PMINIDUMP_USER_STREAM_INFORMATION,PMINIDUMP_CALLBACK_INFORMATION);
DumpFn write_dump = nullptr;

void emit(const char *line) {
    DWORD written = 0;
    if (trace != INVALID_HANDLE_VALUE) {
        WriteFile(trace,line,static_cast<DWORD>(strlen(line)),&written,nullptr);
        FlushFileBuffers(trace);
    }
}
void dump(EXCEPTION_POINTERS *exception) {
    if (!write_dump || InterlockedCompareExchange(&dumping,1,0)) return;
    HANDLE file=CreateFileW(dump_path,GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(),exception,FALSE};
        const auto flags=static_cast<MINIDUMP_TYPE>(MiniDumpWithFullMemoryInfo|MiniDumpWithThreadInfo|
            MiniDumpWithUnloadedModules|MiniDumpWithIndirectlyReferencedMemory);
        const BOOL ok=write_dump(GetCurrentProcess(),GetCurrentProcessId(),file,flags,exception?&info:nullptr,nullptr,nullptr);
        CloseHandle(file);
        emit(ok ? "dump written\r\n" : "dump failed\r\n");
    } else emit("dump file creation failed\r\n");
}
LONG CALLBACK exception_handler(EXCEPTION_POINTERS *exception) {
    const DWORD code=exception->ExceptionRecord->ExceptionCode;
    if (code!=0xc0000374u) return EXCEPTION_CONTINUE_SEARCH;
    char line[256];
    snprintf(line,sizeof line,"exception code=%08lx address=%p thread=%lu stage=%s\r\n",
        code,exception->ExceptionRecord->ExceptionAddress,GetCurrentThreadId(),static_cast<const char *>(current_stage));
    emit(line); dump(exception);
    return EXCEPTION_CONTINUE_SEARCH;
}
}

bool start(const wchar_t *directory) {
    const LONG previous=InterlockedCompareExchange(&active,1,0);
    if (previous) return previous==1;
    SYSTEMTIME now{}; GetSystemTime(&now);
    wchar_t prefix[MAX_PATH]{};
    // (_TRUNCATE: a name too long answers -1; swprintf_s ends the program instead, so a long folder closed the game at start)
    const int n=_snwprintf_s(prefix,_countof(prefix),_TRUNCATE,L"%s\\shutdown-%04u%02u%02u-%02u%02u%02u-%03u-%lu",
        directory,now.wYear,now.wMonth,now.wDay,now.wHour,now.wMinute,now.wSecond,now.wMilliseconds,GetCurrentProcessId());
    if (n<0 || _snwprintf_s(dump_path,_countof(dump_path),_TRUNCATE,L"%s.dmp",prefix)<0) { InterlockedExchange(&active,-1); return false; }
    wchar_t log_path[MAX_PATH]{};
    if (_snwprintf_s(log_path,_countof(log_path),_TRUNCATE,L"%s.log",prefix)<0) { InterlockedExchange(&active,-1); return false; }
    trace=CreateFileW(log_path,GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (trace==INVALID_HANDLE_VALUE) { InterlockedExchange(&active,-1); return false; }
    const HMODULE library=LoadLibraryExW(L"dbghelp.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (library) write_dump=reinterpret_cast<DumpFn>(GetProcAddress(library,"MiniDumpWriteDump"));
    if (!write_dump) { emit("minidump unavailable\r\n"); InterlockedExchange(&active,-1); return false; }
    HMODULE self=nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCWSTR>(&exception_handler),&self)) {
        emit("diagnostic module pin failed\r\n"); InterlockedExchange(&active,-1); return false;
    }
    const auto handler=AddVectoredExceptionHandler(1,exception_handler);
    char line[160]; snprintf(line,sizeof line,"diagnostics pid=%lu handler=%p minidump=%s\r\n",
        GetCurrentProcessId(),handler,write_dump?"available":"unavailable"); emit(line);
    if (!handler) { InterlockedExchange(&active,-1); return false; }
    return true;
}

void checkpoint(const char *stage) {
    if (active!=1 || trace==INVALID_HANDLE_VALUE) return;
    InterlockedExchangePointer(&current_stage,const_cast<char *>(stage));
    char line[256]; snprintf(line,sizeof line,"begin stage=%s thread=%lu\r\n",stage,GetCurrentThreadId()); emit(line);
    // The process heap is stable. Other heaps can be destroyed by other threads
    // between enumeration and validation, so do not dereference those handles.
    const DWORD count=GetProcessHeaps(0,nullptr);
    HANDLE heap=GetProcessHeap(); const BOOL valid=HeapValidate(heap,0,nullptr);
    if (!valid) {
        snprintf(line,sizeof line,"INVALID process_heap=%p error=%lu stage=%s\r\n",heap,GetLastError(),stage); emit(line);
    }
    snprintf(line,sizeof line,"end stage=%s heaps=%lu process_heap=%p valid=%u\r\n",stage,count,heap,valid?1u:0u); emit(line);
}
}

// Called only by the opt-in in-process fail-fast observer. Fast-fail exceptions
// bypass VEH, so capture before the reporting routine terminates the process.
extern "C" __declspec(dllexport) void __cdecl xi12_shutdown_failure_dump(const DWORD *registers,
    const uintptr_t *frames,unsigned count) {
    using namespace xi12::native::shutdown_diagnostics;
    if (active!=1 || !registers) return;
    char line[256];
    snprintf(line,sizeof line,"failure-report observer thread=%lu stage=%s eip=%08lx esp=%08lx ebp=%08lx ecx=%08lx edx=%08lx\r\n",
        GetCurrentThreadId(),static_cast<const char *>(current_stage),registers[0],registers[1],registers[2],registers[5],registers[6]);
    emit(line);
    for(unsigned i=0;i<count && i<64;++i) { snprintf(line,sizeof line,"frame %u %p\r\n",i,reinterpret_cast<void *>(frames[i])); emit(line); }
#if defined(_M_IX86)
    CONTEXT context{}; RtlCaptureContext(&context);
    context.Eip=registers[0]; context.Esp=registers[1]; context.Ebp=registers[2];
    context.Eax=registers[3]; context.Ebx=registers[4]; context.Ecx=registers[5];
    context.Edx=registers[6]; context.Esi=registers[7]; context.Edi=registers[8];
    EXCEPTION_RECORD record{}; record.ExceptionCode=0xc0000374u; record.ExceptionAddress=reinterpret_cast<void *>(context.Eip);
    EXCEPTION_POINTERS exception{&record,&context}; dump(&exception);
#else
    dump(nullptr);
#endif
}

extern "C" __declspec(dllexport) void __cdecl xi12_shutdown_phase_probe(unsigned phase) {
    static const char *const names[]{"pre-zone", "after-first-zone", "after-second-zone"};
    if (phase<3) xi12::native::shutdown_diagnostics::checkpoint(names[phase]);
}
