#include "client_discovery.hpp"
#include "game.hpp"
#include "guarded_read.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

namespace xi12::native {

ClientText ClientText::loaded(uintptr_t base) {
    ClientText text{};
    if (base && game::text_section(reinterpret_cast<HMODULE>(base), text.start, text.size)) {
        const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
        const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS32 *>(base + dos->e_lfanew);
        auto *section = IMAGE_FIRST_SECTION(nt);
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
            if (std::memcmp(section->Name, ".data", 6) == 0) {
                text.data_start = base + section->VirtualAddress;
                text.data_size = section->Misc.VirtualSize;
            } else if (std::memcmp(section->Name, ".rdata", 7) == 0) {
                text.rdata_start = base + section->VirtualAddress;
                text.rdata_size = section->Misc.VirtualSize;
            }
        }
    }
    return text;
}


uintptr_t ClientText::find(const char *pattern) const {
    return game::find_unique(start, size, pattern);
}

bool ClientText::matches(uintptr_t address, const char *pattern) const {
    const auto bytes = (std::strlen(pattern) + 1) / 3;
    return contains(address, bytes) && game::find_unique(address, bytes, pattern) == address;
}

bool ClientText::contains(uintptr_t address, size_t length) const {
    return address >= start && length <= size && address - start <= size - length;
}

uintptr_t ClientText::branch(uintptr_t site, uint8_t opcode) const {
    if (!contains(site, 5) || *reinterpret_cast<const uint8_t *>(site) != opcode)
        return 0;
    int32_t rel;
    std::memcpy(&rel, reinterpret_cast<const void *>(site + 1), sizeof rel);
    const auto target = site + 5 + rel;
    return contains(target) ? target : 0;
}

uintptr_t ClientText::data_operand(uintptr_t address, size_t length) const {
    if (!contains(address, sizeof(uint32_t)))
        return 0;
    const uintptr_t value = word(address);
    const auto in = [&](uintptr_t start, size_t size) {
        return value >= start && length <= size && value - start <= size - length;
    };
    return in(data_start, data_size) || in(rdata_start, rdata_size) ? value : 0;
}

bool discover_eye_processor(ClientText text, uintptr_t vtable, EyeProcessor &out) {
    out = {};
    // All three methods must belong to the same loaded, read-only native table.
    if (vtable < text.rdata_start || text.rdata_size < 0x90 ||
        vtable - text.rdata_start > text.rdata_size - 0x90) return false;
    const auto point = word(vtable + 0x50), flare = word(vtable + 0x80);
    auto bounds = uintptr_t(word(vtable + 0x8c));
    if (text.matches(bounds, "8B 44 24 1C 8B 54 24 18 89 44 24 1C 89 54 24 18 E9"))
        bounds = text.branch(bounds + 0x10, 0xe9);
    if (!text.matches(bounds, "83 EC 10 56 57 8B F9 8B 54 24 2C 52 8B 54 24 2C C7 87 94 0A 00 00 00 00 00 00 C7 87 98 0A 00 00") ||
        !text.matches(bounds + 0x68, "8B 0D ?? ?? ?? ?? 56 8B 01 FF 50 24") ||
        !text.matches(bounds + 0x25a, "C2 1C 00")) return false;
    // Both variants take XYZ input/output, but SSE reads four input floats in
    // flare and requires 16-byte view rows. ret12/ret28 validate the stack ABI.
    const bool x87 = text.matches(point, "8B 44 24 0C 8B 4C 24 08 D9 00 D9 40 04 D9 40 08") &&
        text.matches(point + 0x5b, "C2 0C 00") &&
        text.matches(flare, "53 8B 5C 24 10 85 DB 0F 8E ?? ?? ?? ?? 8B 4C 24 14 8B 54 24 18 56 8B 74 24 0C 57 8B 7C 24 14 D9 01 D8 0E") &&
        text.matches(flare + 0x110, "C2 1C 00");
    const bool sse = text.matches(point, "56 57 8B 74 24 10 8B 7C 24 14 0F 28 26 0F 28 6E 10 0F 28 76 20 0F 28 7E 30") &&
        text.matches(point + 0x65, "C2 0C 00") &&
        text.matches(flare, "51 53 8B 5C 24 14 8D 91 A0 0B 00 00 85 DB 89 54 24 04 0F 8E ?? ?? ?? ?? 8B 4C 24 10 56 57 8B 74 24 20 0F 28 26") &&
        text.matches(flare + 0x97, "0F 29 07") && text.matches(flare + 0x10c, "C2 1C 00");
    if (!x87 && !sse) return false;
    out = {point, flare, bounds, sse};
    return true;
}

const char *discover_screen_visibility(ClientText text, ScreenVisibilityHooks &out) {
    ScreenVisibilityHooks h{};
    // The entry saves a stereo flag around the implementation and returns with `ret 24h` (nine stack words).
    h.query = text.find("A1 ?? ?? ?? ?? 53 56 8B F1 8A 98 28 08 00 00 C6 80 28 08 00 00 00");
    if (!h.query || !text.matches(h.query + 0x6c, "88 98 28 08 00 00 8B C6 5E 5B C2 24 00"))
        return "screen-rectangle test entry and return";
    h.impl = text.branch(h.query + 0x55);
    if (!h.impl || !text.matches(h.impl, "83 EC 18 53 55 56 57 8B 7C 24 2C 89 4C 24 14 D9 07 E8"))
        return "screen-rectangle test implementation";
    // The answering lets the game's own test draw and only defers its readback, so it depends on this: the test reads
    // its result through the readback called with 0 (no reveal delay), which counts bit 7 of every second pixel of every
    // second row of the 16 x 16 result picture.
    if (!text.matches(h.impl + 0x1d3, "6A 00 8B CE E8"))
        return "screen-rectangle readback call";
    h.read = text.branch(h.impl + 0x1d7);
    if (!h.read || !text.matches(h.read + 0x8b, "8D 4A 40 8B C2 3B D1 73 11 8B 18 83 C0 08 81 E3 80 00 00 00") ||
        !text.matches(h.read + 0xbc, "5B 8A 44 24 20 C1 FE 05 84 C0 74 10"))
        return "screen-rectangle readback count";

    const auto character = text.find("8D 8E F0 08 00 00 E8 ?? ?? ?? ?? 3B C5 89 86 F4 09 00 00 0F 85 ?? ?? ?? ?? 8A 86 B2 00 00 00");
    if (character && text.branch(character + 6) == h.query)
        h.character_call = character + 6;
    const auto door = text.find("8D 8E 8C 08 00 00 E8 ?? ?? ?? ?? 85 C0 0F 84 ?? ?? ?? ?? 8D 8C 24 E0 00 00 00");
    if (door && text.branch(door + 6) == h.query)
        h.door_call = door + 6;
    const auto glow = text.find("E8 ?? ?? ?? ?? 89 44 24 18 DB 44 24 18 5E D8 0D ?? ?? ?? ?? 83 C4 10");
    if (glow && text.branch(glow) == h.query)
        h.glow_call = glow;
    // Characters are tested in one frame of four (frame counter mod 4 against +0x9F0) unless forced; this `jz`
    // leads to the block that ends in the character test, and in the other frames the code falls through to the
    // `cmp [esi+0x9F4], ebp` after it. Every-frame testing jumps from that `cmp` to the same block: the bytes from the
    // `mov edi` up to the `jz` opcode stay the game's, because TrueFPS locates and checks exactly those (its "light
    // visibility re-check", which retargets the counter call). Nothing else in the client enters that `cmp`: no
    // branch and no stored address leads there, in the two client builds checked (static scan).
    const auto gate = text.find("8B BE F0 09 00 00 E8 ?? ?? ?? ?? 25 03 00 00 80 79 05 48 83 C8 FC 40 3B C7 74 ?? 39 AE F4 09 00 00 0F 84");
    if (gate && h.character_call) {
        const auto jz = gate + 0x19;
        const auto short_target = [](uintptr_t jump) { return jump + 2 + *reinterpret_cast<const int8_t *>(jump + 1); };
        const auto target = short_target(jz);
        // Before the frame-of-four compare, the same function tests the character at once (the same block) when its
        // forced byte (+0x9F8 from the actor; set when the actor is made and by the game's "test everyone again"),
        // the event flag of its entity (local +0x13: the entity at actor + 0x70 has bit 7 or 8 of +0x120 set) or a
        // global mode is set. The counter is the value at +offset of the object a global points to.
        const auto before = gate - 0x29;
        const auto event = text.find("8B 46 70 C6 44 24 13 00 3B C7 C6 44 24 1B 00 74 ?? 8B 88 20 01 00 00 8B D1 C1 EA 07 F6 C2 01"
                                     " 75 ?? C1 E9 08 F6 C1 01 74 ?? C6 44 24 13 01");
        const auto counter = text.branch(gate + 6);
        if (h.character_call - target == 0xbc && text.matches(target, "8B 16 8B CE FF 92 58 03 00 00") &&
            text.matches(before, "39 6C 24 14 75 ?? 39 6C 24 1C 75 ?? 8A 86 F8 09 00 00 84 C0 75 ?? 8A 44 24 13 84 C0 75 ??"
                                 " 8B 0D ?? ?? ?? ?? 39 69 ?? 75 ??") &&
            short_target(before + 0x14) == target && short_target(before + 0x1c) == target &&
            short_target(before + 0x27) == target && event && event < gate && gate - event < 0x1000 && counter &&
            text.matches(counter, "A1 ?? ?? ?? ?? 8B 40 ?? C3")) {
            h.counter_object = text.data_operand(counter + 1);
            h.counter_offset = *reinterpret_cast<const uint8_t *>(counter + 7);
            h.mode_object = text.data_operand(before + 0x20);
            h.mode_offset = *reinterpret_cast<const uint8_t *>(before + 0x26);
            const auto fallthrough = jz + 2;
            const auto jump = intptr_t(target) - intptr_t(fallthrough + 2);   // a short jump from the `cmp`
            if (h.counter_object && h.mode_object && jump >= -128 && jump <= 127) {
                h.character_gate = fallthrough;
                h.character_test = target;
            }
        }
    }
    // The character box producer (CXiSkeletonActor): two calls of the game's four-float store, (box, x, y, z, w) pushed
    // right to left, set the box's minimum to (1000, 1000, 1000, 1) and its maximum to (-1000, -1000, -1000, 1) before
    // the eight corners are projected into it. Nothing else is pushed between them (the whole stretch matches), and the
    // character test reads its rectangle from the same box words.
    const auto producer = text.find("8D 8C 24 AC 00 00 00 51 8B 0D ?? ?? ?? ?? 6A 02 E8 ?? ?? ?? ?? 8D 8C 24 44 01 00 00");
    const auto start = producer - 0xf9, store_min = producer - 0x34, store_max = producer - 0x14;
    if (producer && h.character_call &&
        text.matches(start,
            "68 00 00 80 3F D9 1F D9 C3 89 86 50 09 00 00 68 00 00 7A 44 D9 9E 1C 09 00 00 68 00 00 7A 44 8D 86 F8 08 00 00"
            " D9 96 20 09 00 00 D9 C1 8B CA 68 00 00 7A 44 D9 9E 28 09 00 00 D9 C3 50 89 96 40 09 00 00 D9 9E 2C 09 00 00"
            " 89 8E 80 09 00 00 89 96 90 09 00 00 D9 96 30 09 00 00 D9 C2 D9 E0 D9 96 38 09 00 00 D9 C4 D9 9E 3C 09 00 00"
            " D9 C2 D9 E0 D9 96 48 09 00 00 D9 CD D9 9E 4C 09 00 00 D9 9E 58 09 00 00 D9 C4 D9 9E 5C 09 00 00 D9 96 60 09"
            " 00 00 D9 CB D9 9E 68 09 00 00 D9 C3 D9 9E 6C 09 00 00 D9 CA D9 9E 70 09 00 00 D9 9E 78 09 00 00 D9 C1 D9 9E"
            " 7C 09 00 00 D9 9E 88 09 00 00 D9 9E 8C 09 00 00 E8 ?? ?? ?? ?? 68 00 00 80 3F 68 00 00 7A C4 8D 86 08 09 00"
            " 00 68 00 00 7A C4 68 00 00 7A C4 50 E8 ?? ?? ?? ?? 83 C4 28 8D 8C 24 AC 00 00 00 E8") &&
        text.branch(store_min) == text.branch(store_max) &&
        text.matches(text.branch(store_min),
            "8B 44 24 04 8B 4C 24 0C D9 44 24 08 8B 54 24 10 89 48 04 8B 4C 24 14 89 50 08 D9 18 89 48 0C C3") &&
        text.matches(h.character_call - 0x93,
            "D9 86 10 09 00 00 D8 A6 00 09 00 00 8B 8E 0C 09 00 00 8B 96 F8 08 00 00 8B 86 FC 08 00 00") &&
        text.matches(h.character_call - 0x4e, "8B 86 08 09 00 00")) {
        // x is the last value pushed before the box, y the one before it: the minimum's pushes at start + 0x2F (x) and
        // + 0x1A (y), the maximum's at + 0xDF and + 0xDA; each value follows its one-byte opcode.
        h.box_start[0] = start + 0x2f + 1;
        h.box_start[1] = start + 0x1a + 1;
        h.box_start[2] = start + 0xdf + 1;
        h.box_start[3] = start + 0xda + 1;
    }
    out = h;
    return nullptr;
}

bool eye_query_fields_match(const ClientText &text, const ScreenVisibilityHooks &hooks, uintptr_t producer, uintptr_t mode,
                            uintptr_t cdx_slot) {
    // The test's body asks a small routine for the top of the viewport stack (stack + 0x98 + [stack+0x158] * 0x18) and
    // reads its width and height; further on it loads the renderer object and the depth recorded in it.
    const auto top = text.branch(hooks.impl + 0x7c), owner = text.branch(hooks.query + 0x16);
    return top && owner && cdx_slot && text.matches(top, "33 C0 8A 81 58 01 00 00 8D 04 40 8D 84 C1 98 00 00 00 C3") &&
           text.matches(hooks.impl + 0x81, "8B 40 08") && text.branch(hooks.impl + 0xb8) == top &&
           text.matches(hooks.impl + 0xbd, "8B 40 0C") &&
           text.matches(hooks.impl + 0x3d1, "A1 ?? ?? ?? ?? 8B 54 24 28 8B 7C 24 24 8B 88 A4 01 00 00") &&
           text.data_operand(hooks.impl + 0x3d2) == cdx_slot &&
           text.matches(owner + 6, "8B 0D ?? ?? ?? ?? 8B 41 0C") &&
           // The character producer: `if (!actor->bounds(0))` before its box, `actor->player()` before the mode byte.
           text.matches(producer - 0x196, "8B 06 6A 00 8B CE FF 90 C8 03 00 00 85 C0") &&
           text.matches(mode - 0xe, "8B 16 8B CE FF 92 04 03 00 00 84 C0");
}

