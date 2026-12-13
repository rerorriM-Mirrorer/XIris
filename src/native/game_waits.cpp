// The game's waits counted in drawn frames, kept to the wall clock (game_waits.hpp).
// TrueFPS's findings (SQLCommit, version 1.3, MIT licence; THIRD_PARTY_NOTICES.md): watchdog.h and caret.h, rebuilt here.
#include "game_waits.hpp"
#include "guarded_read.hpp"
#include "xi.hpp"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace xi12::native {
namespace {
std::vector<uint8_t> with_word(std::vector<uint8_t> bytes, uint32_t value) {
    for (int k = 0; k < 4; ++k) bytes.push_back(uint8_t(value >> (8 * k)));
    return bytes;
}
// Every place `bytes` lies in [start, start + size).
std::vector<uintptr_t> all_of(uintptr_t start, size_t size, const std::vector<uint8_t> &bytes) {
    std::vector<uintptr_t> out;
    const auto *b = reinterpret_cast<const uint8_t *>(start), *e = b + size;
    for (auto at = std::search(b, e, bytes.begin(), bytes.end()); at != e; at = std::search(at + 1, e, bytes.begin(), bytes.end()))
        out.push_back(reinterpret_cast<uintptr_t>(at));
    return out;
}
// `v` and the `n` bytes after it inside the game's data.
bool in_data(ClientText text, uintptr_t v, size_t n) {
    const auto in = [&](uintptr_t start, size_t size) { return v >= start && n <= size && v - start <= size - n; };
    return in(text.data_start, text.data_size) || in(text.rdata_start, text.rdata_size);
}

constexpr uint32_t kAppShutdownCount = 0x24, kAppState = 0x44, kAppStateShutdown = 0xD, kCaretCounter = 0x20;
constexpr int kCaretPeriod = 26, kCursorPeriod = 24;
constexpr double kPollsPerSecond = 30, kNativePerSecond = 30;
struct CursorSpec { const char *name, *code; uint32_t offset; uint8_t width; };
// FAQ and character naming windows: sprite (counter >> 2) % 6, a 24-draw cycle (a WORD taken mod 24, or a DWORD that counts).
constexpr CursorSpec kCursors[4] = {
    {"faqsub  ", "66 8B 45 2C C1 E8 02 99 F7 FE 8B 01 8B 0C 90 E8 ?? ?? ?? ?? 66 8B 45 2C B9 18 00 00 00 66 40 5F 25 FF FF 00 00 5E 99 F7 F9 66 89 55 2C", 0x2C, 2},
    {"faqmain ", "66 8B 86 C2 02 00 00 03 D3 B9 06 00 00 00 C1 E8 02 52 99 F7 F9 8B 07 8B 0C 90 E8 ?? ?? ?? ?? 66 8B 86 C2 02 00 00 B9 18 00 00 00 66 40 5F 25 FF FF 00 00 99 F7 F9 66 89 96 C2 02 00 00", 0x2C2, 2},
    {"hnhead  ", "8B 46 1C 83 C2 06 BF 06 00 00 00 52 33 D2 C1 E8 02 F7 F7 8B 01 8B 0C 90 E8 ?? ?? ?? ?? FF 46 1C", 0x1C, 4},
    {"hnnaming", "8B 46 2C BF 06 00 00 00 99 83 E2 03 8B 09 03 C2 C1 F8 02 99 F7 FF 8B 0C 91 E8 ?? ?? ?? ?? 8B 46 2C 5F 40 89 46 2C", 0x2C, 4},
};

// The window's global slot from its registry record ("menu    " and its name, 16 zero bytes, the slot at +0x20), and the class
// its one construction site puts there (`call ctor; mov [slot],eax`, the ctor storing the vtable, or `mov dword [esi],vtable;
// call init; mov [slot],esi`).
GameWaitSites::Cursor find_cursor(ClientText text, const CursorSpec &spec) {
    if (!text.find(spec.code)) return {};
    std::vector<uint8_t> record(spec.name, spec.name + 8);
    record.insert(record.begin(), {'m', 'e', 'n', 'u', ' ', ' ', ' ', ' '});
    record.resize(record.size() + 16, 0);
    auto records = all_of(text.data_start, text.data_size, record);
    const auto in_rdata = all_of(text.rdata_start, text.rdata_size, record);
    records.insert(records.end(), in_rdata.begin(), in_rdata.end());
    if (records.size() != 1 || !in_data(text, records[0], 0x24)) return {};
    const uintptr_t slot = word(records[0] + 0x20);
    if (!in_data(text, slot, 4)) return {};
    uintptr_t vtable = 0;
    int sites = 0;
    for (const uintptr_t at : all_of(text.start, text.size, with_word({0xA3}, uint32_t(slot)))) {
        const uintptr_t ctor = text.branch(at - 5);
        if (!ctor) continue;
        ++sites;
        for (uintptr_t i = ctor; i + 6 <= ctor + 0x200 && text.contains(i, 6) && *reinterpret_cast<const uint8_t *>(i) != 0xC3; ++i)
            if (*reinterpret_cast<const uint8_t *>(i) == 0xC7 && *reinterpret_cast<const uint8_t *>(i + 1) == 0x06) vtable = word(i + 2);
    }
    for (const uintptr_t at : all_of(text.start, text.size, with_word({0x89, 0x35}, uint32_t(slot)))) {
        if (!text.contains(at - 11, 11) || !text.matches(at - 11, "C7 06 ?? ?? ?? ?? E8")) continue;
        ++sites;
        vtable = word(at - 9);
    }
    if (sites != 1 || !in_data(text, vtable, 0x14) || !text.contains(word(vtable + 0x10))) return {};
    return {slot, vtable, spec.offset, spec.width};
}
}   // namespace

