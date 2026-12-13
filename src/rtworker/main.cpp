// xiris-helper.exe: the renderer's 64-bit helper. It is given the name of a shared block and plays the look role
// (look_role.cpp) on it; any other block is refused.
#include "look_protocol.hpp"
#include "look_role.hpp"
#ifdef XI12_NR_PROBE
#include "look_nr.hpp"
#endif

#include <cstring>
#include <vector>

namespace {
// The helper's graphics DLLs, linked to load late (/DELAYLOAD, CMakeLists.txt) and loaded here by hand first: when one cannot
// load, its name, the copies the loader looks at and what each of them needs go to xiris-helper.log. Linked to load at start,
// a missing one stopped the helper before its first line (exit code 0xC0000135 under Wine, #8).
const wchar_t *const kDlls[] = {L"d3d12.dll", L"dxgi.dll", L"d3dcompiler_47.dll"};

// One copy of a DLL that did not load: its size, its kind and, for the copy the loader tried (the first one there),
// whichever of its own imports do not load either. Returns whether the file is there.
bool describe(const wchar_t *path, bool tried) {
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        xi12::look::start_line("  %ls: not there", path);
        return false;
    }
    std::vector<unsigned char> data(GetFileSize(file, nullptr));
    DWORD got = 0;
    const bool read = !data.empty() && ReadFile(file, data.data(), DWORD(data.size()), &got, nullptr) && got == data.size();
    CloseHandle(file);
    const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(data.data());
    if (!read || data.size() < 0x200 || dos->e_magic != IMAGE_DOS_SIGNATURE || DWORD(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > data.size()) {
        xi12::look::start_line("  %ls: %zu bytes, not a DLL", path, data.size());
        return true;
    }
    const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(data.data() + dos->e_lfanew);
    const bool x64 = nt->FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64;
    const char *wine = nullptr;   // Wine marks its own DLLs in the DOS stub
    for (const char *mark : {"Wine builtin DLL", "Wine placeholder DLL"})
        for (size_t i = 0x40; i + strlen(mark) <= 0x200 && !wine; ++i)
            if (!memcmp(data.data() + i, mark, strlen(mark)))
                wine = mark;
    xi12::look::start_line("  %ls: %zu bytes, %s%s%s%s", path, data.size(), x64 ? "64-bit" : "not 64-bit (passed over)",
                           wine ? ", " : "", wine ? wine : "", x64 && !tried ? "; not tried: the loader stops at the copy above" : "");
    if (!x64 || !tried)
        return x64;
    const IMAGE_DATA_DIRECTORY imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    const auto *section = IMAGE_FIRST_SECTION(nt);
    if (reinterpret_cast<const unsigned char *>(section + nt->FileHeader.NumberOfSections) > data.data() + data.size())
        return true;
    auto offset = [&](DWORD rva) -> size_t {   // a file offset for an address in the image; 0 when outside every section
        for (WORD s = 0; s < nt->FileHeader.NumberOfSections; ++s)
            if (rva >= section[s].VirtualAddress && rva < section[s].VirtualAddress + section[s].SizeOfRawData)
                return rva - section[s].VirtualAddress + section[s].PointerToRawData;
        return 0;
    };
    int loaded = 0, missing = 0;
    for (size_t at = offset(imports.VirtualAddress); at && at + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= data.size();
         at += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
        const auto *entry = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(data.data() + at);
        const size_t name = entry->Name ? offset(entry->Name) : 0;
        if (!name || name >= data.size() || !memchr(data.data() + name, 0, data.size() - name))
            break;
        const char *dll = reinterpret_cast<const char *>(data.data() + name);
        if (LoadLibraryA(dll)) {
            ++loaded;
        } else {
            ++missing;
            xi12::look::start_line("    it needs %s, which does not load either (error %lu)", dll, GetLastError());
        }
    }
    if (!missing)
        xi12::look::start_line("    the %d DLLs it needs all load: the loader refused this file itself (a DLL setting above?)",
                               loaded);
    return true;
}

bool load_dlls() {
    wchar_t overrides[1024];
    const DWORD length = GetEnvironmentVariableW(L"WINEDLLOVERRIDES", overrides, 1024);
    if (length && length < 1024)
        xi12::look::start_line("WINEDLLOVERRIDES=%ls", overrides);
    for (const wchar_t *name : kDlls) {
        if (HMODULE module = LoadLibraryW(name)) {
            wchar_t path[MAX_PATH] = L"";
            GetModuleFileNameW(module, path, MAX_PATH);
            xi12::look::start_line("%ls from %ls", name, path);
            continue;
        }
        xi12::look::start_line("%ls could not be loaded (error %lu); the copies the loader looks at, in its order:", name,
                               GetLastError());
        wchar_t folder[MAX_PATH] = L"", system[MAX_PATH] = L"", path[MAX_PATH];
        const DWORD n = GetModuleFileNameW(nullptr, folder, MAX_PATH);
        if (wchar_t *slash = n && n < MAX_PATH ? wcsrchr(folder, L'\\') : nullptr)
            *slash = 0;
        GetSystemDirectoryW(system, MAX_PATH);
        bool tried = false;   // the first 64-bit copy there is the one the loader tried
        for (const wchar_t *dir : {static_cast<const wchar_t *>(folder), static_cast<const wchar_t *>(system)})
            if (*dir && swprintf_s(path, L"%ls\\%ls", dir, name) > 0 && describe(path, !tried))
                tried = true;
        return false;
    }
    return true;
}
}

int wmain(int argc, wchar_t **argv) {
    // A DLL that cannot load fails the call (error 193 and the log above) instead of a "Bad Image" box that holds the helper.
    SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
#ifdef XI12_NR_PROBE
    if (argc >= 2 && !wcscmp(argv[1], L"--nr-probe"))   // DLSS 5 on one saved picture, without the game (look_nr.hpp)
        return load_dlls() ? xi12::look::nr_probe(argc, argv) : xi12::look::exit_dll_missing;
#endif
    if (argc != 2 && argc != 3)   // the mapping's name, and the folder of NVIDIA's DLL
        return 1;
    if (!load_dlls())
        return xi12::look::exit_dll_missing;
    xi12::look::start_line("the control block %ls", argv[1]);
    HANDLE mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, argv[1]);
    if (!mapping) {
        xi12::look::start_line("the control block could not be opened (error %lu)", GetLastError());
        return 2;
    }
    void *view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, 0);   // the whole mapping: the block starts with its magic
    if (!view) {
        xi12::look::start_line("the control block could not be mapped (error %lu)", GetLastError());
        CloseHandle(mapping);
        return 3;
    }
    MEMORY_BASIC_INFORMATION region{};
    const size_t size = VirtualQuery(view, &region, sizeof region) ? region.RegionSize : 0;
    const uint32_t magic = size >= sizeof(uint32_t) ? *static_cast<const uint32_t *>(view) : 0;
    const int code = magic == xi12::look::magic ? xi12::look::look_role(argv[1], view, size, argc == 3 ? argv[2] : nullptr) : 4;
    UnmapViewOfFile(view);
    CloseHandle(mapping);
    return code;
}