const char *discover_legacy_shadow_branch(ClientText text, uintptr_t &branch) {
    // The actor update compares the saved shadow choice and branches to the
    // stock off mode. The other read of the same setting selects detail.
    const auto selector = text.find("39 1D ?? ?? ?? ?? 0F 84 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C0 44 8B CE 50 8B 06 FF 90 BC 01 00 00");
    const auto setting = text.data_operand(selector + 2);
    if (!selector || !setting || !text.matches(selector + 0x42, "83 3D ?? ?? ?? ?? 02 75 ??") ||
        text.data_operand(selector + 0x44) != setting)
        return "actor shadow setting selector";

    const auto near_target = [](uintptr_t jump) {
        int32_t rel;
        std::memcpy(&rel, reinterpret_cast<const void *>(jump + 2), sizeof rel);
        return jump + 6 + rel;
    };
    const auto off = near_target(selector + 6);
    if (!text.matches(off, "66 C7 05 ?? ?? ?? ?? 03 00 E9 ?? ?? ?? ??"))
        return "actor shadow off assignment";
    const auto mode = text.data_operand(off + 3, sizeof(uint16_t));
    const auto rejoin = text.branch(off + 9, 0xe9);
    if (!mode || rejoin <= selector || rejoin >= off ||
        !text.matches(rejoin, "A0 ?? ?? ?? ?? A8 01 75 ?? 8A D0 68 ?? ?? ?? ?? 80 CA 01"))
        return "actor shadow off rejoin";

    const auto dispatcher = text.find("66 A1 ?? ?? ?? ?? 56 66 3D 03 00 8B F1 0F 83 ?? ?? ?? ?? 66 3D 02 00");
    if (!dispatcher || text.data_operand(dispatcher + 2, sizeof(uint16_t)) != mode ||
        !text.matches(near_target(dispatcher + 13), "B0 01 5E C2 04 00"))
        return "legacy shadow dispatcher mode/return";

    const auto geometry = text.find("66 83 3D ?? ?? ?? ?? 01 0F 85 ?? ?? ?? ?? D9 05 ?? ?? ?? ?? D8 1D ?? ?? ?? ?? DF E0 F6 C4 05 0F 8A");
    const auto surface = text.find("66 83 3D ?? ?? ?? ?? 01 56 8B F1 0F 85 ?? ?? ?? ?? A1 ?? ?? ?? ?? 6A 05 6A 01 6A 00");
    if (!geometry || !surface || text.data_operand(geometry + 3, sizeof(uint16_t)) != mode ||
        text.data_operand(surface + 3, sizeof(uint16_t)) != mode ||
        !text.matches(near_target(geometry + 8), "8D 4C 24 04 E8 ?? ?? ?? ?? 8D 4C 24 44 E8 ?? ?? ?? ?? 32 C0 5E") ||
        !text.matches(near_target(surface + 11), "32 C0 5E C2 04 00"))
        return "legacy shadow preparation mode/return";

    branch = selector + 6;
    return nullptr;
}

uintptr_t discover_generator_run(ClientText text) {
    // sub esp,4Ch; push ebx; push ebp; push esi | mov esi,ecx; push edi; mov byte [esp+13h],0; test byte [esi+0DCh],1; je
    return text.find("83 EC 4C 53 55 56 8B F1 57 C6 44 24 13 00 F6 86 DC 00 00 00 01 74 0C");
}

const char *discover_model_view(ClientText text, uintptr_t &site, uintptr_t &test) {
    // The drawer passes the model's box (+0x70) and the world matrix it built; a non-zero answer skips the whole draw.
    const auto at = text.find("8D 4D 70 8D 54 24 5C 51 8B 4C 24 14 52 E8 ?? ?? ?? ?? 85 C0 0F 85");
    if (!at)
        return "model view test call not found";
    const auto target = text.branch(at + 0xd);
    if (!target || !text.matches(target, "83 EC 60 53 56 8B 74 24 6C 57 8B 7C 24 74 33 C9 D9 06 D8 0F"))
        return "model view test not matched";
    site = at + 0xd;
    test = target;
    return nullptr;
}

float discover_widest_focal(ClientText text, uintptr_t camera_slot, uint32_t focal_offset) {
    // Page Down: the focal length read, minus 6 times the step, compared with the widest and, below it, set to it, then
    // handed on (the first of the two such steps; the other ends differently).
    const auto down = text.find("E8 ?? ?? ?? ?? D9 5C 24 ?? E8 ?? ?? ?? ?? D8 0D ?? ?? ?? ?? D8 6C 24 ?? D9 54 24 ?? "
        "D8 1D ?? ?? ?? ?? DF E0 F6 C4 05 7A ?? C7 44 24 ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B 54 24 ?? 52 E9");
    const auto read = down ? text.branch(down) : 0, compared_at = down ? text.data_operand(down + 30, sizeof(float)) : 0;
    if (!compared_at || !camera_slot || !text.matches(read, "A1 ?? ?? ?? ?? D9 80 ?? ?? ?? ?? C3") ||
        text.data_operand(read + 1) != camera_slot || word(read + 7) != focal_offset)
        return 0;
    const float compared = rd<float>(compared_at), written = rd<float>(down + 45);
    return compared == written && std::isfinite(written) && written > 0 ? written : 0;
}
float discover_card_push(ClientText text, uintptr_t builder) {
    // The centre's copy into the matrix (+0x30..+0x38), the push (|depth| under the cutoff, not 0: depth to -cutoff, x, y,
    // width and height times cutoff/depth, y turned over) and the turn-over for flags 4 and 8 the other way.
    const auto push = builder + 0xec;
    if (!builder || !text.matches(builder + 0x79, "8B 83 88 01 00 00 8B 74 24 10 89 45 30 8B 8B 8C 01 00 00 89 4D 34 8B 93 90 01 00 00") ||
        !text.matches(push, "D9 83 D8 00 00 00 D8 1D ?? ?? ?? ?? D9 83 D8 00 00 00 DF E0 F6 C4 05 7A 02 D9 E0 D8 1D ?? ?? ?? ?? DF E0 F6 C4 05 "
            "7A 6A D9 83 D8 00 00 00 D8 1D ?? ?? ?? ?? DF E0 F6 C4 44 0F 8B ?? ?? ?? ?? D9 05 ?? ?? ?? ?? D8 B3 D8 00 00 00 D9 C0 D8 8B D8 00 00 00 "
            "D9 E0 D9 9B D8 00 00 00 D9 C0 D8 4D 00 D9 5D 00 D9 C0 D8 8B B4 00 00 00 D9 9B B4 00 00 00 D9 C0 D8 8B D0 00 00 00 D9 9B D0 00 00 00 "
            "D8 8B D4 00 00 00 D9 E0 D9 9B D4 00 00 00") ||
        !text.matches(push + 0x92, "8B 83 0C 01 00 00 A8 04 0F 84 ?? ?? ?? ?? A8 08 0F 84 ?? ?? ?? ?? D9 83 D8 00 00 00 D9 E0 D9 9B D8 00 00 00 "
            "D9 83 D4 00 00 00 D9 E0 D9 9B D4 00 00 00"))
        return 0;
    const auto compare = text.data_operand(push + 0x1d), numerator = text.data_operand(push + 0x41);
    if (!compare || compare != numerator)
        return 0;
    const float cutoff = *reinterpret_cast<const float *>(compare);
    return std::isfinite(cutoff) && cutoff > 0 && cutoff < 10 ? cutoff : 0;
}

const char *discover_environment_hooks(ClientText text, EnvironmentHooks &out) {
    const auto environment = text.find("81 EC 10 01 00 00 A1 ?? ?? ?? ?? 53 55 56 8B 40 0C 33 DB 57 8B E9 8B 08 53 53 50 FF 91 F4 00 00 00 8B 15 ?? ?? ?? ?? BF 01 00 00 00");
    const auto call = text.find("8B 83 ?? ?? ?? ?? 5E 85 C0 74 ?? 8B CB E8 ?? ?? ?? ?? EB ?? 8B CB E8 ?? ?? ?? ?? 8B 83 ?? ?? ?? ?? 8B CB 89 83 ?? ?? ?? ?? E8");
    if (!environment || !call || text.branch(call + 13) != environment)
        return "zone environment dispatch";

    // The environment sets its primary slot before the ambient write. A second
    // light can go through the same helper, so read the slot chosen by the game.
    const auto primary = text.find("8B 95 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? 56 52 E8 ?? ?? ?? ?? 8D 85 ?? ?? ?? ?? 50 8B 85 ?? ?? ?? ?? 50 EB ?? 8B 0D ?? ?? ?? ?? 53 53 56 E8 ?? ?? ?? ?? 8B 8D ?? ?? ?? ?? 56 51 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? 8D BD ?? ?? ?? ?? 53 53 57 E8 ?? ?? ?? ??");
    if (!primary || primary != environment + 0x7a8 ||
        word(primary + 2) != word(primary + 0x33) ||
        !text.branch(primary + 14) || text.branch(primary + 14) != text.branch(primary + 0x3f) ||
        !text.matches(primary + 0x58, "8B 15 ?? ?? ?? ?? 8B 42 0C 8B 17 52 68 8B 00 00 00 8B 08 50 FF 91 C8 00 00 00"))
        return "zone directional light and ambient publication";

    // At this projection setter the light and ambient have both been published
    // and placement drawing has not started. Recover the live renderer from
    // the projection member passed to the setter.
    const auto projection = text.find("8D 95 ?? ?? ?? ?? B9 10 00 00 00 8B F0 8B FA F3 A5 8B 0D ?? ?? ?? ?? 52 6A 03 E8 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? 53 E8 ?? ?? ?? ?? D9 95");
    const auto setter = text.branch(projection + 26);
    const auto device = text.data_operand(environment + 7);
    if (!projection || projection != environment + 0x9ff ||
        !device || text.data_operand(projection + 19) != device ||
        text.data_operand(primary + 8) != device ||
        !text.matches(setter, "8B 54 24 08 53 8B 5C 24 08 8B C1 8B CB 56 83 E9 02 57 74 ?? 49 74 ??") ||
        !text.matches(setter + 0x3e, "8B 40 0C 52 53 50 8B 08 FF 91 94 00 00 00 5F 5E 5B C2 08 00"))
        return "zone projection setter and renderer member";

    out = {projection + 26, setter, word(projection + 2), word(primary + 2), word(primary + 0x4c), word(primary + 28)};
    return nullptr;
}

const char *discover_pad_search(ClientText text, PadSearchCall &out) {
    const auto none = text.find("A0 ?? ?? ?? ?? 84 C0 74 ?? 8B 8B ?? ?? 00 00 41 8B C1 89 8B ?? ?? 00 00 83 F8 5A 7E ?? 8B CB C7 83 ?? ?? 00 00 00 00 00 00 E8");
    if (!none) return "its place in the input update";
    const auto counter = [&](size_t at) { uint32_t offset; std::memcpy(&offset, reinterpret_cast<const void *>(none + at), sizeof offset); return offset; };
    const PadSearchCall found{none + 41, text.branch(none + 41), text.data_operand(none + 1, 1)};
    if (!found.search || !found.enabled || counter(11) != counter(20) || counter(11) != counter(33)) return "its operands";
    out = found;
    return nullptr;
}

uintptr_t tick_function(ClientText text, uintptr_t at) {
    if (text.matches(at, "E9")) at -= 33;   // game_time.cpp's jump in the padding after the function's 33 bytes
    return text.matches(at, "8B 0D ?? ?? ?? ?? D9 41 28 D8 1D ?? ?? ?? ?? DF E0 F6 C4 05 7A 07 D9 05 ?? ?? ?? ?? C3 D9 41 28 C3") ? at : 0;
}

std::vector<uintptr_t> tick_calls(ClientText text, const uintptr_t (&ticks)[2]) {
    // shortcut: an E8 byte inside another instruction whose next four bytes happen to lead into a tick function would be taken
    // for a call; none in the two builds checked (all 218 there are calls). A length disassembler would rule it out.
    std::vector<uintptr_t> calls;
    for (uintptr_t at = text.start; at + 5 <= text.start + text.size; ++at)
        if (const auto to = text.branch(at); to && (to == ticks[0] || to == ticks[1])) calls.push_back(at);
    return calls;
}

const char *discover_game_clock(ClientText text, GameClockSites &out) {
    out = {};
    // The divisor setter names the app object (`sub esp,100h; cmp eax,ecx; je; mov ecx,[app]`, the FPS addon's signature).
    const auto setter = text.find("81 EC 00 01 00 00 3B C1 74 21 8B 0D");
    const auto app = setter ? text.data_operand(setter + 12) : 0;
    if (!app) return "the app object (the divisor setter)";
    // The frame timing: `mov ebp,[Sleep]; mov [esi+28h],ebx; ... call [eax+24h] (rate); fmul; ...; fst [esi+2Ch];
    // fst [esi+28h]; fild [esi+30h]` (the uncut 60ths, the tick, the divisor its wait compares against).
    const auto timing = text.find("8B 2D ?? ?? ?? ?? 89 5E 28 88 5C 24 17 8B 4E 1C 8B F9 89 4C 24 18 8B 17 FF 52 30 8B 07 8B CF "
                                  "D9 5C 24 18 FF 50 24 D8 4C 24 18 D9 1D ?? ?? ?? ?? D9 05 ?? ?? ?? ?? D8 35 ?? ?? ?? ?? "
                                  "D9 56 2C D9 56 28 DB 46 30");
    if (!timing) return "the game's frame timing";
    // The two tick functions, back to back with the padding between and after them.
    static constexpr char kTick[] = "8B 0D ?? ?? ?? ?? D9 41 28 D8 1D ?? ?? ?? ?? DF E0 F6 C4 05 7A 07 D9 05 ?? ?? ?? ?? C3 D9 41 28 C3 "
                                    "90 90 90 90 90 90 90 90 90 90 90 90 90 90 90 ";
    const auto pair = text.find((std::string(kTick) + kTick).c_str());
    if (!pair) return "the tick functions";
    for (const uintptr_t tick : {pair, pair + 0x30}) {
        float one;
        const auto constant = text.data_operand(tick + 11, sizeof one);
        if (!constant || word(tick + 2) != app || word(tick + 24) != constant) return "the tick functions' operands";
        std::memcpy(&one, reinterpret_cast<const void *>(constant), sizeof one);
        if (one != 1.f) return "the tick functions' least tick";
    }
    const auto move = text.find("A1 ?? ?? ?? ?? 8B 16 8B 48 2C C7 44 24 18 00 00 00 00 89 4C 24 64");
    if (!move || word(move + 1) != app) return "your character's read of the frame's 60ths";
    out = {app, {pair, pair + 0x30}, move, timing};
    return nullptr;
}