void discover_game_waits(ClientText text, uintptr_t app_slot, GameWaitSites &out, std::string &missing) {
    out = {};
    missing.clear();
    const auto note = [&](const char *what) { missing += std::string(missing.empty() ? "" : ", ") + what; };
    // The connection timeout: `mov eax,[n]; xor ecx,ecx; inc eax; cmp eax,limit; mov [n],eax; setge cl; ...`, and a reset
    // (`mov dword [n],0; ret`) naming the same counter.
    if (const uintptr_t poll = text.find("A1 ?? ?? ?? ?? 33 C9 40 3D ?? ?? ?? ?? A3 ?? ?? ?? ?? 0F 9D C1 8B C1 C3")) {
        const uintptr_t counter = text.data_operand(poll + 1);
        const uint32_t limit = word(poll + 9);
        auto reset = with_word({0xC7, 0x05}, uint32_t(counter));
        reset.insert(reset.end(), {0, 0, 0, 0, 0xC3});
        if (counter && word(poll + 14) == counter && limit && limit <= 0x10000 && !all_of(text.start, text.size, reset).empty())
            out.watchdog = counter, out.watchdog_limit = limit;
    }
    if (!out.watchdog) note("the connection timeout");
    // The logout's wait (exit state 0xD), its leave to state 0xE right after it, its one caller, and that caller inside the
    // frame root the app object's call reaches: the wait counts on the app object.
    if (const uintptr_t wait = text.find("56 8B F1 0F BF 46 04 83 F8 03 77 1D FF 24 85 ?? ?? ?? ?? 8B CE E8 ?? ?? ?? ?? 84 C0 74 0B "
                                         "C7 46 24 84 03 00 00 66 FF 46 04 32 C0 5E C3 8B 46 24 85 C0 8D 48 FF 89 4E 24")) {
        bool leaves = false;
        for (const uintptr_t at : all_of(wait, 0x100, {0xC7, 0x46, 0x44, 0x0E, 0, 0, 0, 0xC6, 0x46, 0x0A, 0x00, 0xB0, 0x01, 0x5E, 0xC3})) leaves = leaves || at > wait;
        uintptr_t caller = 0;
        int calls = 0;
        for (const uintptr_t at : all_of(text.start, text.size, {0x8B, 0xCE, 0xC7, 0x02, 0xA0, 0, 0, 0, 0xE8}))
            if (text.branch(at + 8) == wait) caller = at, ++calls;
        if (leaves && calls == 1 && app_slot)
            for (const uintptr_t at : all_of(text.start, text.size, with_word({0x8B, 0x0D}, uint32_t(app_slot)))) {
                const uintptr_t root = text.matches(at + 6, "83 C4 10 E8") ? text.branch(at + 9) : 0;
                if (root && caller > root && caller - root < 0x1000) { out.shutdown = true; break; }
            }
    }
    if (!out.shutdown) note("the logout's wait");
    // The camera's collision refresh: `mov eax,[n]; test eax,eax; jle; dec eax; mov [n],eax`, set to 60 in one place.
    if (const uintptr_t grace = text.find("A1 ?? ?? ?? ?? 85 C0 7E 06 48 A3 ?? ?? ?? ?? D9 47 48 D8 67 54")) {
        const uintptr_t n = text.data_operand(grace + 1);
        auto setter = with_word({0xC7, 0x05}, uint32_t(n));
        setter.insert(setter.end(), {0x3C, 0, 0, 0});
        if (n && word(grace + 11) == n && all_of(text.start, text.size, setter).size() == 1) out.camera_grace = n;
    }
    if (!out.camera_grace) note("the camera's collision refresh");
    // The chat caret: the timer block in its draw (hidden 10, shown 15, hidden 1) and the constructor publishing the object.
    const uintptr_t timer = text.find("8B 46 20 83 F8 19 C6 44 24 10 00 7C 09 C7 46 20 00 00 00 00 EB 0E 83 F8 0A 7C 05 C6 44 24 10 01 40 89 46 20");
    const uintptr_t publish = text.find("A1 ?? ?? ?? ?? 89 35 ?? ?? ?? ?? 68 24 22 00 00 89 46 1C");
    if (timer && publish && text.data_operand(publish + 7)) out.caret_timer = timer, out.caret_slot = text.data_operand(publish + 7);
    else note("the chat caret");
    for (int i = 0; i < 4; ++i)
        if (!(out.cursors[i] = find_cursor(text, kCursors[i])).slot) note((std::string("the menu cursor ") + kCursors[i].name).c_str());
}

