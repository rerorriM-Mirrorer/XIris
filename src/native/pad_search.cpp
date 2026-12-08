#include "pad_search.hpp"
#include "game.hpp"
#include "xi.hpp"

namespace xi12::native {
namespace {
bool redirect(uintptr_t site, uintptr_t to) { const auto relative = uint32_t(to - site - 5); return game::write_code(site + 1, &relative, 4); }
// A number that changes when an input device is plugged in or out; 0: unknown.
uint64_t attached_devices() {
    RAWINPUTDEVICELIST list[256]; UINT room = 256;
    const UINT n = GetRawInputDeviceList(list, &room, sizeof *list);
    if (n == UINT(-1)) return 0;
    uint64_t sum = n + 1;
    for (UINT i = 0; i < n; ++i) { const uint64_t handle = reinterpret_cast<uintptr_t>(list[i].hDevice); sum += handle * handle; }
    return sum;
}
}
PadSearch *PadSearch::live_ = nullptr;
PadSearch::Search PadSearch::search_ = nullptr;
void PadSearch::init() {
    PadSearchCall found{};
    if (const char *missing = discover_pad_search(ClientText::loaded(reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"))), found)) {
        log("native: the game's gamepad search is left as it is (%s not found)", missing); return;
    }
    search_ = reinterpret_cast<Search>(found.search);
    if (!redirect(found.call, reinterpret_cast<uintptr_t>(&hook))) return;
    site_ = found;
    live_ = this;
    log("native: the game's gamepad search waits for a device to be plugged in or out");
}
void PadSearch::shutdown() {
    if (live_ != this) return;
    live_ = nullptr;   // (someone else's call into ours passes on)
    if (site_.call + 5 + *reinterpret_cast<const uint32_t *>(site_.call + 1) == reinterpret_cast<uintptr_t>(&hook)) redirect(site_.call, site_.search);
}
void PadSearch::frame() {
    if (live_ == this && !*reinterpret_cast<const uint8_t *>(site_.enabled)) devices_ = 0;   // (switched on again, it searches once whatever is plugged in)
}
void __fastcall PadSearch::hook(void *input, void *) {
    const auto now = attached_devices();
    if (live_ && now && now == live_->devices_) return;
    if (live_) live_->devices_ = now;
    search_(input);
}
}