const char *discover_cutscene(ClientText text, CutsceneSites &out) {
    out = {};
    // `mov al,[flag]; test al,al; je; mov al,1; ret; cmp word [..],0` and the cleanup's third byte write (TrueFPS's finding).
    const auto reader = text.find("A0 ?? ?? ?? ?? 84 C0 74 03 B0 01 C3 66 83 3D ?? ?? ?? ?? 00");
    const auto cleanup = text.find("C6 05 ?? ?? ?? ?? 00 C6 05 ?? ?? ?? ?? 00 C6 05 ?? ?? ?? ?? 00 66 89 3D ?? ?? ?? ??");
    const auto flag = reader ? text.data_operand(reader + 1, 1) : 0;
    if (!flag || !cleanup || word(cleanup + 16) != flag) return "the local event flag";
    // The menu UI's tick: `mov ecx,[eax+0Ch]; test ecx,ecx; je; mov edx,[ecx+08h]; test edx,edx; je; cmp eax,[focus]`.
    const auto menu = text.find("8B 48 0C 85 C9 74 ?? 8B 51 08 85 D2 74 ?? 3B 05 ?? ?? ?? ??");
    const auto focus = menu ? text.data_operand(menu + 16) : 0;
    if (!focus) return "the focused menu";
    out = {flag, focus};
    return nullptr;
}

const char *discover_celestial_clock(ClientText text, CelestialClockHooks &out) {
    // The arc routine follows its one caller directly and first reads the zone's fixed-time field (+0x1C8 here, the
    // matched displacement at update + 13): an already-changed call no longer reaches it, so it is not the stock one.
    const auto caller = text.find("A1 ?? ?? ?? ?? 50 E8 ?? ?? ?? ?? C3 A1 ?? ?? ?? ?? 81 EC B8 00 00 00 8B 80 C8 01 00 00 55 56 57 85 C0 8B F1");
    const auto update = text.branch(caller + 6);
    const auto zone = text.data_operand(update + 1);
    if (!caller || update != caller + 12 || !text.data_operand(caller + 1) || !zone ||
        !text.matches(update + 0x98b, "C2 04 00"))
        return "stock celestial thiscall and clock argument";
    const auto producer = text.find("A0 ?? ?? ?? ?? 83 EC 08 53 32 DB 84 C0 0F 84 ?? ?? ?? ?? A1 ?? ?? ?? ?? 8A 48 09 84 C9");
    const auto server_time = text.branch(producer + 0x39);
    const auto seconds = text.branch(server_time);
    const auto get_seconds = text.branch(seconds + 5, 0xe9);
    const auto get_milliseconds = text.branch(producer + 0x7c);
    if (!producer || !text.matches(server_time, "E8 ?? ?? ?? ?? 03 05 ?? ?? ?? ?? C3") ||
        !text.matches(seconds, "E8 ?? ?? ?? ?? E9") ||
        !text.matches(get_seconds, "A1 ?? ?? ?? ?? 8B 40 0C C3") ||
        !text.matches(get_milliseconds, "A1 ?? ?? ?? ?? 8B 40 10 C3"))
        return "authoritative seconds and fractional milliseconds";
    const auto timer = text.data_operand(get_seconds + 1);
    const auto offset = text.data_operand(server_time + 7);
    // Qualify the actual conversion, day period and shared output, not a
    // client timestamp or a per-build address table. All scans run once.
    const auto seconds_scale = text.data_operand(producer + 0xc2, sizeof(float));
    if (!timer || !offset || timer != text.data_operand(get_milliseconds + 1) ||
        !text.matches(producer + 0x81, "8B C8 8B C6 33 D2 BF 90 00 00 00") ||
        !text.matches(producer + 0x9e, "B9 60 09 00 00 F7 F1") ||
        !text.matches(producer + 0xda, "B9 28 00 00 00") ||
        !text.matches(producer + 0x10f, "B9 80 0D 00 00") ||
        !seconds_scale || word(seconds_scale) != 0x3c888889 ||
        text.data_operand(producer + 0xef, sizeof(float)) != seconds_scale ||
        text.branch(producer + 0x103) != get_milliseconds ||
        !text.matches(producer + 0x186, "B9 ?? ?? ?? ?? E8") ||
        word(producer + 0x187) != word(caller + 1))
        return "stock celestial clock conversion and publication";
    out = {caller + 6, update, timer, offset, zone, word(update + 13), 12, 16, producer};
    return nullptr;
}

const char *discover_zone_light_sets(ClientText text, const CelestialClockHooks &arc, ZoneLightSets &out) {
    out = {};
    // The arc routine's own test: the zone's record (+0x18), bit 0 a fixed light (it copies that light's way, no orbit).
    if (!arc.update || !arc.zone || !text.matches(arc.update + 0x2b, "8B 4E 18 D8 0D ?? ?? ?? ?? F6 01 01"))
        return "the arc routine's fixed-light test";
    // Each frame's update of a light set: its weather blender (+0x10) run, then the record the blender made (+0x20) set.
    const auto set = text.find("8B 4E 10 85 C9 74 05 E8 ?? ?? ?? ?? 8B 46 10 85 C0 74 14 8B 40 20 8B CE 50 E8");
    const auto thunk = set ? text.branch(set + 7) : 0;
    const auto blender = thunk ? text.branch(thunk, 0xe9) : 0;
    // The blender: the outgoing weather's first (+0x08), the time left (+0x14); the weight 1 and the hour's blend; then
    // the weight from the time left and the whole (+0x18) into +0x1C, and the outgoing weather's record (+0x20).
    if (!blender || !text.matches(blender, "83 EC 08 53 56 8B F1 57 8B 4E 08 85 C9 74 05 E8 ?? ?? ?? ?? 8B 46 14 8D 5E 14") ||
        !text.matches(blender + 0x52, "8B CE C7 46 1C 00 00 80 3F E8") ||
        !text.matches(blender + 0x60, "8B 4E 08 85 C9 74 ?? 8B 46 18 8B 13 89 44 24 10 2B C2 89 44 24 0C DB 44 24 0C DA 74 24 10 "
                                      "D9 5E 1C 8B 41 20"))
        return "the weather blender";
    // The hour's blend: the weather's two records around the hour (+0x24, +0x28), each a resource with its record at +0x30.
    const auto hour = text.branch(blender + 0x5b);
    if (!hour || !text.matches(hour + 0x255, "8B 7E 24 8B 5E 28 85 FF 0F 84 ?? ?? ?? ?? 85 DB 0F 84 ?? ?? ?? ?? 8B CE E8 ?? ?? ?? ?? "
                                             "3B FB 0F 84 ?? ?? ?? ?? 8D 43 30 8D 4F 30"))
        return "the weather's records around the hour";
    out.zone = arc.zone;
    // The zone's number, where the game reads it to treat two zones' sets apart (Walk of Echoes 182, Abyssea - La Theine
    // 132): the same zone object, its field's offset inside the object.
    if (const auto number = text.find("8B 15 ?? ?? ?? ?? 8B 82 ?? ?? 00 00 3D B6 00 00 00 74 ?? 3D 84 00 00 00");
        number && text.data_operand(number + 2) == arc.zone && word(number + 8) >= 0x20 && word(number + 8) < 0x1DC)
        out.number = word(number + 8);
    return nullptr;
}

ZoneLightKind zone_light_kind(uintptr_t object, uint32_t number) {
    ZoneLightKind k{};
    const auto at = [](uintptr_t p) { return uintptr_t(*reinterpret_cast<const uint32_t *>(p)); };
    const auto record = object ? at(object + 0x18) : 0;
    if (!record) return k;
    k.known = true;
    if (number) k.zone = *reinterpret_cast<const int32_t *>(object + number);
    // (In a blend the record in use is the two weathers' blended copy, its bit 0 the OR of theirs.)
    const bool now = *reinterpret_cast<const uint8_t *>(record) & 1;
    k.fixed = now ? 1.f : 0.f, k.from = k.to = now;
    const auto blender = at(object + 0x10), outgoing = blender ? at(blender + 0x08) : 0;
    if (!outgoing) return k;
    // Each weather's own kind: its first record around the hour (the blended copy's bit where it has none).
    const auto kind = [&](uintptr_t b) { const auto r = at(b + 0x24); return r ? (*reinterpret_cast<const uint8_t *>(r + 0x30) & 1) != 0 : now; };
    const float w = *reinterpret_cast<const float *>(blender + 0x1c);
    k.blending = true, k.from = kind(outgoing), k.to = kind(blender);
    k.weight = w >= 0.f ? (w <= 1.f ? w : 1.f) : 0.f;   // (also a NaN: the outgoing one whole)
    k.fixed = float(k.from) + (float(k.to) - float(k.from)) * k.weight;
    return k;
}

const char *discover_effect_day(ClientText text, const CelestialClockHooks &arc, uintptr_t &share) {
    share = 0;
    // The producer's two writes of it: the timer's share (x 1/86400) and the clock's (x 1/5184000), to one float ...
    const auto p = arc.producer;
    if (!p || !text.matches(p + 0x163, "D8 0D ?? ?? ?? ?? D9 1D") || !text.matches(p + 0x1e2, "D8 0D ?? ?? ?? ?? D9 1D"))
        return "the clock producer's share of the day";
    const auto timer_scale = text.data_operand(p + 0x165, sizeof(float)), clock_scale = text.data_operand(p + 0x1e4, sizeof(float));
    const auto found = text.data_operand(p + 0x16b, sizeof(float));
    if (!timer_scale || word(timer_scale) != 0x37422e45 || !clock_scale || word(clock_scale) != 0x344f204a || !found ||
        text.data_operand(p + 0x1ea, sizeof(float)) != found)
        return "the clock producer's share of the day";
    // ... which the effect programs' own reader loads (FLD [share]; RET).
    char pattern[32];
    std::snprintf(pattern, sizeof pattern, "D9 05 %02X %02X %02X %02X C3", unsigned(found & 255), unsigned(found >> 8 & 255),
        unsigned(found >> 16 & 255), unsigned(found >> 24 & 255));
    if (!text.find(pattern))
        return "the effects' reader of the share of the day";
    share = found;
    return nullptr;
}

const char *discover_zone_clock_reader(ClientText text, const CelestialClockHooks &arc, ZoneClockReader &out) {
    // The whole routine, both branches to its clock answer: the camera's flag, then the zone's fixed time, else the clock.
    const auto entry = text.find("A1 ?? ?? ?? ?? 8A 48 09 84 C9 74 19 8B 0D ?? ?? ?? ?? 8B 89 ?? ?? ?? ?? 85 C9 7C 09 "
                                 "8B 44 24 04 89 08 C2 04 00 8B 44 24 04 8B 15 ?? ?? ?? ?? 89 10 C2 04 00");
    if (!entry)
        return "the time-of-day reader";
    // The same zone, fixed-time field and clock as the arc call (its push: the A1 just before the call).
    const auto camera = text.data_operand(entry + 1), clock = text.data_operand(entry + 43);
    if (!camera || !arc.call || text.data_operand(entry + 14) != arc.zone || word(entry + 20) != arc.fixed || !clock ||
        clock != text.data_operand(arc.call - 5))
        return "the time-of-day reader's zone and clock";
    out = {entry, camera, arc.zone, clock, arc.fixed};
    return nullptr;
}

const char *discover_player_presence(ClientText text, PlayerPresence &out) {
    // The adjacent control-actor predicates compare this against the user
    // control handle and the event control handle, in that order.
    const auto user = text.find("56 8B F1 B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 33 C9 3B C6 0F 94 C1 8A C1 5E C3 90 90 90 90 90 90 90 90 56 8B F1 B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 33 C9 3B C6 0F 94 C1 8A C1 5E C3");
    const auto resolve = text.branch(user + 8);
    const auto handle = text.data_operand(user + 4, 12);
    const auto event_handle = text.data_operand(user + 36, 12);
    if (!user || !handle || !event_handle || handle == event_handle || !resolve || resolve != text.branch(user + 40) ||
        !text.matches(resolve, "83 EC 0C 56 8B F1 8B 46 ?? 8B 04 85 ?? ?? ?? ?? 85 C0 74 ?? 8B 88 ?? ?? ?? ?? C1 E9 ?? F6 C1 01 74 ?? 8B 50 ?? 8B 4E ?? 3B D1 75 ?? 8B 80 ?? 00 00 00 5E 83 C4 0C C3") ||
        !text.matches(resolve + 0x61, "42 81 FA ?? ?? ?? ?? 7C ?? 8D 4C 24 04"))
        return "user control handle and entity-table reader";

    const auto limit = word(resolve + 0x64);
    const auto entries = text.data_operand(resolve + 12, size_t(limit) * sizeof(uint32_t));
    if (!entries || !limit || word(resolve + 0x3c) != entries)
        return "user control entity table extent";
    const auto byte = [](uintptr_t p) { return *reinterpret_cast<const uint8_t *>(p); };
    out = {handle, event_handle, entries, limit, byte(resolve + 8), byte(resolve + 39), byte(resolve + 36),
        byte(resolve + 46), word(resolve + 22), 1u << byte(resolve + 28)};
    return nullptr;
}

