// xiris-helper.exe: the renderer's 64-bit helper. It is given the name of a shared block and plays the look role
// (look_role.cpp) on it; any other block is refused.
#include "look_protocol.hpp"
#include "look_role.hpp"

int wmain(int argc, wchar_t **argv) {
    if (argc != 2 && argc != 3)   // the mapping's name, and the folder of NVIDIA's DLL
        return 1;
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
