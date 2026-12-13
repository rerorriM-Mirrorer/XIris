// Reading upload memory (upload_read.hpp), offline: every offset and size gives the bytes a plain copy gives, and a read
// of a buffer's last bytes, right before a page no one may read, does not fault.
#include "upload_read.hpp"
#include <windows.h>
#include <cstdio>

using xi12::native::upload_read;
static int failed = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAILED line %d: %s\n", __LINE__, #c); ++failed; } } while (0)

int main() {
    // Two pages, the second one unreadable; the bytes fill the first to its very end.
    auto *pages = static_cast<uint8_t *>(VirtualAlloc(nullptr, 8192, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    CHECK(pages != nullptr);
    if (!pages) return 1;
    DWORD old = 0;
    CHECK(VirtualProtect(pages + 4096, 4096, PAGE_NOACCESS, &old));
    for (unsigned i = 0; i < 4096; ++i) pages[i] = uint8_t(i * 37 + 11);
    for (unsigned at = 0; at < 64; ++at)
        for (unsigned size = 1; size <= 16; ++size) {
            uint8_t got[16]{}, want[16]{};
            upload_read(pages + at, got, size);   // (from the start of a page)
            std::memcpy(want, pages + at, size);
            CHECK(std::memcmp(got, want, size) == 0);
            const uint8_t *end = pages + 4096 - size - at;   // (ending `at` bytes before the unreadable page)
            upload_read(end, got, size);
            std::memcpy(want, end, size);
            CHECK(std::memcmp(got, want, size) == 0);
        }
    // upload_copy: every offset and a run of sizes up to a few lines, from a page's start and up to its unreadable end
    for (unsigned at = 0; at < 64; ++at)
        for (unsigned size = 0; size <= 300; size += (size < 70 ? 1 : 23)) {
            uint8_t got[320]{}, want[320]{};
            xi12::native::upload_copy(pages + at, got, size);
            std::memcpy(want, pages + at, size);
            CHECK(std::memcmp(got, want, size) == 0);
            const uint8_t *end = pages + 4096 - size - at;
            xi12::native::upload_copy(end, got, size);
            std::memcpy(want, end, size);
            CHECK(std::memcmp(got, want, size) == 0);
        }
    std::printf("upload read: %s (streaming loads %s)\n", failed ? "FAILED" : "ok", xi12::native::streaming_loads() ? "used" : "not available");
    VirtualFree(pages, 0, MEM_RELEASE);
    return failed;
}