const char *discover_entity_ranges(ClientText text, EntityRanges &out) {
    // "Is an NPC-like entity" (index < first, or end <= index < limit), then the one "is a player" predicate
    // (first <= index < end) with the same two bounds; a second, similar predicate tests the pet range instead.
    const auto other = text.find("8B 44 24 04 3D ?? ?? ?? ?? 73 03 B0 01 C3 3D ?? ?? ?? ?? 72 0A 3D ?? ?? ?? ?? 73 03 B0 01 C3 32 C0 C3");
    if (!other) return "entity index predicate (NPC-like entities)";
    const EntityRanges ranges{word(other + 5), word(other + 15), word(other + 22)};
    if (!(ranges.players && ranges.players < ranges.players_end && ranges.players_end < ranges.dynamic_end))
        return "entity index ranges out of order";
    char pattern[96];
    const auto hex = [](uint32_t v, char *at) { std::snprintf(at, 13, "%02X %02X %02X %02X", v & 255, v >> 8 & 255, v >> 16 & 255, v >> 24); };
    char first[13], end[13];
    hex(ranges.players, first); hex(ranges.players_end, end);
    std::snprintf(pattern, sizeof pattern, "8B 44 24 04 3D %s 72 0A 3D %s 73 03 B0 01 C3 32 C0 C3", first, end);
    if (!text.find(pattern)) return "entity index predicate (players) disagrees";
    out = ranges;
    return nullptr;
}

bool discover_world_position_slot(ClientText text, uint32_t &slot) {
    // The stock actor-light path calls this getter, then passes its pointer
    // return as position. Read the slot operand, not a build/address table.
    const auto call = text.find("FF 92 ?? ?? ?? ?? 50 A1 ?? ?? ?? ?? 83 C0 34 8D 4C 24 54 50");
    if (!call)
        return false;
    slot = word(call + 2);
    return true;
}

bool discover_actor_server_hide(ClientText text, ActorServerHide &out) {
    const auto hide = text.find("56 8B F1 F6 86 ?? ?? ?? ?? 02 75 ?? 8B 06 FF 50 48 8B CE E8 ?? ?? ?? ?? 8B CE E8 ?? ?? ?? ?? 8A 86 ?? ?? ?? ?? 0C 02 88 86 ?? ?? ?? ?? 5E C3");
    if (!hide || word(hide + 5) != word(hide + 0x21) || word(hide + 5) != word(hide + 0x29))
        return false;
    out = {word(hide + 5), 2};
    return true;
}

bool discover_wind_caster_layout(ClientText text, const CutoutCasterLayout &cutout, WindCasterLayout &out) {
    const auto update = text.find("51 56 8B 74 24 0C 57 8B F9 66 83 BE ?? ?? ?? ?? 00 75 ?? 66 C7 86 ?? ?? ?? ?? 01 00 E8 ?? ?? ?? ?? 99 B9 2C 01 00 00 F7 F9");
    const auto a = text.find("8B 43 ?? 85 C0 74 08 56 8B CD E8 ?? ?? ?? ?? 8B 43 44 8B 7B 60 85 C0");
    const auto b = text.find("8B 4C 24 54 8B 41 ?? 85 C0 74 0C 56 8B CF E8 ?? ?? ?? ?? 8B 4C 24 54 8B 51 44 8B 41 60");
    if (!update || !a || !b || text.branch(a + 10) != update || text.branch(b + 14) != update ||
        !text.matches(update + 0xa4, "D9 96 ?? ?? ?? ?? DF E0 F6 C4 05 7A 08 DD D8 D9 05 ?? ?? ?? ?? D9 9E ?? ?? ?? ??") ||
        !text.matches(update + 0x11b, "5F 5E 59 C2 04 00 D9 9E ?? ?? ?? ?? 5F 5E 59 C2 04 00"))
        return false;
    const auto initialized = word(update + 12);
    const auto asset_wind = *reinterpret_cast<const uint8_t *>(a + 2);
    const auto timer = word(update + 0x5d), curve = word(update + 0x63);
    if (initialized != word(update + 22) || asset_wind != *reinterpret_cast<const uint8_t *>(b + 6) ||
        word(update + 0xa6) != cutout.placement_phase || word(update + 0xbb) != cutout.placement_phase ||
        !text.matches(update + 0x5b, "8B 8E ?? ?? ?? ?? 8B 86 ?? ?? ?? ?? 89 4C 24 10 D9 44 24 10") ||
        !text.matches(update + 0x10f, "89 8E ?? ?? ?? ?? 89 96 ?? ?? ?? ??") ||
        timer + 4 != cutout.placement_phase || curve != timer + 8 ||
        word(update + 0x111) != curve || word(update + 0x117) != timer || word(update + 0x123) != timer)
        return false;
    const auto seed_call = update + 28;
    out = {update, {a + 10, b + 14}, seed_call, text.branch(seed_call), initialized, asset_wind, timer};
    return true;
}

const char *discover_transport_caster(ClientText text, const WorldCasterLayout &world, TransportCasterLayout &out) {
    const auto constructor = text.find("8B 44 24 04 83 EC 08 56 57 50 8B F9 E8 ?? ?? ?? ?? C7 07 ?? ?? ?? ?? A1 ?? ?? ?? ?? 85 C0 BE FF 03 00 00");
    const auto table = text.data_operand(constructor + 0x13, 0x28c);
    if (!constructor || !table)
        return "transport actor class";
    const auto draw = word(table + 0x288);
    const auto position = word(table + 0x1bc);
    const auto angles = word(table + 0x1c0);
    if (!text.matches(position, "8D 81 ?? ?? ?? ?? C3") || !text.matches(angles, "8D 81 ?? ?? ?? ?? C3") ||
        !text.matches(draw, "51 53 55 56 8B F1 8B 06 FF 90 BC 01 00 00 8B 16 8B CE 89 44 24 0C FF 92 C0 01 00 00 8B D8 8B 86 ?? ?? ?? ?? 85 C0 0F 84 ?? ?? ?? ?? 8D AE ?? ?? ?? ??") ||
        !text.matches(draw + 0x44, "8D BE ?? ?? ?? ?? 8B 48 ?? 66 C7 86 ?? ?? ?? ?? 00 00 89 8E ?? ?? ?? ?? 8B CF E8 ?? ?? ?? ?? 8B 53 08 8B CF 52 E8 ?? ?? ?? ?? 8B 43 04 8B CF 50 E8 ?? ?? ?? ?? 8B 0B 51 8B CF E8 ?? ?? ?? ?? 8B 54 24 10 8B CF 52 E8"))
        return "transport placement and current pose inputs";

    const auto placement = word(draw + 0x2e);
    const auto matrix = word(draw + 0x46);
    const auto render = text.branch(draw + 0xa8);
    if (!render || !text.matches(render, "81 EC EC 00 00 00 53 55 56 8B B4 24 FC 00 00 00 57 8B D9 8B 6E ?? 85 ED") ||
        !text.matches(render + 0x525, "83 C6 ?? C7 83 ?? ?? ?? ?? 00 00 00 00 8B 0D ?? ?? ?? ?? 56 68 00 01 00 00 E8") ||
        !text.matches(render + 0x6ad, "A1 ?? ?? ?? ?? 8B 55 ?? 52 8B 56 ?? 8B 40 0C 52 6A 00 50 8B 08 FF 91 4C 01 00 00 8B 46 ?? 8B 4D ?? 50 6A 00 51") ||
        word(draw + 0x58) != placement + world.placement_lod || matrix != placement + world.placement_world ||
        *reinterpret_cast<const uint8_t *>(render + 0x15) != world.placement_lod ||
        *reinterpret_cast<const uint8_t *>(render + 0x527) != world.placement_world ||
        *reinterpret_cast<const uint8_t *>(render + 0x6b4) != world.asset_stride ||
        *reinterpret_cast<const uint8_t *>(render + 0x6b8) + 4 != world.mesh_buffer ||
        *reinterpret_cast<const uint8_t *>(render + 0x6ca) + 4 != world.mesh_triangles ||
        *reinterpret_cast<const uint8_t *>(render + 0x6cd) != world.asset_topology)
        return "transport rigid scenery draw inputs";

    const auto identity = text.branch(draw + 0x5e), z = text.branch(draw + 0x69),
        y = text.branch(draw + 0x74), x = text.branch(draw + 0x7e), translate = text.branch(draw + 0x8a);
    if (!text.matches(identity, "33 C0 89 41 04 89 41 08 89 41 0C") ||
        !text.matches(z + 0x1a, "D9 54 24 00 D9 C1 8D 44 24 00 8B CA D9 5C 24 04") ||
        !text.matches(y + 0x1a, "D9 54 24 00 D9 C1 D9 E0 D9 5C 24 08") ||
        !text.matches(x + 0x1a, "D9 54 24 14 D9 C1 8D 44 24 00 8B CA D9 5C 24 18") ||
        !text.matches(translate, "8B 44 24 04 8B 10 89 51 30 8B 50 04 89 51 34 8B 40 08 89 41 38 C2 04 00"))
        return "transport stock matrix operations";

    const auto destroy = text.find("56 E8 ?? ?? ?? ?? 85 C0 74 ?? 8B 74 24 08 3B C6 74 ?? 8B C8 E8 ?? ?? ?? ?? 85 C0 75 ?? 5E C3 8B 76 70");
    const auto head = text.branch(destroy + 1), next = text.branch(destroy + 0x14);
    const auto list = text.data_operand(head + 3);
    if (!destroy || !list ||
        !text.matches(head, "56 8B 35 ?? ?? ?? ?? 85 F6 74 ?? 68 ?? ?? ?? ?? 8B CE E8 ?? ?? ?? ?? 84 C0 74 ?? 8B 76 ?? 85 F6 75") ||
        !text.matches(next, "56 8B 71 ?? 85 F6 74 ?? 68 ?? ?? ?? ?? 8B CE E8 ?? ?? ?? ?? 84 C0 74 ?? 8B 76 ?? 85 F6 75") ||
        *reinterpret_cast<const uint8_t *>(head + 0x1d) != *reinterpret_cast<const uint8_t *>(next + 3) ||
        *reinterpret_cast<const uint8_t *>(next + 0x1a) != *reinterpret_cast<const uint8_t *>(next + 3))
        return "transport actor roster";
    ActorServerHide hide{};
    if (!discover_actor_server_hide(text, hide))
        return "actor server hide flag";

    out = {draw, position, angles, identity, z, y, x, translate, list, word(draw + 0x20),
        *reinterpret_cast<const uint8_t *>(draw + 0x4c), word(position + 2), word(angles + 2), matrix,
        *reinterpret_cast<const uint8_t *>(next + 3), hide.offset, hide.bit};
    return nullptr;
}