unsigned game_waits_found(const GameWaitSites &s) {
    unsigned n = (s.watchdog ? 1 : 0) + (s.shutdown ? 1 : 0) + (s.camera_grace ? 1 : 0) + (s.caret_slot ? 1 : 0);
    for (const auto &c : s.cursors) n += c.slot ? 1 : 0;
    return n;
}

void GameWaits::frame(const GameWaitSites &s, uintptr_t app_slot, double seconds) {
    if (s.watchdog) {
        uint32_t held = 0;
        const bool was = watchdog_.waiting;
        if (watchdog_.next(*reinterpret_cast<volatile uint32_t *>(s.watchdog), seconds, s.watchdog_limit, held, kPollsPerSecond))
            *reinterpret_cast<volatile uint32_t *>(s.watchdog) = held;
        if (was && !watchdog_.waiting) {
            if (watchdog_.longest >= 1)
                log("native: frame rate: the client waited %.1f s for the server (its timeout kept on the clock: %.0f s)", watchdog_.longest,
                    s.watchdog_limit / kPollsPerSecond);
            watchdog_.longest = 0;
        }
    }
    const uintptr_t app = app_slot ? *reinterpret_cast<const uintptr_t *>(app_slot) : 0;
    int32_t held = 0;
    if (s.shutdown && app && *reinterpret_cast<const uint32_t *>(app + kAppState) == kAppStateShutdown) {
        if (shutdown_.next(*reinterpret_cast<const int32_t *>(app + kAppShutdownCount), seconds, kPollsPerSecond, held))
            *reinterpret_cast<int32_t *>(app + kAppShutdownCount) = held;
    } else shutdown_ = {};
    if (s.camera_grace && grace_.next(*reinterpret_cast<const int32_t *>(s.camera_grace), seconds, kNativePerSecond, held))
        *reinterpret_cast<int32_t *>(s.camera_grace) = held;
    const double native = seconds * kNativePerSecond;
    // The caret's object, while its class's draw is the one holding the timer block.
    const uintptr_t caret = s.caret_slot ? *reinterpret_cast<const uintptr_t *>(s.caret_slot) : 0;
    uint32_t head[kCaretCounter / 4 + 1], slot = 0;   // the object up to its counter: its class's table first
    const uintptr_t table = read_guarded(caret, head, sizeof head) ? head[0] : 0;
    const uintptr_t draw = read_guarded(table + 0x10, &slot, 4) ? slot : 0;
    if (draw && s.caret_timer >= draw && s.caret_timer - draw < 0x200) {
        auto &counter = *reinterpret_cast<int32_t *>(caret + kCaretCounter);
        counter = caret_.next(counter, native, kCaretPeriod);
    } else caret_ = {};
    for (int i = 0; i < 4; ++i) {
        const auto &c = s.cursors[i];
        auto &mc = cursors_[i];
        const uintptr_t obj = c.slot ? *reinterpret_cast<const uintptr_t *>(c.slot) : 0;
        uintptr_t vtable = 0;
        uint32_t counter = 0;
        if (!read_guarded(obj, &vtable, sizeof vtable) || vtable != c.vtable || !read_guarded(obj + c.offset, &counter, c.width)) { mc = {}; continue; }
        if (mc.object != obj) mc = {obj, {}};
        const uint32_t phase = uint32_t(mc.clock.next(counter, native, kCursorPeriod));
        std::memcpy(reinterpret_cast<void *>(obj + c.offset), &phase, c.width);   // (little-endian: a WORD takes the low half)
    }
}
}