const char *discover_world_caster_layout(ClientText text, const EnvironmentHooks &environment, WorldCasterLayout &out) {
    const auto pools = environment.projection_call + 0x1bc;
    const auto pool_test = pools + 0x4d;
    const auto walk = pools + 0x2e6;
    const auto next = walk + 0x94;
    const auto next_pool = pools + 0x47b;
    if (!text.matches(pools, "8B 85 ?? ?? ?? ?? 8D 8D ?? ?? ?? ?? 83 C4 08 89 9D ?? ?? ?? ?? 89 9D") ||
        !text.matches(pool_test, "8B F1 83 CF FF 89 BD ?? ?? ?? ?? 8B 46 ?? 3B C3 89 44 24 28 0F 84") ||
        !text.matches(walk, "8B 44 24 18 89 5C 24 14 8B 48 ?? 8B 70 ?? 3B CB 0F 8E ?? ?? ?? ?? 80 7E ?? 01") ||
        !text.matches(next, "8B 4C 24 18 8B 44 24 14 40 81 C6 ?? ?? ?? ?? 8B 51 ??") ||
        !text.matches(next_pool, "8B 74 24 18 8B 44 24 24 83 C6 ?? 48 89 74 24 18 89 44 24 24 0F 85"))
        return "zone placement pool traversal";

    const auto instance = text.branch(walk + 0x8f);
    const auto lod = instance + 0x1d4;
    const auto transform = instance + 0xea2;
    if (!text.matches(instance, "8B 44 24 0C 81 EC C4 01 00 00 85 C0 53 55 56 57 8B E9 0F 84") ||
        !text.matches(lod, "8B 59 ?? EB 03 8B 59 ?? 85 DB 89 5C 24 14") ||
        !text.matches(transform, "8D 43 ?? 50 51 E8 ?? ?? ?? ?? 81 C3"))
        return "scenery instance high LOD and world transform";

    const auto groups = instance + 0x10c3;
    const auto alpha = instance + 0x1014;
    const auto blend = instance + 0x112c;
    const auto draw = instance + 0x13bc;
    const auto step = instance + 0x140b;
    if (!text.matches(alpha, "0F BF 86 ?? ?? ?? ?? 39 85 ?? ?? ?? ?? 0F 84 ?? ?? ?? ?? 89 85 ?? ?? ?? ?? 83 E8 00 74 ?? 48 74 ?? 48 75 ??") ||
        !text.matches(alpha + 0x56, "6A 01 EB 02 6A 00 8B 15 ?? ?? ?? ?? 6A 0F 8B 42 0C 50 8B 08 FF 91 C8 00 00 00") ||
        !text.matches(groups, "8B 43 ?? 8B 7B ?? 85 C0 89 7C 24 28 C7 44 24 18 00 00 00 00 0F 8E ?? ?? ?? ?? 8B 07 8B 77 04") ||
        !text.matches(blend, "66 83 7E ?? 00 8B 40 0C 8B 08 74 ?? 6A 01 6A 1B") ||
        !text.matches(draw, "8B 4E ?? 85 C9 74 ?? A1 ?? ?? ?? ?? 8B 7B ?? 57 51 8B 40 0C 6A 00 50 8B 10 FF 92 4C 01 00 00 8B 46 ?? 8B 4B ?? 50 6A 00 51") ||
        !text.matches(step, "8B 44 24 14 8B 0F 40 81 C6 ?? ?? ?? ?? 3B C1 89 44 24 14 0F 8C ?? ?? ?? ?? 8B 44 24 18 8B 4B ?? 40 83 C7 ??"))
        return "opaque scenery mesh grouping and D3D stream layout";

    const auto byte = [](uintptr_t p) { return *reinterpret_cast<const uint8_t *>(p); };
    const auto pool = word(pools + 8);
    const auto count = byte(walk + 10);
    if (count != byte(next + 17) || byte(groups + 2) != byte(step + 31))
        return "inconsistent scenery pool or group count";

    const auto area = instance + 0xa3d;
    const auto area_state = text.matches(area, "8B 85 ?? ?? ?? ?? 8B 8E ?? ?? ?? ?? 3B C1 0F 84 ?? ?? ?? ?? 85 C9 89 8D ?? ?? ?? ?? 0F 84") &&
        word(area + 2) == word(area + 24) ? word(area + 2) : 0;
    out = {pool + int8_t(byte(pool_test + 13)), pool + int8_t(count), pool + int8_t(byte(walk + 13)),
        byte(next_pool + 10), word(next + 11), byte(walk + 24), byte(lod + 7), byte(transform + 2), word(alpha + 3),
        byte(groups + 2), byte(groups + 5), byte(step + 35), byte(draw + 36), byte(draw + 14),
        word(step + 9), byte(blend + 3), byte(draw + 2), byte(draw + 33), area_state};

    const auto fixed_call = next_pool - 0x16;
    if (text.matches(fixed_call, "8B 44 24 18 39 58 ?? 74 ?? 8B C8 8D 41 ?? 8B CD 50 E8")) {
        const auto records = text.branch(fixed_call + 17) + 0x99;
        if (text.matches(records, "8B 6C 24 18 89 7C 24 18 8B 45 ?? 8B 5D ?? 3B C7 7E ?? 81 C3 ?? ?? ?? ?? 8A 03 33 F6 84 C0 76 ?? 8D 7B ?? 8B 17 8B 45 ?? 8B 4C 24 10 52 50 E8") &&
            text.matches(records + 0x33, "33 C9 46 8A 0B 83 C7 04 3B F1 7C ?? 8B 44 24 18 8B 4D ?? 40 81 C3 ?? ?? ?? ?? 3B C1 89 44 24 18 7C") &&
            pool + int8_t(byte(fixed_call + 13)) == out.pool_mode &&
            pool + byte(fixed_call + 6) == out.pool_mode + byte(records + 13) &&
            byte(records + 10) == byte(records + 0x45)) {
            const auto fixed = text.branch(records + 0x2e);
            const auto fixed_world = fixed + 0x27d;
            const auto fixed_draw = fixed + 0x69d;
            const auto fixed_bind = fixed_draw - 0x1a;
            const auto fixed_blend = fixed + 0x633;
            if (text.matches(fixed, "83 EC 18 53 55 8B 6C 24 28 56 57 8B F1 8B 45 ?? 85 C0 89 44 24 10") &&
                text.matches(fixed_world, "8B 15 ?? ?? ?? ?? 66 39 BD ?? ?? ?? ?? 8B 42 0C 8B 08 75 ?? 57 EB ?? 6A 01 6A 0F 50 FF 91 C8 00 00 00 8B 0D ?? ?? ?? ?? 83 C5 ?? 55 68 00 01 00 00 E8") &&
                text.matches(fixed_world + 0x36, "8B 44 24 10 8B 58 ?? 3B DF 89 5C 24 2C 0F 84 ?? ?? ?? ?? 8B 48 ?? 89 7C 24 24 3B CF 0F 8E ?? ?? ?? ?? EB ?? 33 FF 8B 0B 8B 43 04 3B CF 89 7C 24 1C 0F 8E ?? ?? ?? ?? 8D 68 ??") &&
                text.matches(fixed_bind, "8B 15 ?? ?? ?? ?? 8B 7C 24 10 8B 42 0C 8B 57 ?? 52 50 8B 08 FF 91 30 01 00 00") &&
                text.matches(fixed_blend, "0F BF 55 ?? 8B 08 52 6A 1B 50 FF 91 C8 00 00 00") &&
                text.matches(fixed_draw, "A1 ?? ?? ?? ?? 8B 57 ?? 52 8B 55 ?? 8B 40 0C 52 6A 00 50 8B 08 FF 91 4C 01 00 00 8B 45 ?? 8B 4F ?? 50 6A 00 51 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B 44 24 1C 8B 0B 40 81 C5 ?? ?? ?? ?? 3B C1 89 44 24 1C 89 6C 24 20 0F 8C ?? ?? ?? ?? 8B 54 24 10 8B 44 24 24 40 83 C3 ??") &&
                text.branch(fixed_world + 0x31) == environment.set_transform &&
                byte(fixed + 15) == out.placement_lod && word(fixed_world + 9) == out.placement_alpha_mode &&
                byte(fixed_world + 0x2a) == out.placement_world &&
                byte(fixed_world + 0x3c) == out.asset_groups && byte(fixed_world + 0x4b) == out.asset_group_count &&
                byte(fixed_draw + 7) == out.asset_stride && byte(fixed_draw + 0x20) == out.asset_topology &&
                word(fixed_draw + 0x39) == out.mesh_step && byte(fixed_draw + 0x58) == out.group_step) {
                // The fixed draw advances the part base by four bytes before binding.
                const auto part_bias = byte(fixed_world + 0x6f);
                const auto count_offset = word(records + 0x14);
                const auto list_offset = count_offset + int8_t(byte(records + 0x22));
                const auto record_step = word(records + 0x49);
                if (part_bias + byte(fixed_draw + 11) == out.mesh_buffer &&
                    part_bias + byte(fixed_draw + 0x1d) == out.mesh_triangles &&
                    part_bias + byte(fixed_blend + 3) == out.mesh_blend &&
                    list_offset < count_offset && count_offset < record_step) {
                    out.fixed = {byte(records + 13), byte(records + 10), record_step,
                        list_offset, count_offset, byte(fixed_bind + 15)};
                    out.fixed.call = records + 0x2e; out.fixed.routine = fixed;
                }
            }
        }
    }

    // Split-stream scenery selects one loaded pose buffer and a shared
    // normal/color/UV stream. Verify the declaration used by that draw path.
    const auto split = instance + 0x1328;
    const auto fixed_input = instance + 0x478;
    const auto texture = instance + 0x12ea;
    const auto clip_box = instance + 0x107;
    const auto create_decl = text.find("A1 ?? ?? ?? ?? 56 8B F1 6A 00 8B 40 0C 8D 96 ?? ?? ?? ?? 8B 08 52 6A 00 68 ?? ?? ?? ?? 50 FF 91 2C 01 00 00");
    constexpr DWORD layout[]{0x20000000, 0x40020000, 0x20000001, 0x40020003, 0x40040005, 0x40010007, 0xffffffff};
    const auto decl = text.data_operand(create_decl + 25, sizeof layout);
    if (create_decl && decl && !std::memcmp(reinterpret_cast<const void *>(decl), layout, sizeof layout) &&
        text.matches(fixed_input, "8B 15 ?? ?? ?? ?? 8B 42 0C 8B 95 ?? ?? ?? ?? 52 50 8B 08 FF 91 30 01 00 00") &&
        word(fixed_input + 11) == word(create_decl + 15) &&
        text.matches(clip_box, "8B 84 24 DC 01 00 00 8D 8D ?? ?? ?? ?? 05 ?? ?? ?? ?? 50 51 EB ??") &&
        text.matches(split, "83 7B ?? 02 0F 85 ?? ?? ?? ?? 8B 94 24 ?? ?? ?? ?? D9 43 ?? D8 8A ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B 4C 86 ?? 85 C9 0F 84 ?? ?? ?? ?? A1 ?? ?? ?? ?? 6A 0C 51 6A 00 8B 40 0C 50 8B 10 FF 92 4C 01 00 00 A1 ?? ?? ?? ?? 8B 96 ?? ?? ?? ?? 6A 18 52 8B 40 0C 6A 01 50 8B 08 FF 91 4C 01 00 00 A1 ?? ?? ?? ?? 8B 96 ?? ?? ?? ?? 6A 00 52 8B 40 0C 50 8B 08 FF 91 54 01 00 00") &&
        text.matches(instance + 0x11f2, "8B 46 ?? 0F 84 ?? ?? ?? ?? 85 C0") &&
        text.matches(texture, "85 C0 74 ?? 8B 48 ?? 85 C9 74 ?? 8B C1 EB ?? 8B 40 ?? 8B 0D") &&
        text.matches(environment.projection_call - 0x770, "8B 15 ?? ?? ?? ?? 6A 05 6A 19 8B 42 0C 50 8B 08 FF 91 C8 00 00 00 8B 15 ?? ?? ?? ?? 6A 60 6A 18") &&
        text.matches(environment.projection_call - 0x5f4, "8B 15 ?? ?? ?? ?? 6A 06 6A 04 53 8B 42 0C 50 8B 08 FF 91 FC 00 00 00 8B 15 ?? ?? ?? ?? 6A 02 6A 05 53 8B 42 0C 50 8B 08 FF 91 FC 00 00 00 8B 15 ?? ?? ?? ?? 57 6A 06 53")) {
        out.cutout = {byte(split + 2), byte(split + 0x13), word(split + 0x16), word(clip_box + 14), byte(split + 0x22),
            word(split + 0x48), word(split + 0x64), byte(instance + 0x11f4), byte(texture + 6), byte(texture + 0x11)};
    }

    const auto packed = instance + 0x12b5;
    const auto mode = instance + 0x4fc;
    const auto decl_init = text.find("C7 44 24 34 00 00 00 20 C7 44 24 38 00 00 02 40 C7 44 24 3C 03 00 02 40 C7 44 24 40 05 00 04 40 C7 44 24 44 07 00 01 40 C7 44 24 48 0F 00 02 40 C7 44 24 4C FF FF FF FF");
    if (!out.cutout.asset_kind || !decl_init ||
        !text.matches(mode, "83 BD ?? ?? ?? ?? 01 0F 85 ?? ?? ?? ??") ||
        !text.matches(packed, "8B 15 ?? ?? ?? ?? 6A 30 8B 42 0C 8B 96 ?? ?? ?? ?? 52 6A 00 8B 08 50 FF 91 4C 01 00 00 8B 46 ?? 8B 0D ?? ?? ?? ?? 50 6A 00 6A 04 E8") ||
        !text.matches(instance + 0x11f2, "8B 46 ?? 0F 84 ?? ?? ?? ?? 85 C0 74 ?? 8B 48 ?? 85 C9 75 ?? 8B 48 ??") ||
        byte(instance + 0x11f4) != out.cutout.mesh_texture ||
        byte(instance + 0x1201) != out.cutout.texture_primary || byte(instance + 0x1208) != out.cutout.texture_alternate)
        return nullptr;
    const auto init = decl_init - 0xa;
    const auto bind = instance + 0x9aa;
    if (!text.matches(bind, "8B 94 B5 ?? ?? ?? ?? 52 50 8B 08 FF 91 30 01 00 00") ||
        !text.matches(init + 0x1bc, "89 86 ?? ?? ?? ?? 8B 86 ?? ?? ?? ?? 89 8E ?? ?? ?? ??") ||
        word(bind + 3) != word(init + 0x1be))
        return nullptr;

    // The five lighting variants all use the stored position, color and UV.
    // The original pixel shader's alpha needs only vertex and texture zero.
    const auto line = [&](uintptr_t table, unsigned index) -> std::string_view {
        const auto address = word(table + 4 * index);
        const auto in = [&](uintptr_t start, size_t size) {
            return address >= start && size >= 64 && address - start <= size - 64;
        };
        if (!in(text.data_start, text.data_size) && !in(text.rdata_start, text.rdata_size))
            return {};
        const auto *begin = reinterpret_cast<const char *>(address);
        const auto *end = static_cast<const char *>(std::memchr(begin, 0, 64));
        return end ? std::string_view(begin, end - begin) : std::string_view{};
    };
    constexpr unsigned offsets[]{0xcf, 0x100, 0x131, 0x162, 0x193};
    constexpr unsigned counts[]{19, 33, 37, 41, 45};
    for (unsigned variant = 0; variant < 5; ++variant) {
        const auto table = text.data_operand(init + offsets[variant], 4 * counts[variant]);
        if (!table || line(table, 0) != "vs.1.1" || line(table, 1) != "  m4x4 r1, v0, c0" ||
            line(table, 2) != "  mov oPos, r1" || line(table, 14) != "  mov oD0, v5" ||
            line(table, 15) != "  mov oT0.xy, v7.xy")
            return nullptr;
        for (unsigned i = 3; i < counts[variant]; ++i) {
            const auto row = line(table, i);
            if (row.empty() || row.find("oPos") != row.npos ||
                (i != 14 && row.find("oD0") != row.npos) ||
                (i != 15 && row.find("oT0") != row.npos))
                return nullptr;
        }
    }
    constexpr const char *pixel[]{"ps.1.1", "tex   t0", "tex   t1", "texcoord t2", "texcoord t3",
        "dp3_sat r1, t1_bx2, v1_bx2", "mad r1, r1, t2, t3", "mul_x2 r0, r1, t0", "mul_x4 r0.a, v0.a, t0.a"};
    constexpr auto pixel_lines = sizeof pixel / sizeof pixel[0];
    const auto pixel_table = text.data_operand(init + 0x1eb, 4 * pixel_lines);
    if (!pixel_table)
        return nullptr;
    for (unsigned i = 0; i < pixel_lines; ++i)
        if (line(pixel_table, i) != pixel[i])
            return nullptr;
    out.cutout.packed_mode = word(mode + 2);
    out.cutout.packed_vertices = word(packed + 13);
    out.cutout.packed_triangles = byte(packed + 31);
    out.cutout.packed_stride = byte(packed + 7);
    return nullptr;
}

const char *discover_actor_hooks(ClientText text, ActorHooks &out) {
    ActorHooks hooks{};
    const auto update = text.find("81 EC 2C 01 00 00 53 55 56 8B F1 57 33 FF 8B 46 70 89 7C 24 14");
    hooks.model = text.find("83 EC 7C 8B 84 24 8C 00 00 00 53 55 56 8B E9 57 8D 4C 24 3C");
    hooks.draw[0] = text.find("8D 8E 74 06 00 00 E8 ?? ?? ?? ?? EB 38 8B 54 24 20 8D 44 24 24 52") + 6;
    hooks.draw[1] = text.find("8D 8E 74 06 00 00 E8 ?? ?? ?? ?? FF 05 ?? ?? ?? ?? 8B CE C6 86 B0 00 00 00 00") + 6;
    // (Our replacement takes its seven stack arguments off as the game's does: its first return is `add esp,7Ch; ret 1Ch`.)
    if (!update || !hooks.model || hooks.draw[0] != update + 0xfe1 || hooks.draw[1] != update + 0x1015 ||
        text.branch(hooks.draw[0]) != hooks.model || text.branch(hooks.draw[1]) != hooks.model ||
        !text.matches(hooks.model + 0xdc, "5E 5D 5B 83 C4 7C C2 1C 00"))
        return "player model draw calls and embedded model field";

    hooks.destructor = text.find("56 8B F1 57 C7 06 ?? ?? ?? ?? 8B 86 64 07 00 00 85 C0 74 29");
    hooks.destroy[0] = text.find("E8 ?? ?? ?? ?? F6 44 24 08 01 74 09 56 E8 ?? ?? ?? ?? 83 C4 04 8B C6 5E C2 04 00 90 90 53 55 56 57 8B F1");
    hooks.destroy[1] = text.find("C7 01 ?? ?? ?? ?? E9 ?? ?? ?? ?? 90 90 90 90 90 8B D1 57 B9 08 00 00 00 33 C0") + 6;
    hooks.destroy[2] = text.find("8D 8E 0C 0A 00 00 C7 06 ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B CE 5E E9 ?? ?? ?? ??") + 20;
    if (!hooks.destructor || text.branch(hooks.destroy[0]) != hooks.destructor ||
        text.branch(hooks.destroy[1], 0xe9) != hooks.destructor || text.branch(hooks.destroy[2], 0xe9) != hooks.destructor)
        return "common actor destructor call and two tail jumps";
    out = hooks;
    return nullptr;
}

static uintptr_t data(ClientText text, const char *pattern, size_t offset, size_t length = sizeof(uint32_t)) {
    return text.data_operand(text.find(pattern) + offset, length);
}

// The body draw (0x10022xxx in the local client) and the draw-step helper (0x100D6D40) that hands it the maps. Every
// offset is read from the instructions, and each is accepted only when the two routines agree: the helper stores the
// actor's maps into the very globals the draw reads, the flag word is the one the helper tests and sets, and the
// reflection switch is read through the device global the rest of the actor draw uses. The recipe words the draw
// tests (+0x10 word 3's high half, +0x26 word 9, +0x2A word 10 from the material command) are literal in the patterns,
// so a client whose recipe layout differs finds nothing.
static bool discover_reflection_layout(ClientText text, uintptr_t device, ActorRender::Reflection &out) {
    const auto toggle = text.find("8B 15 ?? ?? ?? ?? 8B 74 24 34 8B 4C 24 28 8B 5F 36 8A 82 ?? ?? ?? ?? C6 44 24 12 00 88 44 24 13");
    const auto own = text.find("66 39 73 10 0F 84 ?? ?? ?? ?? A1 ?? ?? ?? ?? 3B C6 0F 84 ?? ?? ?? ?? 39 30 0F 84 ?? ?? ?? ?? "
                               "80 7C 24 13 01 0F 85 ?? ?? ?? ?? D9 43 26 D8 0D");
    const auto sky = text.find("D9 43 2A DC 1D ?? ?? ?? ?? DF E0 F6 C4 44 0F 8B ?? ?? ?? ?? 80 7C 24 13 01 0F 85 ?? ?? ?? ?? D9 43 26 D8 0D");
    // The binds also occur in the client's second recipe walk (0x1002Exxx): each is taken as the single one within its
    // own check's branch (the next 0x300 bytes of the same routine).
    const auto after = [&](uintptr_t from, const char *pattern) -> uintptr_t {
        return from && text.contains(from, 0x300) ? game::find_unique(from, 0x300, pattern) : 0;
    };
    const auto own_bind = after(own, "A1 ?? ?? ?? ?? 89 35 ?? ?? ?? ?? 3B C6 0F 84 ?? ?? ?? ?? 8B 00 3B C6 0F 84 ?? ?? ?? ?? 8B 40 ?? 3B C6 "
                                     "0F 84 ?? ?? ?? ?? A3 ?? ?? ?? ?? 8B 48 40 3B CE 74 04 8B C1 EB 03 8B 40 44");
    const auto sky_bind = after(sky, "A1 ?? ?? ?? ?? A3 ?? ?? ?? ?? 8B 48 40 3B CE 74 04 8B C1 EB 03 8B 40 44");
    const auto helper = text.find("89 86 ?? ?? ?? ?? 8B 86 ?? ?? ?? ?? 0D ?? ?? ?? ?? 89 86 ?? ?? ?? ?? "
                                  "8B 96 ?? ?? ?? ?? 53 89 15 ?? ?? ?? ?? 8A 86 ?? ?? ?? ?? BB ?? ?? ?? ?? 84 C3 75 ?? 8B 06 68 65 76 65 76 "
                                  "8D 4C 24 0C 6A 0A 51 8B CE FF 90 ?? ?? ?? ?? 8B 00 89 86 ?? ?? ?? ?? 8B 86 ?? ?? ?? ?? 0B C3 "
                                  "89 86 ?? ?? ?? ?? 8B 86 ?? ?? ?? ?? BB ?? ?? ?? ?? A3 ?? ?? ?? ??");
    if (!toggle || !own || !sky || !own_bind || !sky_bind || !helper) return false;
    const auto w = [](uintptr_t a) { return *reinterpret_cast<const uint32_t *>(a); };
    const uintptr_t h = helper + 23; // the sky part ends at +23; the environment map part follows
    const auto own_global = text.data_operand(own + 11), sky_global = text.data_operand(sky_bind + 1);
    const auto flags = w(helper + 8), sky_offset = w(helper + 2), env_offset = w(h + 54);
    const bool agree = text.data_operand(toggle + 2) == device && own_global && sky_global &&
        own_global == text.data_operand(own_bind + 1) && own_global == text.data_operand(h + 84) &&
        sky_global == text.data_operand(h + 9) &&
        w(own_bind + 41) == w(sky_bind + 6) && // both binds record the texture in the same "bound" global
        w(helper + 19) == flags && w(h + 15) == flags && w(h + 60) == flags && w(h + 68) == flags &&
        w(h + 2) == sky_offset && w(h + 74) == env_offset && sky_offset != env_offset;
    if (!agree) return false;
    out.flags = flags; out.sky = sky_offset; out.sky_loaded = w(helper + 13);
    out.env = env_offset; out.env_loaded = w(h + 20);
    out.env_texture = *reinterpret_cast<const uint8_t *>(own_bind + 31);
    out.device_switch = w(toggle + 19);
    return out.sky_loaded && out.env_loaded && out.flags < 0x1000 && out.sky < 0x1000 && out.env < 0x1000 && out.device_switch < 0x2000;
}

const char *discover_actor_render(ClientText text, ActorRender &out) {
    ActorRender render{};
    render.animate = text.find("53 56 57 8B F9 E8 ?? ?? ?? ?? 8B F0 8B 0E 85 C9 74 3C 8B 5C 24 1C");
    const auto animate_a = text.find("E8 ?? ?? ?? ?? 84 C0 75 33 A1 ?? ?? ?? ?? 5F 89 85 B4 00 00 00");
    const auto animate_b = text.find("8B 84 24 94 00 00 00 53 52 50 56 8B CD E8 ?? ?? ?? ?? 84 C0") + 13;
    render.enable_model = data(text, "38 1D ?? ?? ?? ?? 75 09 80 BD B8 00 00 00 01 74 6D 8B 8C 24 A4 00 00 00 81 79 0C 00 00 80 BF", 2, 1);
    if (!render.animate || text.branch(animate_a) != render.animate || text.branch(animate_b) != render.animate || !render.enable_model)
        return "model animation, reuse byte, or triangle count";
    const auto native_pose=text.find("83 EC 14 53 55 56 8B 74 24 24 89 4C 24 0C 57 8B 06 8B CE FF 90 20 03 00 00");
    if (!native_pose || text.branch(render.animate+0x2a)!=native_pose ||
        !text.matches(render.animate+0x16,"8B 47 30 8B 54 24 14 50 8B 44 24 1C 53 50 8B 44 24 1C 52 50") ||
        !text.matches(render.animate+0x3e,"8B 47 30 0C 12 89 47 30 5F 5E B0 01 5B C2 10 00"))
        return "model pose wrapper flags, validity, or four-argument ABI";

    render.deform = text.find("56 8B F1 E8 ?? ?? ?? ?? 84 C0 75 11 E8 ?? ?? ?? ?? 84 C0 75 08 8B CE 5E E9 ?? ?? ?? ?? 8B CE 5E E9 ?? ?? ?? ??");
    const auto x87 = text.find("83 EC 60 53 55 8B C1 56 57 33 F6 8B 78 42 8B 48 48 8B 50 5E");
    const auto sse = text.find("F6 41 34 01 75 05 E9 ?? ?? ?? ?? E9 ?? ?? ?? ?? 83 EC 1C 53");
    if (!render.deform || !x87 || !sse || text.branch(render.deform + 0x18, 0xe9) != x87 ||
        text.branch(render.deform + 0x20, 0xe9) != sse ||
        !text.matches(x87 + 0x93, "8B 82 8E 00 00 00 8B 9A 96 00 00 00 89 44 24 18 8B 82 92 00 00 00 8B 54 24 2C 89 44 24 1C") ||
        !text.matches(x87 + 0xb7, "8B 82 9A 00 00 00"))
        return "deformation dispatcher or model resource fields";
    render.cpu_feature[0] = text.branch(render.deform + 3);
    render.cpu_feature[1] = text.branch(render.deform + 12);
    constexpr uint8_t getter_a[]{0x8a, 0x40, 9, 0xc3};
    constexpr uint8_t getter_b[]{0x8a, 0x40, 12, 0xc3};
    const auto valid_getter = [&](uintptr_t entry, const uint8_t *tail) {
        return text.contains(entry, 9) && *reinterpret_cast<const uint8_t *>(entry) == 0xa1 &&
            std::memcmp(reinterpret_cast<const void *>(entry + 5), tail, 4) == 0;
    };
    if (!valid_getter(render.cpu_feature[0], getter_a) || !valid_getter(render.cpu_feature[1], getter_b) ||
        !text.data_operand(render.cpu_feature[0] + 1) ||
        word(render.cpu_feature[0] + 1) != word(render.cpu_feature[1] + 1)) {
        render.cpu_feature[0] = render.cpu_feature[1] = 0;
    }
    render.resources = data(text, "83 C4 04 8D 4C 24 1C 50 51 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ??", 11);
    render.textures = data(text, "8B 54 24 1C 8B 0D ?? ?? ?? ?? 8D 46 02 52 50 E8 ?? ?? ?? ??", 6);
    render.device = data(text, "8D 4C 24 3C 50 51 E8 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? 83 C4 08", 13);
    render.deformation_override = data(text, "8D 4C 24 5C 51 8B CE FF 50 1C 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ??", 12);
    if (!render.resources || !render.textures || !render.device || !render.deformation_override)
        return "model resource, texture, device, or deformation globals";

    render.light_tint = text.find("A1 ?? ?? ?? ?? 83 EC 10 85 C0 0F 84 ?? ?? ?? ?? 8D 44 24 0C 8D 54 24 08");
    render.scene_lights = data(text, "BD ?? ?? ?? ?? 33 DB 8B 74 1C 2C 85 F6 74 49 B9 1A 00 00 00", 1, 2 * 104);
    render.environment_matrix = data(text, "B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? B9 11 00 00 00 BE ?? ?? ?? ?? BF ?? ?? ?? ?? 89 5C 24 1C F3 A5 8B B4 24 A8 00 00 00", 1, 64);
    if (!render.light_tint || !render.scene_lights || !render.environment_matrix)
        return "model lighting or environment matrix";
    // The body draw's sky reflection matrix (0x1002B7F3 in the local client): identity, m22 = m33 = -1, times the
    // scene rotation (a getter returning object + offset), times the body's light view. Optional: without it the sky
    // reflection pass is not drawn.
    if (const auto sky = text.find("B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? 00 00 80 BF C7 05 ?? ?? ?? ?? 00 00 80 BF "
            "E8 ?? ?? ?? ?? 50 B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? B9 11 00 00 00")) {
        const auto matrix = *reinterpret_cast<const uint32_t *>(sky + 1);
        const auto getter = text.branch(sky + 0x1e);
        if (*reinterpret_cast<const uint32_t *>(sky + 0xc) == matrix + 0x14 && *reinterpret_cast<const uint32_t *>(sky + 0x16) == matrix + 0x28 &&
            *reinterpret_cast<const uint32_t *>(sky + 0x25) == matrix && *reinterpret_cast<const uint32_t *>(sky + 0x34) == matrix &&
            getter && text.matches(getter, "A1 ?? ?? ?? ?? 05 ?? ?? ?? ?? C3")) {
            render.sky_camera = text.data_operand(getter + 1);
            render.sky_camera_offset = *reinterpret_cast<const uint32_t *>(getter + 6);
            render.sky_light_view = text.data_operand(sky + 0x2f, 64);
        }
    }

    render.reflection_found = discover_reflection_layout(text, render.device, render.reflection);

    const auto zone_ambient = text.find("FF 92 88 01 00 00 8B 0D ?? ?? ?? ?? 50 56 68 ?? ?? ?? ?? E8 ?? ?? ?? ??");
    const auto zone_fog = text.find("8B 0D ?? ?? ?? ?? 8D 44 24 2C 52 50 E8 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0");
    render.ambient = text.data_operand(zone_ambient + 15);
    render.zone = text.data_operand(zone_ambient + 8);
    render.query_ambient = text.branch(zone_ambient + 19);
    render.query_fog = text.branch(zone_fog + 12);
    render.area_getter = text.find("8B 81 E4 05 00 00 C3");
    render.mode_getter = text.find("8B 81 A8 00 00 00 C3");
    if (!render.ambient || !render.zone || text.data_operand(zone_fog + 2) != render.zone ||
        !text.matches(render.query_ambient, "56 8B F1 8B 4C 24 10 8B C6 85 C9 74 0F 51 E8 ?? ?? ?? ?? 83 C4 04 85 C0 75 02 8B C6 8B 4C 24 0C 8B 54 24 08 51 52 8B C8 E8 ?? ?? ?? ?? 5E C2 0C 00") ||
        !text.matches(render.query_fog, "56 8B F1 8B 4C 24 18 8B C6 85 C9 74 0F 51 E8 ?? ?? ?? ?? 83 C4 04") ||
        !text.matches(render.query_fog + 0x37, "5E C2 14 00") ||
        !render.area_getter || !render.mode_getter)
        return "zone ambient/fog and actor area/mode getters";

    render.material = data(text, "BE ?? ?? ?? ?? BF ?? ?? ?? ?? 89 5C 24 1C F3 A5 8B B4 24 A8 00 00 00 C7 05 ?? ?? ?? ?? 00 00 00 00", 1, 68);
    render.mip_filter = data(text, "A1 ?? ?? ?? ?? 8B 15 ?? ?? ?? ?? 3B C3 8B 42 0C 8B 08 74 67", 1);
    if (!render.material || !render.mip_filter)
        return "stock material or mip filter";

    const auto v2_factor = text.find("A1 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? 66 8B 35 ?? ?? ?? ?? 8B D8 C1 EB 07 0F AF C1 8B D1 83 E3 FE");
    const auto v2_default = text.data_operand(v2_factor + 1);
    const auto v2_actor_tint = text.data_operand(v2_factor + 7);
    if (!v2_default || !v2_actor_tint ||
        !text.matches(v2_factor + 0x25, "66 8B 15 ?? ?? ?? ?? 81 E3 00 FF 00 00") ||
        text.data_operand(v2_factor + 0x28, sizeof(uint16_t)) != v2_default + 2 ||
        text.data_operand(v2_factor + 0xe, sizeof(uint16_t)) != v2_actor_tint + 2 ||
        !text.matches(v2_factor + 0x58, "A1 ?? ?? ?? ?? 53 6A 3C 8B 40 0C 50 8B 08 FF 91 C8 00 00 00") ||
        text.data_operand(v2_factor + 0x59) != render.device)
        return "V2 initial texture factor";
    render.v2_default_factor = word(v2_default);

    out = render;
    return nullptr;
}

const char *discover_actor_aura(ClientText text, uintptr_t model, ActorRender &out) {
    // In the body draw: the aura holder object at the draw wrapper +0x9C (its definition pointer at +0xA0, which is
    // actor +0x714; the turning angle at +0xA4, actor +0x718), and the four calls between the body and the composite
    // (back to the main target, the colour, the copy-down pass, the outline pass).
    const auto holder = text.find("8D B5 9C 00 00 00 8B CE 88 5C 24 18 E8");
    const auto passes = text.find("8B CF E8 ?? ?? ?? ?? 8B 15 ?? ?? ?? ?? 8B CE 52 E8 ?? ?? ?? ?? 8B CE E8 ?? ?? ?? ?? 8B CE E8 ?? ?? ?? ??");
    if (!model || holder < model || holder - model > 0x400 || passes < holder || passes - model > 0xc00)
        return "aura holder and passes in the body draw";
    const auto copy = text.branch(passes + 0x17), outline = text.branch(passes + 0x1e);
    if (!text.matches(copy, "83 EC 70 56 68 C8 00 00 00 8B F1 E8") ||
        !text.matches(outline, "81 EC A8 00 00 00 53 57 8B D9 68 C8 00 00 00 89 5C 24 20 E8"))
        return "aura copy and outline passes (setting 200)";
    const auto setting = text.branch(outline + 0x13);
    if (!setting || text.branch(copy + 0xb) != setting || !text.matches(setting, "8B 0D ?? ?? ?? ?? 85 C9 74 ?? 8B 44 24 04 50 E8"))
        return "aura setting reader";
    // The definition: a count byte at +0x31 and, from +0x40, eight-byte entries (radius 4 bytes before the colour);
    // each angle in whole degrees times the degree scale, each radius times the radius scale.
    if (!text.matches(outline + 0x1a8, "33 D2 33 ED 8A 57 31 8B F2 85 F6 0F 8E ?? ?? ?? ?? 89 6C 24 20 83 C7 40") ||
        !text.matches(outline + 0x276, "DB 44 24 18 D8 0D ?? ?? ?? ??") ||
        !text.matches(outline + 0x2a8, "D9 47 FC D8 0D ?? ?? ?? ?? D9 C1 D9 FE 8B 07") ||
        !text.matches(outline + 0x541, "83 C7 08 3B EE"))
        return "aura definition layout";
    const auto degree = text.data_operand(outline + 0x27c), radius = text.data_operand(outline + 0x2ad);
    // After the loop: angle (holder object +8) += whole part of the frame step.
    const auto turn = outline + 0x556;
    if (!degree || !radius || !text.matches(turn, "E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B 4B 08 6A 00 03 C8 6A 1B 89 4B 08"))
        return "aura turning step";
    const auto step = text.branch(turn);
    if (!tick_function(text, step))
        return "aura frame-step reader";
    out.aura_setting = setting;
    out.aura_frame_step = step;
    out.aura_frame_call = turn + 5;
    out.aura_degree = *reinterpret_cast<const float *>(degree);
    out.aura_radius_scale = *reinterpret_cast<const float *>(radius);
    return nullptr;
}

bool discover_actor_celestial_layout(ClientText text, ActorCelestialLayout &out) {
    const auto light = text.find("8D B5 ?? ?? ?? ?? 83 FF 04 0F 8D ?? ?? ?? ?? 8B 86 ?? ?? ?? ?? 8D 6E FC 89 45 00 8B 86 ?? ?? ?? ?? 48");
    const auto caller = text.find("8B CE E8 ?? ?? ?? ?? D9 86 ?? ?? ?? ?? D8 15 ?? ?? ?? ??");
    const auto point_loop = light + 0x13c, directional = light + 0x184, directional_loop = light + 0x2cc;
    if (!light || text.branch(caller + 2) != light - 0x6b ||
        !text.matches(point_loop, "8B 6C 24 14 43 83 C6 ?? 83 FB ?? 0F 8C ?? ?? ?? ??") ||
        !text.matches(directional, "8B 91 ?? ?? ?? ?? 8D 71 FC 89 16 8B 81 ?? ?? ?? ?? 83 F8 03") ||
        !text.matches(directional_loop, "43 83 C1 ?? 83 FB ?? 0F 8C ?? ?? ?? ?? BD ?? ?? ?? ?? 33 DB 8B 74 1C 2C 85 F6 74 49 B9 1A 00 00 00"))
        return false;
    const auto operand_byte = [](uintptr_t at) { return *reinterpret_cast<const uint8_t *>(at); };
    const auto source = word(light + 0x11), filtered = word(light + 2) - 4;
    const auto stride = operand_byte(point_loop + 7), count = operand_byte(point_loop + 0xa);
    if (source != word(light + 0x1d) || source != word(directional + 2) || source != word(directional + 0xd) ||
        stride != 104 || stride != operand_byte(directional_loop + 3) || count != operand_byte(directional_loop + 6) ||
        source + 4 != stride * count ||
        !text.matches(directional + 0x51, "8B 81 ?? ?? ?? ?? 89 41 3C") ||
        word(directional + 0x53) != source + 0x40)
        return false;
    out = {filtered + 4 + source, filtered, stride, count};
    return true;
}

const char *discover_actor_pose(ClientText text, ActorPose &out) {
    ActorPose pose{};
    pose.animate = text.find("83 EC 14 53 55 56 8B 74 24 24 89 4C 24 0C 57 8B 06 8B CE FF 90 20 03 00 00");
    pose.compose = text.find("8B 41 04 83 EC 48 85 C0 53 55 56 57 0F 84 ?? ?? ?? ?? A1 ?? ?? ?? ??");
    pose.compose_sites[0] = text.find("E8 ?? ?? ?? ?? 85 FF 74 26 8D 4B 30 51 8B CE E8 ?? ?? ?? ??");
    pose.compose_sites[1] = text.find("E8 ?? ?? ?? ?? 6A 00 6A 02 6A 00 53 8B CD E8 ?? ?? ?? ?? 5F") + 14;
    if (!pose.animate || !pose.compose || pose.compose_sites[0] != pose.animate + 0x1d0 ||
        pose.compose_sites[1] != pose.animate + 0x221 || text.branch(pose.compose_sites[0]) != pose.compose ||
        text.branch(pose.compose_sites[1]) != pose.compose)
        return "diagnostic pose composition calls";

    pose.bind = text.find("56 8B F1 8B 46 04 85 C0 75 04 32 C0 5E C3 8B 46 08 85 C0 75 04");
    pose.motion_start = text.find("51 53 56 8B F1 8B 5C 24 10 57 8B 46 10 89 44 24 0C 8B 44 24 20");
    pose.binding = data(text, "E8 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? 8D 47 E8 53 50 8D 54 29 30", 7, 130 * 4);
    const auto rig = data(text, "8B 0D ?? ?? ?? ?? 33 C0 33 DB 66 8B 41 32 85 C0 89 44 24 08", 2);
    pose.mask = data(text, "A1 ?? ?? ?? ?? 8B 4C 24 20 8B 6C 24 28 8A 04 30 84 C0 79 49", 1);
    pose.count = data(text, "88 04 0E 8B 15 ?? ?? ?? ?? 41 3B CA 72 E3 4F 83 ED 14 85 FF", 5);
    if (!pose.bind || !pose.motion_start || !pose.binding || rig != pose.binding + 4 || !pose.mask || !pose.count)
        return "pose binding, mask or count";

    pose.constrain = text.find("66 8B 81 3C 08 00 00 C3");
    pose.constraint_value = text.find("8B 44 24 04 8A 84 08 3E 08 00 00 C2 04 00");
    pose.blend = text.find("8B 41 70 85 C0 74 07 D9 80 04 02 00 00 C3 D9 05 ?? ?? ?? ?? C3");
    pose.position = text.find("8D 81 FC 05 00 00 C3 90 90 90 90 90 90 90 90 90 8D 81 1C 06 00 00 C3");
    pose.direction = pose.position ? pose.position + 16 : 0;
    pose.prepare_lights = text.find("83 EC 5C 53 55 56 8B E9 57 89 6C 24 14 E8 ?? ?? ?? ?? D8 0D ?? ?? ?? ??");
    pose.primary_light = data(text, "FF 92 BC 01 00 00 50 A1 ?? ?? ?? ?? 83 C0 34 8D 4C 24 54 50", 8);
    if (!pose.constrain || !pose.constraint_value || !pose.blend || !pose.position || !pose.prepare_lights || !pose.primary_light)
        return "diagnostic pose constraints or provisional lighting";

    const auto allocate = text.find("56 68 C8 00 00 00 8B F1 E8 ?? ?? ?? ?? 83 C4 04 85 C0 74 ?? 8B C8 E8");
    const auto constructor = text.branch(allocate + 0x16);
    if (allocate && constructor &&
        text.matches(constructor, "53 56 8B F1 57 8D 4E 08 C7 06 ?? ?? ?? ?? E8") &&
        text.matches(constructor + 0x5f, "C7 86 ?? ?? ?? ?? 00 00 80 BF C7 86 ?? ?? ?? ?? FF FF FF FF 8B C6 5F 5E 5B C3"))
        pose.initial_skeleton_blend = word(constructor + 0x61);

    out = pose;
    return nullptr;
}
// The head turn inside the pose step. Each part our port
// reproduces is checked: who calls it and with what, the points it turns, the stored look point and weight, the
// easing rate and frame-step source, the one-bone statuses, the rig's point and limit tables, and where the
// draw function takes the look target from.
const char *discover_actor_look(ClientText text, uintptr_t animate_and_pose, ActorLook &out) {
    out = {};
    if (!animate_and_pose || !text.matches(animate_and_pose + 0x1dc, "51 8B CE E8 ?? ?? ?? ?? 8B 54 24 38 8B 4C 24 14 50 52 E8"))
        return "head-look call in the pose step";
    const auto status = text.branch(animate_and_pose + 0x1df), turn = text.branch(animate_and_pose + 0x1ee);
    if (!status || !text.matches(status, "8B 41 70 85 C0 74 07 8B 80 70 01 00 00 C3"))
        return "head-look status source (entity +0x170)";
    if (!turn || !text.matches(turn, "81 EC 10 01 00 00 53 55 56 8D 84 24 8C 00 00 00 57 8B F9 50 6A 03 89 7C 24 74 C6 44 24 1E 03 C6 44 24 1F 07") ||
        !text.matches(turn + 0x29, "8D 4C 24 2C 51 6A 04 8B CF E8") ||
        !text.matches(turn + 0x79, "8D 9F B0 00 00 00") || !text.matches(turn + 0x111, "68 00 00 00 3D") ||
        !text.matches(turn + 0x183, "8B 97 BC 00 00 00") ||
        !text.matches(turn + 0x19c, "83 FE 05 89 03 89 8F B4 00 00 00 89 97 B8 00 00 00 0F 84 ?? ?? ?? ?? 83 FE 55 74"))
        return "head-look turn routine";
    const auto steps = text.branch(turn + 0xf5);
    if (!tick_function(text, steps))
        return "head-look frame steps (camera +0x28)";
    const auto points = text.find("E8 1B 00 00 00 85 C0 75 03 C2 04 00 8B 4C 24 04 8D 14 49 8D 0C 91 8D 44 48 04 C2 04 00 90 90 90 8B 41 04");
    if (!points || !text.matches(points + 0x48, "33 C9 5E 66 8B 48 32 8D 0C 49 8D 0C 89 8D 44 48 34 C3") ||
        !text.matches(points + 0x60, "E8 BB FF FF FF 85 C0 75 01 C3 33 C9 66 8B 08 8D 14 49 8D 0C 91 8D 44 48 04 C3") ||
        !text.matches(points + 0x80, "E8 DB FF FF FF 85 C0 75 03 C2 04 00 8B 4C 24 04 8D 4C 49 12 8D 04 88 C2 04 00"))
        return "skeleton point and look-limit tables";
    if (!text.find("8D 86 48 08 00 00 8D 4C 24 24 50 51 C6 05 ?? ?? ?? ?? 00 E8 ?? ?? ?? ?? 8B 54 24 54 83 C4 08 8B CE 8B 82 BC 00 00 00"))
        return "head-look target (actor +0x848) in the draw function";
    out.turn = turn;
    return nullptr;
}

const char *discover_actor_carry(ClientText text, const ActorPose &pose, ActorCarry &out) {
    out = {};
    const auto drive = pose.animate;
    // Engaged word through vtable +0x320; the per-hand bytes through +0x328 (1, then 0); either hand byte set
    // replaces the engaged word; then the weapon info block through +0x3D8 and its two pairs.
    if (!drive || !text.matches(drive, "83 EC 14 53 55 56 8B 74 24 24 89 4C 24 0C 57 8B 06 8B CE FF 90 20 03 00 00 0F BF C0 33 ED "
            "89 44 24 18 85 C0 89 6C 24 14 74 0D C7 44 24 14 01 00 00 00 BD 01 00 00 00 8B 16 6A 01 8B CE FF 92 28 03 00 00 "
            "8A D8 8B 06 6A 00 8B CE FF 90 28 03 00 00 0A D8 74 22 8B 16 6A 00 8B CE FF 92 28 03 00 00 8B 16 6A 01 0F BE C0 "
            "8B CE 89 44 24 18 FF 92 28 03 00 00 0F BE E8 85 ED 75 0C 8B 44 24 14 85 C0 0F 84 ?? ?? ?? ?? 8B 06 8B CE FF 90 "
            "D8 03 00 00 0F BE 58 ?? 0F BE 48 ?? 83 FB FF 89 4C 24 20 74 2F 85 ED 74 2B 8B 7C 24 10 6A ?? 8B CF E8 ?? ?? ?? ?? "
            "84 C0 88 44 24 28 74 1A 53 8B CF E8 ?? ?? ?? ?? 88 44 24 2A C7 44 24 18 01 00 00 00 EB 09 8B 7C 24 10 C6 44 24 2A "
            "FF 83 7C 24 20 FF 74 33 8B 44 24 14 85 C0 74 2B 6A ?? 8B CF E8 ?? ?? ?? ?? 84 C0 88 44 24 29 74 1A 8B 54 24 20 "
            "8B CF 52 E8 ?? ?? ?? ?? 88 44 24 2B C7 44 24 18 01 00 00 00 EB 0B C6 44 24 2B FF"))
        return "weapon carry selection in the pose driver";
    // The four lookups are one point-to-bone function: points below 0x80 give their bone, others 0.
    const auto bone = text.branch(drive + 0xae);
    if (!bone || text.branch(drive + 0xbe) != bone || text.branch(drive + 0xed) != bone || text.branch(drive + 0x101) != bone ||
        !text.matches(bone, "56 8B 74 24 08 56 83 C1 08 E8 ?? ?? ?? ?? 85 C0 75 04 5E C2 04 00 81 FE 80 00 00 00 72 06 33 C0 5E C2 04 00 0F BF 00 5E C2 04 00") ||
        !text.matches(text.branch(bone + 9), "E8 1B 00 00 00 85 C0 75 03 C2 04 00 8B 4C 24 04 8D 14 49 8D 0C 91 8D 44 48 04 C2 04 00"))
        return "weapon grip point lookup";
    // Pass 0 with the pair list: the carry bone is marked not composed and the grip's scale multiplied by its
    // scale; pass 1: the carry bone takes the grip's matrix.
    const auto compose = pose.compose;
    if (!compose || !text.matches(compose + 0x225, "8A 06 3C FF 74 39 0F BE C8 C7 04 8D ?? ?? ?? ?? 00 00 00 00 0F BE 06 8D 14 40 8D 04 90 "
            "8D 0C 85 ?? ?? ?? ?? 0F BE 46 FE 51 8D 14 40 8D 04 90 8D 0C 85 ?? ?? ?? ?? 51 E8") ||
        !text.matches(text.branch(compose + 0x25c), "8B 44 24 04 8B 4C 24 08 D9 00 D8 09 D9 18 D9 41 04 D8 48 04 D9 58 04 D9 41 08 D8 48 08 D9 58 08 C3") ||
        !text.matches(compose + 0x115, "8A 06 3C FF 74 2A 0F BE D0 A1 ?? ?? ?? ?? C7 04 95 ?? ?? ?? ?? 01 00 00 00 0F BE 4E FE C1 E1 06 03 C8 51 "
            "0F BE 0E C1 E1 06 03 C8 E8") ||
        !text.matches(text.branch(compose + 0x140), "8B 44 24 04 8B 10 89 11 8B 50 04 89 51 04 8B 50 08 89 51 08 8B 50 0C 89 51 0C"))
        return "weapon carry compose passes";
    if (!pose.constrain || !text.matches(pose.constrain, "66 8B 81 ?? ?? ?? ?? C3") ||
        !pose.constraint_value || !text.matches(pose.constraint_value, "8B 44 24 04 8A 84 08 ?? ?? ?? ?? C2 04 00"))
        return "engaged and per-hand weapon readers";
    const auto byte = [](uintptr_t p) { return *reinterpret_cast<const uint8_t *>(p); };
    out.engaged_getter = pose.constrain; out.hand_getter = pose.constraint_value;
    out.engaged = word(pose.constrain + 3); out.hands = word(pose.constraint_value + 7);
    out.info[0] = byte(drive + 0x94); out.info[1] = byte(drive + 0x98);
    out.points[0] = byte(drive + 0xab); out.points[1] = byte(drive + 0xea);
    return nullptr;
}

// Where the per-actor draw step puts the body (animation_input::body_placement): both copies of the step take a
// held matrix (+0x5F8) as it is, else unless the entity's placement flags (+0x120 bits 20 and 21, +0x128 bit 14)
// say otherwise lay a body in a seat class other than 3 (+0x878) or of status 2 or 3 (+0x170) on the ground with
// the smoothed direction it stores at +0x82C, turned over, as the up row of the matrix it multiplies in. Otherwise
// it turns the body by GetDir (vtable +0x1C0) plus the actor's turn offset (+0x62C), and in both cases moves it to
// GetPos (+0x1BC) plus its place offset (+0x60C), each sum by the same three-float add; the actor update writes the
// same sums into the skeleton element (+0x678, +0x688).
const char *discover_actor_placement(ClientText text) {
    // The two copies differ only in how they test the held matrix for zero (TEST EAX,EAX; CMP EAX,EBP with EBP 0).
    static constexpr const char *sites[] = {
        "8D BE 98 09 00 00 51 8B CF E8 ?? ?? ?? ?? 8B 86 F8 05 00 00 85 C0 74 0D 50 8B CF E8 ?? ?? ?? ?? "
        "E9 ?? ?? ?? ?? 8B CE E8 ?? ?? ?? ?? 85 C0 75 35 8A 86 78 08 00 00 84 C0 7E 04 3C 03 75 18 8B CE E8 ?? ?? ?? ?? "
        "83 F8 02 74 0C 8B CE E8 ?? ?? ?? ?? 83 F8 03 75 0F 68 00 00 40 3E 57 8B CE E8",
        "8D BE 98 09 00 00 51 8B CF E8 ?? ?? ?? ?? 8B 86 F8 05 00 00 3B C5 74 0D 50 8B CF E8 ?? ?? ?? ?? "
        "E9 ?? ?? ?? ?? 8B CE E8 ?? ?? ?? ?? 85 C0 75 35 8A 86 78 08 00 00 84 C0 7E 04 3C 03 75 18 8B CE E8 ?? ?? ?? ?? "
        "83 F8 02 74 0C 8B CE E8 ?? ?? ?? ?? 83 F8 03 75 0F 68 00 00 40 3E 57 8B CE E8"};
    uintptr_t ground = 0, add = 0;
    for (const auto *site : sites) {
        const auto at = text.find(site);
        if (!at) return "body placement in the per-actor draw step";
        const auto held = text.branch(at + 27), upright = text.branch(at + 39), status = text.branch(at + 64);
        if (!held || !text.matches(held, "8B 44 24 04 8B 10 89 11 8B 50 04 89 51 04 8B 50 08 89 51 08 8B 50 0C 89 51 0C 8B 50 10 89 51 10"))
            return "held body matrix copy";
        if (!upright || !text.matches(upright, "8B 41 70 85 C0 74 1F 8B 88 20 01 00 00 8B 80 28 01 00 00 8B D1 C1 E8 0E C1 EA 15 0B C2 "
                "C1 E9 14 0B C1 83 E0 01 C3 33 C0 C3"))
            return "upright body flags (entity +0x120, +0x128)";
        if (!status || text.branch(at + 76) != status || !text.matches(status, "8B 41 70 85 C0 74 07 8B 80 70 01 00 00 C3"))
            return "body status source (entity +0x170)";
        const auto laid = text.branch(at + 94);
        if (!laid || (ground && laid != ground)) return "ground placement call";
        ground = laid;
        if (!text.matches(at + 99, "EB ?? 8B 06 8D 96 2C 06 00 00 52 8B CE FF 90 C0 01 00 00 8D 4C 24 28 50 51 E8"))
            return "body turn (GetDir plus the turn offset +0x62C)";
        const auto moved = at + 101 + *reinterpret_cast<const int8_t *>(at + 100);
        if (!text.matches(moved, "8B 06 8D 96 0C 06 00 00 52 8B CE FF 90 BC 01 00 00 8D 4C 24 ?? 50 51 E8"))
            return "body place (GetPos plus the place offset +0x60C)";
        const auto sum = text.branch(at + 124);
        if (!sum || text.branch(moved + 23) != sum || (add && sum != add)) return "body place and turn sums";
        add = sum;
    }
    if (!text.matches(add, "8B 44 24 08 8B 4C 24 0C 8B 54 24 04 D9 00 D8 01 D9 1A D9 40 04 D8 41 04 D9 5A 04 D9 40 08 D8 41 08 D9 5A 08 C3"))
        return "three-float add";
    if (!text.matches(ground, "81 EC CC 00 00 00 56 8B F1 57") || !text.matches(ground + 0x187, "8D BE 2C 08 00 00") ||
        !text.matches(ground + 0x1f1, "8D 44 24 28 50 57 E8 ?? ?? ?? ?? 8D 4C 24 30 68 00 00 80 BF 51 E8 ?? ?? ?? ?? 83 C4 28 "
            "8D 4C 24 6C E8 ?? ?? ?? ?? 8B 16 8B CE FF 92 C0 01 00 00 8B 00 8D 4C 24 6C 50 E8 ?? ?? ?? ?? 8B 16 8B CE "
            "FF 92 C0 01 00 00 8B 40 04 8D 4C 24 6C 50 E8 ?? ?? ?? ?? 8B 16 8B CE FF 92 C0 01 00 00 8B 40 08 8D 4C 24 6C 50 E8") ||
        !text.matches(ground + 0x2d9, "8B BC 24 08 01 00 00") ||
        !text.matches(ground + 0x325, "51 8B CF C7 44 24 7C 00 00 00 00 C7 84 24 8C 00 00 00 00 00 00 00 89 94 24 94 00 00 00 "
            "89 84 24 98 00 00 00 C7 84 24 9C 00 00 00 00 00 00 00 C7 84 24 A0 00 00 00 00 00 00 00 C7 84 24 A4 00 00 00 "
            "00 00 00 00 C7 84 24 A8 00 00 00 00 00 00 00 C7 84 24 AC 00 00 00 00 00 80 3F E8"))
        return "ground placement routine";
    return nullptr;
}

const char *discover_cloth_client(ClientText text, uintptr_t zone, uintptr_t model_call, ClothClient &out) {
    out = {};
    // Solver entry: particle layout (60 bytes), pins at +0x5a, then the zone wind strength.
    const auto solver = text.find("83 EC 3C 53 55 56 57 8B F9 33 C0 8B 74 24 5C 33 DB 8B 4F 42 66 8B 5F 5A 66 8B 01 3B D8 8D 0C 40 8D 14 89 8D 0C 96 8B 15 ?? ?? ?? ?? 89 4C 24 18 8B 8A ?? ?? 00 00");
    if (!solver || !zone || text.data_operand(solver + 40) != zone) return "cloth solver or its zone wind source";
    // First free-particle loop: the actor's no-wind byte, then the zone wind direction.
    const auto wind = solver + 0x89;
    if (!text.matches(wind, "8A 81 ?? ?? 00 00 84 C0 0F 85 ?? ?? ?? ?? 8B 15 ?? ?? ?? ?? 8D 46 0C 81 C2 ?? ?? 00 00") ||
        text.data_operand(wind + 16) != zone) return "cloth wind inputs";
    // Skin entry: reset byte at instance +0x3c, then 0.75 - inertia times the wrapper's move vector.
    const auto skin = text.find("83 EC 2C 53 55 56 8B F1 33 C0 8B 1D ?? ?? ?? ?? 8B 4E 42 57 8B 7C 24 50 66 8B 01 80 7F 3C 00");
    if (!skin || !text.matches(skin + 0x4d, "D9 05 ?? ?? ?? ?? D8 66 78 8B 44 24 44 33 FF 66 39 7E 5A D9 C0 D8 48 ??")) return "cloth skin entry";
    // The model wrapper is embedded in the actor: LEA ECX,[ESI+wrapper] precedes the model call.
    if (!model_call || !text.matches(model_call - 6, "8D 8E ?? ?? 00 00 E8")) return "actor model wrapper offset";
    uint32_t wrapper; uint8_t move;
    std::memcpy(&wrapper, reinterpret_cast<const void *>(model_call - 4), sizeof wrapper);
    std::memcpy(&move, reinterpret_cast<const void *>(skin + 0x4d + 23), sizeof move);
    std::memcpy(&out.wind_strength, reinterpret_cast<const void *>(solver + 50), 4);
    std::memcpy(&out.no_wind, reinterpret_cast<const void *>(wind + 2), 4);
    std::memcpy(&out.wind_direction, reinterpret_cast<const void *>(wind + 25), 4);
    if (wrapper > 0x1000 || move > 0x70 || out.wind_strength > 0x1000 || out.wind_direction > 0x1000 || out.no_wind > 0x1000)
        return "cloth offsets out of range";
    out.zone = zone; out.move = wrapper + move; out.ready = true;
    return nullptr;
}

} // namespace xi12::native
