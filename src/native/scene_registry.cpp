#include "scene_registry.hpp"
#ifndef XI12_TEST_ACTOR_ANIMATION
#include "actor_handoff.hpp"
#endif
#include "scene_actor_visibility.hpp"
#include "lamps.hpp"
#include "guarded_read.hpp"
#include "memory_reader.hpp"
#include "xi.hpp"
#include <algorithm>
#include <new>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <intrin.h>
#include <map>

namespace xi12::native {
using namespace DirectX;
SceneRegistry *scene_registry = nullptr;
namespace {
// The largest piece of the process's address space one reservation could still take. Walks every region (up to a few
// milliseconds in a busy game): for rare log lines only.
size_t largest_free_block() {
    SYSTEM_INFO si{}; GetSystemInfo(&si);
    const uintptr_t granule = si.dwAllocationGranularity;   // a reservation starts on it (64 KB)
    MEMORY_BASIC_INFORMATION m{};
    size_t largest = 0;
    for (auto p = uintptr_t(si.lpMinimumApplicationAddress); p <= uintptr_t(si.lpMaximumApplicationAddress) &&
         VirtualQuery(reinterpret_cast<const void *>(p), &m, sizeof m);) {
        const auto next = uintptr_t(m.BaseAddress) + m.RegionSize;
        const auto start = (uintptr_t(m.BaseAddress) + granule - 1) & ~(granule - 1);
        if (m.State == MEM_FREE && next > start) largest = (std::max)(largest, size_t(next - start));
        if (next <= p) break;   // (the top of a 4 GB space wraps to 0)
        p = next;
    }
    return largest;
}
double qpc_ms_since(const LARGE_INTEGER &start) {
    LARGE_INTEGER now, frequency; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&frequency);
    return 1e3 * double(now.QuadPart - start.QuadPart) / double(frequency.QuadPart);
}
uint64_t key(SceneFamily family, uintptr_t p) {
    // Ordinary/wind/fixed are admission paths for the same placement, not
    // different logical objects. A dormant door entering the fixed list keeps
    // its identity and generation. Actors/transports have separate producers.
    if (family == SceneFamily::Wind || family == SceneFamily::Fixed) family = SceneFamily::Scenery;
    return (uint64_t(unsigned(family) + 1) << 56) | p;
}
XMFLOAT4X4 identity() { XMFLOAT4X4 m; XMStoreFloat4x4(&m, XMMatrixIdentity()); return m; }
#ifdef XI12_SCENE_DEBUG
const char *families[]{"scenery", "wind", "fixed", "transport", "actor"};
#endif
// Exponent-bit tests: std::isfinite on float is an out-of-line call in this build (_fdtest), and the moving-zone pass
// checks every piece's matrix every frame (about 4 % of the game thread on the barge).
bool finite_bits(float v) { uint32_t u; std::memcpy(&u, &v, 4); return (u & 0x7f800000u) != 0x7f800000u; }
bool finite(const XMFLOAT3 &v) { return finite_bits(v.x) && finite_bits(v.y) && finite_bits(v.z); }
bool finite(const XMFLOAT4X4 &m) {
    uint32_t bad = 0;
    for (const auto &row : m.m) for (float v : row) { uint32_t u; std::memcpy(&u, &v, 4); bad |= uint32_t((u & 0x7f800000u) == 0x7f800000u); }
    return !bad;
}
#ifdef XI12_SCENE_DEBUG
uint64_t source_key(uintptr_t buffer, const XMFLOAT4X4 &world) { return scene_hash(&world, sizeof world) ^ buffer; }
// JSON has no NaN or infinity; a float the game has not set (such as a model's look weight) is written as null.
void number(FILE *f, double v) { if (std::isfinite(v)) fprintf(f, "%.9g", v); else fputs("null", f); }
// A float read from game memory for a numeric dump field: one the game has not set (such as a cloth node's
// collision history) reads 0, as the particle fields below already do.
float game_float(uintptr_t p) { const float v = rd<float>(p); return std::isfinite(v) ? v : 0.f; }
#endif
}
const char *scene_cause(const char *text) {
    // Exception text is stable per throw site; keep one copy for records and dumps.
    static std::unordered_map<std::string, std::unique_ptr<std::string>> pool;
    auto &entry = pool[text];
    if (!entry) entry = std::make_unique<std::string>(text);
    return entry->c_str();
}
uint64_t scene_hash(const void *data, size_t bytes) {
    // FNV-1a 64. Its prime is 2^40 + 0x1B3, so the product is a shift plus one 32 x 32 bit multiply; the plain
    // 64-bit multiply is a helper call per byte in the 32-bit build. Same values.
    auto p = static_cast<const uint8_t *>(data); uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < bytes; ++i) {
        h ^= p[i];
        const auto lo = uint32_t(h), hi = uint32_t(h >> 32);
        h = __emulu(lo, 0x1B3u) + (uint64_t(hi * 0x1B3u) << 32) + (uint64_t(lo) << 40);
    }
    return h;
}
namespace {
bool compute_owned(const SceneObject &o) {
    if(o.admission==SceneryAdmission::NotScenery || o.admission==SceneryAdmission::Dormant || o.hidden || !o.transform_frame) return false;
    return std::all_of(o.lods.begin(),o.lods.end(),[](const auto &a){return a && a->covered;});
}
}
void scene_add_triangles(SceneGeometry &m, const void *data, unsigned stride, unsigned vertices,
    const void *indices, bool index32, unsigned first, unsigned count, bool strip) {
    if (!data || stride < 12 || vertices < 3 || count < 3) return;
    const auto base = unsigned(m.positions.size());
    for (unsigned i = 0; i < vertices; ++i) {
        XMFLOAT3 v; memcpy(&v, static_cast<const uint8_t *>(data) + size_t(i) * stride, 12);
        m.positions.push_back(v);
    }
    const auto ix = [&](unsigned n) { return !indices ? n : index32 ? static_cast<const uint32_t *>(indices)[n] : unsigned(static_cast<const uint16_t *>(indices)[n]); };
    const unsigned step = strip ? 1 : 3;
    for (unsigned n = 0; n + 2 < count; n += step) {
        unsigned a = ix(first + n), b = ix(first + n + 1), c = ix(first + n + 2);
        if (a >= vertices || b >= vertices || c >= vertices || a == b || b == c || a == c) continue;
        if (strip && (n & 1)) std::swap(a, b);
        m.triangles.insert(m.triangles.end(), {base + a, base + b, base + c});
    }
}
uintptr_t discover_empty_interaction_vtable(ClientText t) {
    // Identify the loaded class through its runtime class record and verify its
    // observed query-only OnDraw contract. Do this once, not for each actor.
    constexpr char name[] = "XiDoorActor";
    uintptr_t literal = 0;
    const auto scan_name = [&](uintptr_t start, size_t size) {
        for (size_t i = 0; i + sizeof name <= size; ++i)
            if (!memcmp(reinterpret_cast<const void *>(start + i), name, sizeof name)) {
                if (literal) return false;
                literal = start + i;
            }
        return true;
    };
    if (!scan_name(t.data_start, t.data_size) || !scan_name(t.rdata_start, t.rdata_size) || !literal)
        return 0;
    uintptr_t table = 0;
    const auto scan_records = [&](uintptr_t start, size_t size) {
        for (size_t i = 0; i + 12 <= size; i += 4) {
            const auto record = start + i;
            if (rd<uint32_t>(record) != literal) continue;
            for (size_t n = 0; n + 6 <= t.size; ++n) {
                const auto getter = t.start + n;
                if (rd<uint8_t>(getter) != 0xb8 || rd<uint32_t>(getter + 1) != record || rd<uint8_t>(getter + 5) != 0xc3) continue;
                const auto find_table = [&](uintptr_t region, size_t bytes) {
                    for (size_t j = 0; j + 163 * 4 <= bytes; j += 4) {
                        const auto candidate = region + j;
                        if (rd<uint32_t>(candidate) != getter) continue;
                        const auto draw = rd<uint32_t>(candidate + 162 * 4);
                        if (!t.matches(draw, "81 EC 14 01 00 00 55 56 8B F1 57 33 ED 33 FF 8B 06 FF 90 48 01 00 00")) continue;
                        if (table) return false;
                        table = candidate;
                    }
                    return true;
                };
                if (!find_table(t.rdata_start, t.rdata_size) || !find_table(t.data_start, t.data_size)) return false;
            }
        }
        return true;
    };
    return scan_records(t.rdata_start, t.rdata_size) && scan_records(t.data_start, t.data_size) ? table : 0;
}

const char *discover_scene_entity_layout(ClientText t, const PlayerPresence &p, SceneEntityLayout &out) {
    // Same roster/selector contract, qualified by a membership trace.
    // Decode its operands; neither timestamps nor per-client address tables admit it.
    const auto gate = t.find("8B 0C B5 ?? ?? ?? ?? 3B CD 74 ?? 8B 91 ?? ?? ?? ?? C1 EA 0C F6 C2 01 74 ?? 8B 81 ?? ?? ?? ?? 8B D0 C1 EA 07 F6 C2 01 75 ?? 0F BF 15 ?? ?? ?? ?? 3B D6 74 ?? C1 E8 08 A8 01 75 ?? 8B 81 ?? ?? ?? ?? C1 E8 03");
    const auto inv = t.find("F6 81 ?? ?? ?? ?? 40 74 ?? 8A 54 24 0C 84 D2 74 ?? 8A 91 ?? ?? ?? ?? 80 FA 02 72 ?? 80 FA 63 77 ?? 5E 32 C0 5B C2 04 00");
    const auto reset = t.find("53 56 8B F1 B8 64 00 00 00 33 DB 57 89 86 DC 00 00 00 89 86 E0 00 00 00 B8 00 00 80 3F 8D BE A4 00 00 00 89 46 30 89 46 10 89 46 20 8B 86 20 01 00 00 25 7F E0 FF FF B9 0C 00 00 00");
    if (!gate || t.data_operand(gate + 3, size_t(p.limit) * 4) != p.entries || !inv || !reset) return "logical membership / Invisible / reset contract unresolved";
    out.exclusion = rd<uint32_t>(gate + 13); out.selection = rd<uint32_t>(gate + 27); out.invisible = rd<uint32_t>(inv + 2); out.reset = reset;
    if (out.exclusion != out.selection + 4 || out.invisible != out.exclusion + 4) return "logical flag field relationships unresolved";
    if (!t.contains(reset, 0x100)) return "reset body extent unresolved";
    auto reset_body = t; reset_body.start = reset; reset_body.size = (std::min)(size_t(0x800), t.size - (reset - t.start));
    const auto argument = reset_body.find("8B 4C 24 10 B8 00 00 00 01 3B C8 75 ?? 8B 8E ?? ?? ?? ?? 89 46 ??");
    const auto epilogue = reset_body.find("8D BE ?? ?? ?? ?? F3 AB AA 5F 5E 5B C2 04 00 90 90 90");
    if (!argument || !epilogue || argument >= epilogue) return "reset thiscall / one stack argument ABI unresolved";
    auto reset_text = t; reset_text.start = reset; reset_text.size = 0x100;
    const auto zeros = reset_text.find("89 5E ?? 89 5E ?? 89 5E ?? 89 5E ?? 89 5E ?? 89 5E ?? 89 5E ?? 89 5E ?? 89 5E ?? 89 5E ?? 89 5E ?? 88 5E ?? 89 9E ?? ?? ?? ?? F3 AB");
    const auto appearance = reset_text.find("8D BE ?? ?? ?? ?? 88 9E ?? ?? ?? ?? 88 9E ?? ?? ?? ?? 66 89 9E ?? ?? ?? ?? C7 86 ?? ?? ?? ?? 6D 6F 75 34 F3 AB");
    if (!zeros || !appearance || rd<uint8_t>(zeros + 32) != p.entity_id || rd<uint32_t>(zeros + 38) != p.actor) return "reset / logical input layout relationship unresolved";
    out.position = rd<uint8_t>(zeros + 17); out.appearance = rd<uint32_t>(appearance + 2);
    if (rd<uint8_t>(zeros + 14) != out.position + 4 || rd<uint8_t>(zeros + 11) != out.position + 8) return "position input fields unresolved";
    const auto selector = t.find("A1 ?? ?? ?? ?? 53 56 57 33 FF 50 89 3D ?? ?? ?? ?? E8 ?? ?? ?? ?? A3 ?? ?? ?? ?? A1 ?? ?? ?? ?? 83 CB FF 83 C4 04 3B C3 74 ??");
    const auto getter = t.find("A0 ?? ?? ?? ?? 84 C0 74 ?? B8 82 00 00 00 C3 A1 ?? ?? ?? ?? 83 F8 01 7D ?? B8 01 00 00 00 C3 90");
    if (selector && getter && t.branch(selector + 17) == getter && rd<uint32_t>(selector + 1) == rd<uint32_t>(selector + 23)) {
        out.budget_count = t.data_operand(selector + 13); out.budget_limit = t.data_operand(selector + 23);
    }
    return nullptr;
}
uintptr_t discover_scene_actor_update(ClientText t) {
    const auto entry = t.find("81 EC 74 02 00 00 53 56 8B F1 E8 ?? ?? ?? ?? 8A D8 8B 06 8B CE C7 44 24 38 00 00 00 00 FF 90 48 01 00 00");
    if (!entry) return 0;
    auto body = t; body.start = entry; body.size = (std::min)(size_t(0x3000), t.size - (entry - t.start));
    const auto clock = body.find("56 8B CF E8 ?? ?? ?? ?? 8B 06 8B CE FF 90 04 03 00 00 84 C0");
    const auto end = body.find("C7 86 E4 09 00 00 00 00 80 3F 5E 5B 81 C4 74 02 00 00 C3");
    // The native clock and packaged-position tail precede our zero-argument
    // thiscall return. The copied SUB ESP is one complete instruction.
    if (!clock || !end || clock >= end || !t.branch(entry + 10) ||
        !t.matches(t.branch(clock + 3), "56 E8 ?? ?? ?? ?? 8B F0 8B 0E 85 C9 74 ?? 57 8B 7C 24 0C 57 E8 ?? ?? ?? ?? 8B 36 83 C6 04 8B 0E 85 C9 75 ?? 5F 5E C2 04 00")) return 0;
    return entry;
}
uintptr_t discover_scene_actor_destructor(ClientText t) {
    const auto entry = t.find("56 8B F1 57 C7 06 ?? ?? ?? ?? 8B 86 64 07 00 00 85 C0 74 29");
    const auto call = t.find("E8 ?? ?? ?? ?? F6 44 24 08 01 74 09 56 E8 ?? ?? ?? ?? 83 C4 04 8B C6 5E C2 04 00 90 90 53 55 56 57 8B F1");
    const auto tail = t.find("C7 01 ?? ?? ?? ?? E9 ?? ?? ?? ?? 90 90 90 90 90 8B D1 57 B9 08 00 00 00 33 C0");
    const auto other = t.find("8D 8E 0C 0A 00 00 C7 06 ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B CE 5E E9 ?? ?? ?? ??");
    // Same common destructor relationships as the existing actor-client hook.
    // Its first ten bytes are complete, non-relative instructions.
    return entry && call && tail && other && t.branch(call) == entry &&
        t.branch(tail + 6, 0xe9) == entry && t.branch(other + 20, 0xe9) == entry ? entry : 0;
}
const char *discover_scene_mount_link(ClientText t, const PlayerPresence &presence, SceneMountLink &out) {
    // The appearance machine's dismount (0x1008BB89 in one client build, 0x1008BB79 in another; state 0xf): it ends
    // the rider's riding script ('coff'), reads the mount from the entity slot after the rider's, skips the next part
    // when there is none, ends the mount's script, clears the mount's link, then the rider's.
    //   mov ecx,[esi+rider] ... mov edi,[esi+mount] / cmp edi,ebp / je +1D ... mov [edi+link],ebp
    //   mov eax,[esi+rider] / mov ecx,esi / mov [eax+link],ebp
    out = {};
    const auto site = t.find("8B 8E ?? ?? ?? ?? 55 51 68 63 6F 66 66 8B 11 FF 92 98 02 00 00 8B 86 ?? ?? ?? ?? BB 20 20 20 20 "
                             "89 98 D8 07 00 00 8B BE ?? ?? ?? ?? 3B FD 74 1D 8B 17 55 57 68 63 6F 66 66 8B CF FF 92 98 02 00 00 "
                             "89 9F D8 07 00 00 89 AF ?? ?? ?? ?? 8B 86 ?? ?? ?? ?? 8B CE 89 A8 ?? ?? ?? ??");
    if (!site) return "dismount site (mount slot and link)";
    const auto rider = rd<uint32_t>(site + 2), mount = rd<uint32_t>(site + 40), link = rd<uint32_t>(site + 73);
    if (rider != presence.actor || rd<uint32_t>(site + 23) != rider || rd<uint32_t>(site + 79) != rider)
        return "dismount reads a different rider slot";
    if (mount == rider || mount < 0x80 || mount > 0x200 || mount % 4) return "dismount mount slot out of range";
    if (rd<uint32_t>(site + 87) != link || link < 0x100 || link > 0x1000 || link % 4) return "dismount clears two different links";
    out = {mount, link};
    return nullptr;
}
uintptr_t discover_scene_actor_ready(ClientText t) {
    const auto entry = t.find("83 EC 08 56 57 8B F9 8A 87 A4 08 00 00 84 C0 74 08 5F 32 C0 5E 83 C4 08 C3 8B 8F E4 07 00 00 E8 ?? ?? ?? ??");
    if (!entry || !t.contains(entry, 0xd4)) return 0;
    // Observe the original zero-argument thiscall; never substitute a pointer
    // test for its pending-resource, model and optional-resource predicates.
    if (!t.matches(entry + 0x4d, "8B 07 8D 4C 24 08 51 8B CF FF 90 DC 01 00 00") ||
        !t.matches(entry + 0x7f, "8B 17 8D 44 24 0C 50 8B CF FF 92 00 04 00 00") ||
        !t.matches(entry + 0xc4, "5F 32 C0 5E 83 C4 08 C3 5F B0 01 5E 83 C4 08 C3") ||
        !t.branch(entry + 0x1f) || !t.branch(entry + 0x3d) ||
        t.branch(entry + 0x3d) != t.branch(entry + 0x70) || t.branch(entry + 0x3d) != t.branch(entry + 0x9c)) return 0;
    return entry;
}
uintptr_t discover_scene_actor_material(ClientText t) {
    const auto entry = t.find("83 EC 5C 53 55 56 8B E9 57 89 6C 24 14 E8 ?? ?? ?? ?? D8 0D ?? ?? ?? ??");
    if (!entry || !t.contains(entry, 0x871) ||
        !t.matches(entry + 0x6b, "8D B5 84 01 00 00 83 FF 04") ||
        !t.matches(entry + 0x7a, "8B 86 04 02 00 00 8D 6E FC 89 45 00 8B 86 04 02 00 00") ||
        !t.matches(entry + 0x3dd, "8D 84 D7 88 03 00 00 A3 ?? ?? ?? ?? 8B 17 FF 92 30 02 00 00") ||
        !t.matches(entry + 0x4c5, "0D 00 00 00 06 89 B7 44 08 00 00 89 87 40 08 00 00") ||
        !t.matches(entry + 0x78d, "D8 AF 44 08 00 00 D9 97 44 08 00 00") ||
        !t.matches(entry + 0x7d0, "8B 87 88 00 00 00 80 E4 FD 89 87 88 00 00 00") ||
        !t.matches(entry + 0x7e7, "89 87 40 08 00 00 8B 15 ?? ?? ?? ??") ||
        !t.matches(entry + 0x7fa, "52 6A 22 8B 08 50 FF 91 C8 00 00 00") ||
        !t.matches(entry + 0x80f, "52 6A 24 8B 40 0C 50 8B 08 FF 91 C8 00 00 00") ||
        !t.matches(entry + 0x827, "52 6A 25 8B 40 0C 50 8B 08 FF 91 C8 00 00 00") ||
        !t.matches(entry + 0x858, "B8 ?? ?? ?? ?? C7 00 00 00 00 00 83 C0 68 3D ?? ?? ?? ?? 7C F0 83 C4 5C C3")) return 0;
    const auto lights = t.data_operand(entry + 0x859, 4 * sizeof(D3DLIGHT8));
    if (!lights || rd<uintptr_t>(entry + 0x867) != lights + 4 * sizeof(D3DLIGHT8) ||
        !t.branch(entry + 0xd) || t.branch(entry + 0xd) != t.branch(entry + 0x788) ||
        t.branch(entry + 0x405) != t.branch(entry + 0x83d)) return 0;
    return entry;
}
bool discover_scene_actor_clock(ClientText t, SceneActorClock &out) {
    out = {};
    const auto boundary = t.find("81 EC 40 02 00 00 53 55 56 57 8B 3D ?? ?? ?? ?? 33 DB 3B FB 8B F1 89 1D ?? ?? ?? ?? 89 1D ?? ?? ?? ??");
    const auto caller = t.find("8B 0D ?? ?? ?? ?? 83 C4 10 E8 ?? ?? ?? ?? 68 1F 00 08 00 56 84 C0");
    const auto advance = t.find("E8 ?? ?? ?? ?? D8 4C 24 10 D8 46 24 D9 5E 24 D9 46 24 D8 5C 24 08");
    if (!boundary || !caller || !advance || t.branch(caller + 9) != boundary) return false;
    const auto delta = t.branch(advance), tick = tick_function(t, delta);   // (delta: where the call goes, what XIris calls)
    if (!tick ||
        rd<uintptr_t>(tick + 2) != rd<uintptr_t>(caller + 2) ||
        rd<uintptr_t>(tick + 11) != rd<uintptr_t>(tick + 24) || rd<float>(rd<uintptr_t>(tick + 11)) != 1.f) return false;
    auto body = t; body.start = boundary; body.size = (std::min)(size_t(0x1800), t.size - (boundary - t.start));
    if (!body.find("8B 46 34 40 89 46 34 75 03 89 7E 34")) return false;
    out = {boundary, rd<uintptr_t>(tick + 2), delta}; return true;
}
const char *SceneRegistry::init_actors(ClientText text) {
    actor_text = text; actor_position_offsets.clear();
    const auto *reason = discover_player_presence(text, presence);
    if (!reason) reason = discover_scene_entity_layout(text, presence, entity_layout);
    if (!reason && !discover_world_position_slot(text, position_slot)) reason = "actor world-position slot unresolved";
    if (!reason && !discover_actor_server_hide(text, actor_hide)) reason = "actor committed hide unresolved";
    if (!reason) {
        const auto *ranges = discover_entity_ranges(text, entity_ranges);
        // Captured: NPCs and monsters, players, and the dynamic range after them (pets, trusts, fellows), all built as
        // the same skeleton actor class (entity model loader 0x1008F750).
        actor_index_end = ranges || entity_ranges.dynamic_end > presence.limit ? 0x400u : entity_ranges.dynamic_end;
        if (ranges) log("native: scene actor ranges unresolved (%s); NPCs only, below 0x%X", ranges, actor_index_end);
        else log("native: scene actor ranges NPCs below 0x%X, players to 0x%X, others to 0x%X; captured below 0x%X",
                 entity_ranges.players, entity_ranges.players_end, entity_ranges.dynamic_end, actor_index_end);
    }
    roster_ready = !reason;
    empty_interaction_vtable = discover_empty_interaction_vtable(text);
    if (!reason) {
        if (const auto *mounts = discover_scene_mount_link(text, presence, mount_link))
            log("native: scene mounts unresolved (%s); mounts stay the game's", mounts);
        else log("native: scene mounts in entity slot +0x%X, linked at actor +0x%X", mount_link.slot, mount_link.link);
    }
    return reason;
}
uint32_t SceneRegistry::camera_list(const XMFLOAT3 &eye) const {
    const auto &lists=view_grid.lists;
    if(const uint32_t list=scene_view_query(view_grid,eye).list) { view_list_found=lists[list-1].source; return list; }
    if(lists.empty()) return 0;
    const auto index=[&](uintptr_t source) -> uint32_t {
        for(size_t k=0;source && k<lists.size();++k) if(lists[k].source==source) return uint32_t(k+1);
        return 0;
    };
    if(const uint32_t game=index(view_native_list)) { ++view_lists_missed[0]; return game; }
    if(const uint32_t kept=index(view_list_found)) { ++view_lists_missed[1]; return kept; }
    ++view_lists_missed[2];
    return 0;
}
void SceneRegistry::clear() {
    empty_zone_since = 0;
    retirements += objects.size(); objects.clear(); actor_objects.clear(); assets.clear(); surface_assets.clear(); area_inputs.clear(); local_inputs.clear(); ++local_generation;
    local_light_tables={}; view_grid={}; water_map={}; water_read=false; ++water_generation; water_sheet_list.clear(); water_sheet_keys.clear(); water_sheets={}; ++water_sheets_generation; view_ready=false; view_distance_only=false; view_has_lists=false; view_error_logged=false; view_native_list=0; view_list_found=0;
    view_audit_frame=UINT64_MAX;view_eye_ready[0]=view_eye_ready[1]=false;
#ifdef XI12_SCENE_DEBUG
    view_compare_frame=UINT64_MAX;view_compare_list=UINTPTR_MAX;
#endif
    if(lamps) lamps->new_scene();
    ++pool_generation; if(lamps) lamps->begin(pool_generation,frame,local_light_tables,scenery_layout,input_layout);
#ifdef XI12_SCENE_DEBUG
    draw_sources.clear();
#endif
    actors.clear(); actor_keys.clear(); actor_keys_last.clear();
    slots.clear(); dynamic.clear(); lit.clear(); toggled.clear(); areas.clear(); transient.clear(); grid = {};
    pending_texture_slots.clear(); texture_waits.clear();
#ifdef XI12_SCENE_DEBUG
    texture_check_ticks=texture_check_max=0;texture_check_samples=texture_check_slots=0;
#endif
    max_own_distance = 0; state_key_ready = false; grid_epoch = UINT64_MAX;
    renderer = 0; pools = {}; in_world = false; ++epoch;
}
SceneObject &SceneRegistry::touch(SceneFamily family, uintptr_t producer, uint32_t id) {
    const auto k = key(family, producer);
    auto &o = objects[k];
    if (!o.generation || (family == SceneFamily::Actor && o.entity_id != id)) {
        o = {}; o.key = k; o.generation = ++next_generation; o.family = family; o.producer = producer; o.entity_id = id; o.world = identity();
        if (family == SceneFamily::Actor) {
            actor_objects[k] = &o;
            o.view_fade = std::make_unique<ActorViewFadeState>(); o.owned_materials = std::make_unique<OwnedActorMaterials>();
        }
    }
    o.family = family; o.seen = snapshot;
    if (family == SceneFamily::Actor) actor_keys.push_back(k);
    return o;
}
const SceneObject *SceneRegistry::placement_object(uintptr_t p) const {
    for(unsigned n=0,base=0;n<pools.size();base+=pools[n].count,++n) {
        const auto &pool=pools[n];
        if(p<pool.placements || p-pool.placements>=uintptr_t(pool.count)*layout.placement_step) continue;
        const auto offset=p-pool.placements, index=base+offset/layout.placement_step;
        if(!(offset%layout.placement_step) && index<slots.size() && slots[index]) return slots[index];
        break;
    }
    const auto found=objects.find(key(SceneFamily::Scenery,p));
    return found==objects.end()?nullptr:&found->second;
}
void SceneRegistry::observe_lamp_slots(uintptr_t p) {
    const auto found=objects.find(key(SceneFamily::Scenery,p));
    if(found==objects.end() || !found->second.inherits_lamp) return;
    auto &o=found->second;
    for(unsigned i=0;i<4;++i) {
        bool active=false;
        if(!read_inherited_scenery_light(renderer,i,scenery_layout,input_layout,o.observed_lights[i],active)) return; // unsupported light type: keep the original draw
        o.observed_active[i]=active;
    }
    o.observed_frame=frame;
}
bool SceneRegistry::view_admits(const SceneObject &o,uint32_t list,const XMFLOAT3 &eye) const {
    if(!view_requested || o.view_pool==UINT32_MAX) return true;
    if(o.admission==SceneryAdmission::Fixed) {
        // The game's fixed-list (door/lever) routine has no camera list and keeps the smaller of the general limit
        // and the piece's own limit, unlike the scenery routine, which uses the own limit alone when it is set.
        const float x=eye.x-o.view_origin.x,y=eye.y-o.view_origin.y,z=eye.z-o.view_origin.z;
        const float own=o.view_distance_squared*view_distance_scale;
        return x*x+y*y+z*z<=(o.view_own_distance && own<view_general_distance?own:view_general_distance);
    }
    const bool listed=o.view_pool==0 && view_has_lists && list;
    if(scene_view_admits(view_grid,listed?list:0,o.view_index,o.view_own_distance,o.view_distance_squared,view_distance_scale,
        view_general_distance,eye,o.view_origin)) return true;
    return listed && lamp_pieces && lamp_piece_live(o) && scene_view_admits(view_grid,0,o.view_index,o.view_own_distance,
        o.view_distance_squared,view_distance_scale,view_general_distance,eye,o.view_origin);
}
uint64_t lamp_glass_surfaces(const std::vector<std::vector<XMFLOAT3>> &surfaces,const std::vector<XMFLOAT3> &lamps) {
    constexpr float kLocal=1.5f,kNearest=0.5f;
    const auto d2=[](const XMFLOAT3 &a,const XMFLOAT3 &b) { const float x=a.x-b.x,y=a.y-b.y,z=a.z-b.z; return x*x+y*y+z*z; };
    const size_t count=(std::min)(surfaces.size(),size_t(64));
    std::vector<float> nearest(lamps.size(),kNearest*kNearest);
    std::vector<int> which(lamps.size(),-1);
    for(size_t i=0;i<count;++i) {
        bool local=!surfaces[i].empty();
        for(const auto &c:surfaces[i]) {
            float closest=FLT_MAX;
            for(const auto &l:lamps) closest=(std::min)(closest,d2(c,l));
            if(closest>kLocal*kLocal) { local=false; break; }
        }
        if(!local) continue;
        for(const auto &c:surfaces[i])
            for(size_t k=0;k<lamps.size();++k) if(const float d=d2(c,lamps[k]); d<=nearest[k]) { nearest[k]=d; which[k]=int(i); }
    }
    uint64_t mask=0;
    for(const int i:which) if(i>=0) mask|=uint64_t(1)<<i;
    return mask;
}
std::vector<ModelLamp> model_lamps(const std::vector<LampModelPiece> &pieces,const std::vector<XMFLOAT3> &lamps,
    const std::vector<XMFLOAT3> &flames,const std::vector<XMFLOAT3> &lights) {
    constexpr float kMargin=0.1f,kAgree=0.3f,kLong=8.f,kAcross=3.2f,kSame=2.f,kOwn=4.f;
    constexpr size_t kCopies=3,kDarkEach=8;
    const auto d2=[](const XMFLOAT3 &a,const XMFLOAT3 &b) { const float x=a.x-b.x,y=a.y-b.y,z=a.z-b.z; return x*x+y*y+z*z; };
    const auto near_any=[&](const std::vector<XMFLOAT3> &list,const XMFLOAT3 &at,float reach) {
        return std::any_of(list.begin(),list.end(),[&](const XMFLOAT3 &p) { return d2(p,at)<=reach*reach; });
    };
    const auto axis=[](const LampModelPiece &p,int a) { return sqrtf(p.world.m[a][0]*p.world.m[a][0]+p.world.m[a][1]*p.world.m[a][1]+p.world.m[a][2]*p.world.m[a][2]); };
    const auto origin=[](const LampModelPiece &p) { return XMFLOAT3{p.world._41,p.world._42,p.world._43}; };
    std::map<std::string,std::vector<uint32_t>> models;   // the lamp-sized models: their copies (in order: the same lamps every time)
    for(uint32_t i=0;i<pieces.size();++i) {
        const auto &p=pieces[i];
        if(!p.model || !p.model[0]) continue;
        float side[3]{axis(p,0)*(p.hi.x-p.lo.x),axis(p,1)*(p.hi.y-p.lo.y),axis(p,2)*(p.hi.z-p.lo.z)};
        std::sort(side,side+3);
        if(side[0]>=0 && side[2]<=kLong && side[1]<=kAcross) models[p.model].push_back(i);
    }
    struct Held { uint32_t piece,lamp; XMFLOAT3 local; };
    struct Place { XMFLOAT3 local; std::vector<Held> holders; };
    std::vector<Held> held;
    std::vector<Place> places;
    std::vector<ModelLamp> out;
    for(const auto &[name,copies]:models) {
        if(copies.size()<=kCopies) continue;   // (3 copies lit and one dark at least)
        held.clear(); places.clear();
        for(const uint32_t i:copies) {   // the lit lamps each copy holds, where in the model
            const auto &p=pieces[i];
            const XMMATRIX world=XMLoadFloat4x4(&p.world);
            XMVECTOR det;
            const XMMATRIX inverse=XMMatrixInverse(&det,world);
            if(!(fabsf(XMVectorGetX(det))>1e-12f)) continue;
            const float m[3]{kMargin/axis(p,0),kMargin/axis(p,1),kMargin/axis(p,2)};
            const float fx=(std::max)(fabsf(p.lo.x),fabsf(p.hi.x))*axis(p,0),fy=(std::max)(fabsf(p.lo.y),fabsf(p.hi.y))*axis(p,1),
                fz=(std::max)(fabsf(p.lo.z),fabsf(p.hi.z))*axis(p,2),reach=kMargin+sqrtf(fx*fx+fy*fy+fz*fz);   // (its box's farthest corner)
            for(uint32_t k=0;k<lamps.size();++k) {
                if(d2(lamps[k],origin(p))>reach*reach) continue;
                XMFLOAT3 q; XMStoreFloat3(&q,XMVector3TransformCoord(XMLoadFloat3(&lamps[k]),inverse));
                if(q.x>=p.lo.x-m[0] && q.x<=p.hi.x+m[0] && q.y>=p.lo.y-m[1] && q.y<=p.hi.y+m[1] && q.z>=p.lo.z-m[2] && q.z<=p.hi.z+m[2])
                    held.push_back({i,k,q});
            }
        }
        size_t holding=0;   // (the copies holding any lit lamp)
        for(size_t k=0;k<held.size();++k) holding+=std::none_of(held.begin(),held.begin()+k,[&](const Held &x) { return x.piece==held[k].piece; });
        for(const Held &h:held) {   // the places of the model 3 copies or more hold a lamp at
            if(std::any_of(places.begin(),places.end(),[&](const Place &s) { return d2(s.local,h.local)<=kAgree*kAgree; })) continue;
            Place s{h.local,{}};
            for(const Held &g:held) if(d2(g.local,h.local)<=kAgree*kAgree &&
                std::none_of(s.holders.begin(),s.holders.end(),[&](const Held &x) { return x.piece==g.piece; })) s.holders.push_back(g);
            // ... more than half the copies holding a lamp anywhere in it (a box the game drops around this and that, a
            // table or a wall, holds lamps all over), and at most 8 copies without one for each with (a column or pole
            // placed 200 times, 3 of them with a lamp by them; a lamp's model: Gusgen Mines' 282 lamps, 112 lit).
            if(s.holders.size()>=kCopies && 2*s.holders.size()>holding && copies.size()-s.holders.size()<=kDarkEach*s.holders.size())
                places.push_back(std::move(s));
        }
        for(const uint32_t i:copies) for(const Place &s:places) {   // the copies dark there
            if(std::any_of(s.holders.begin(),s.holders.end(),[&](const Held &x) { return x.piece==i; })) continue;
            XMFLOAT3 at; XMStoreFloat3(&at,XMVector3TransformCoord(XMLoadFloat3(&s.local),XMLoadFloat4x4(&pieces[i].world)));
            if(!std::isfinite(at.x+at.y+at.z) || near_any(flames,at,kSame) || near_any(lights,at,kOwn) ||
                std::any_of(out.begin(),out.end(),[&](const ModelLamp &l) { return d2(l.at,at)<=kSame*kSame; })) continue;
            const Held *twin=&s.holders[0];
            for(const Held &x:s.holders) if(d2(origin(pieces[x.piece]),origin(pieces[i]))<d2(origin(pieces[twin->piece]),origin(pieces[i]))) twin=&x;
            out.push_back({i,twin->lamp,twin->piece,at});
        }
    }
    return out;
}
bool lamp_copy_place(const XMFLOAT4X4 &lit,const XMFLOAT4X4 &dark,const XMFLOAT3 &at,XMFLOAT3 &out) {
    XMVECTOR det;
    const XMMATRIX back=XMMatrixInverse(&det,XMLoadFloat4x4(&lit));
    if(!(fabsf(XMVectorGetX(det))>1e-12f)) return false;
    XMStoreFloat3(&out,XMVector3TransformCoord(XMVector3TransformCoord(XMLoadFloat3(&at),back),XMLoadFloat4x4(&dark)));
    return std::isfinite(out.x+out.y+out.z);
}
bool moved_draw_world(const XMFLOAT4X4 &world,const XMFLOAT4X4 &view,const XMFLOAT4X4 &camera,const XMFLOAT3 &offset,XMFLOAT4X4 &out) {
    XMVECTOR det;
    const XMMATRIX v=XMLoadFloat4x4(&view),back=XMMatrixInverse(&det,v);
    if(!(fabsf(XMVectorGetX(det))>1e-12f)) return false;
    // (in the view's space the place moves by the offset turned as the camera turns the world: then back out of the view)
    const XMVECTOR seen=XMVector3TransformNormal(XMLoadFloat3(&offset),XMLoadFloat4x4(&camera));
    XMStoreFloat4x4(&out,XMLoadFloat4x4(&world)*v*XMMatrixTranslationFromVector(seen)*back);
    return true;
}
bool unpushed_card(const XMFLOAT4X4 &built,const XMFLOAT3 &centre,bool flip,float cutoff,XMFLOAT4X4 &out) {
    // (the push: depth to -cutoff, x, y, width and height times cutoff/depth, y turned over)
    const float d=centre.z;
    if(!(cutoff>0) || !(fabsf(d)<cutoff) || d==0 || !(fabsf(built._43+cutoff)<=cutoff*1e-3f)) return false;
    const float s=cutoff/d;
    out=built; out._11/=s; out._22/=s;
    out._41=centre.x; out._42=flip?-centre.y:centre.y; out._43=flip?-d:d;
    return true;
}
bool card_draw_world(const XMFLOAT4X4 &world,const XMFLOAT4X4 &built,const XMFLOAT4X4 &card,XMFLOAT4X4 &out) {
    if(!memcmp(&world,&built,sizeof world)) { out=card; return true; }   // (the card's own draw: a flat card has no inverse)
    XMVECTOR det;
    const XMMATRIX back=XMMatrixInverse(&det,XMLoadFloat4x4(&built));
    if(!(fabsf(XMVectorGetX(det))>1e-12f)) return false;
    XMStoreFloat4x4(&out,XMLoadFloat4x4(&world)*back*XMLoadFloat4x4(&card));
    return true;
}
bool ball_in_view(const XMFLOAT3 &at,float reach,const XMFLOAT4X4 &view,const XMFLOAT4X4 &projection) {
    if(fabsf(projection._34)!=1.f) return true;
    XMFLOAT4 c;   // (w: the distance ahead of the camera; a side of the view is the plane x = w, its normal (_11, _31 + _34))
    XMStoreFloat4(&c,XMVector4Transform(XMVectorSetW(XMVector3TransformCoord(XMLoadFloat3(&at),XMLoadFloat4x4(&view)),1.f),XMLoadFloat4x4(&projection)));
    const float x=reach*(fabsf(projection._11)+fabsf(projection._31)+1.f),y=reach*(fabsf(projection._22)+fabsf(projection._32)+1.f);
    return c.w>-reach && c.x-c.w<=x && -c.x-c.w<=x && c.y-c.w<=y && -c.y-c.w<=y;
}
namespace {
int64_t lamp_cell(float v) { return int64_t(std::floor(v*8.f)); }
uint64_t lamp_key(int64_t x,int64_t y,int64_t z) { return uint64_t(x&0x1fffff)|uint64_t(y&0x1fffff)<<21|uint64_t(z&0x1fffff)<<42; }
}
void SceneRegistry::lamp_places_fresh() const {
    const auto &flames=lamps->flames();
    if(lamp_places_version==lamps->flames_version() && lamp_places_size==flames.size()) return;   // (the list shows only once confirmed)
    lamp_places_version=lamps->flames_version();
    // A new version is mostly a lamp run for the first time: the places are the same, and what was found from them stands.
    uint64_t hash=1469598103934665603ull;
    for(const auto &f:flames) for(const float v:{f.at.x,f.at.y,f.at.z}) { uint32_t bits; memcpy(&bits,&v,4); hash=(hash^bits)*1099511628211ull; }
    if(hash==lamp_places_hash && lamp_places_size==flames.size()) return;
    lamp_places_hash=hash; lamp_places_size=flames.size(); ++lamp_places_stamp; lamp_places.clear();
    for(uint32_t i=0;i<flames.size();++i) lamp_places.emplace(lamp_key(lamp_cell(flames[i].at.x),lamp_cell(flames[i].at.y),lamp_cell(flames[i].at.z)),i);
}
void SceneRegistry::set_model_lamp_places(const std::vector<XMFLOAT3> &places) {
    if(places.size()==model_lamp_places.size() && (places.empty() || !memcmp(places.data(),model_lamp_places.data(),places.size()*sizeof(XMFLOAT3)))) return;
    model_lamp_places=places; ++lamp_places_stamp;
}
uint64_t SceneRegistry::lamp_glass(const SceneObject &o,const SceneryAsset &asset) const {
    if(!lamp_glass_on || !lamps || o.moving) return 0;
    lamp_places_fresh();
    const float lx=o.world._41-glass_log_at.x,ly=o.world._42-glass_log_at.y,lz=o.world._43-glass_log_at.z;
    const bool log_now=glass_log_stamp && o.glass_logged!=glass_log_stamp && lx*lx+ly*ly+lz*lz<=20.f*20.f;
    if(log_now) o.glass_logged=glass_log_stamp;
    else if(o.glass_version==lamp_places_stamp && o.glass_asset==&asset) return o.glass_mask;
    o.glass_version=lamp_places_stamp; o.glass_asset=&asset; o.glass_mask=0;
    const auto &flames=lamps->flames();
    const auto world=XMLoadFloat4x4(&o.world);
    XMFLOAT3 lo{FLT_MAX,FLT_MAX,FLT_MAX},hi{-FLT_MAX,-FLT_MAX,-FLT_MAX};
    for(unsigned c=0;c<8;++c) {
        const XMFLOAT3 q{c&1?asset.bounds.max.x:asset.bounds.min.x,c&2?asset.bounds.max.y:asset.bounds.min.y,c&4?asset.bounds.max.z:asset.bounds.min.z};
        XMFLOAT3 w; XMStoreFloat3(&w,XMVector3TransformCoord(XMLoadFloat3(&q),world));
        lo={(std::min)(lo.x,w.x),(std::min)(lo.y,w.y),(std::min)(lo.z,w.z)}; hi={(std::max)(hi.x,w.x),(std::max)(hi.y,w.y),(std::max)(hi.z,w.z)};
    }
    constexpr float kLocal=1.5f;
    std::vector<XMFLOAT3> near_lamps;
    const auto within=[&](const XMFLOAT3 &a) { return a.x>=lo.x-kLocal && a.x<=hi.x+kLocal && a.y>=lo.y-kLocal && a.y<=hi.y+kLocal && a.z>=lo.z-kLocal && a.z<=hi.z+kLocal; };
    for(const auto &f:flames) if(within(f.at)) near_lamps.push_back(f.at);
    for(const auto &a:model_lamp_places) if(within(a)) near_lamps.push_back(a);   // (a dark copy's lamp of ours: its glass too)
    if(near_lamps.empty()) return 0;
    std::vector<std::vector<XMFLOAT3>> corners((std::min)(asset.surfaces.size(),size_t(64)));
    for(size_t i=0;i<corners.size();++i) {
        corners[i].reserve(asset.surfaces[i].vertices.size());
        for(const auto &v:asset.surfaces[i].vertices) { XMFLOAT3 w; XMStoreFloat3(&w,XMVector3TransformCoord(XMLoadFloat3(&v.position),world)); corners[i].push_back(w); }
    }
    o.glass_mask=lamp_glass_surfaces(corners,near_lamps);
    if(log_now) {   // (the glass log: what each surface near a flame is, from that flame, and whether it was taken)
        log("native: lamp glass: piece %s at %.2f %.2f %.2f: %zu surfaces, %zu flames within reach, glass mask 0x%llx",asset.name,
            o.world._41,o.world._42,o.world._43,corners.size(),near_lamps.size(),static_cast<unsigned long long>(o.glass_mask));
        for(size_t i=0;i<corners.size();++i) {
            if(corners[i].empty()) continue;
            size_t k_near=0; float best=FLT_MAX;
            for(size_t k=0;k<near_lamps.size();++k) for(const auto &c:corners[i]) {
                const float x=c.x-near_lamps[k].x,y=c.y-near_lamps[k].y,z=c.z-near_lamps[k].z,d=x*x+y*y+z*z;
                if(d<best) { best=d; k_near=k; }
            }
            if(best>kLocal*kLocal) continue;
            const XMFLOAT3 &f=near_lamps[k_near];
            XMFLOAT3 a{FLT_MAX,FLT_MAX,FLT_MAX},b{-FLT_MAX,-FLT_MAX,-FLT_MAX};
            for(const auto &c:corners[i]) { a={(std::min)(a.x,c.x-f.x),(std::min)(a.y,c.y-f.y),(std::min)(a.z,c.z-f.z)}; b={(std::max)(b.x,c.x-f.x),(std::max)(b.y,c.y-f.y),(std::max)(b.z,c.z-f.z)}; }
            log("native: lamp glass:   surface %zu: %zu vertices%s, box from flame %zu x %.2f..%.2f y %.2f..%.2f z %.2f..%.2f, nearest %.2f%s",
                i,corners[i].size(),asset.surfaces[i].blend ? " (blended)" : "",k_near,a.x,b.x,a.y,b.y,a.z,b.z,sqrtf(best),
                (o.glass_mask>>i)&1 ? ", GLASS" : "");
        }
    }
    return o.glass_mask;
}
bool SceneRegistry::lamp_piece_live(const SceneObject &o) const {
    if(!lamps) return false;
    const auto &flames=lamps->flames();
    lamp_places_fresh();
    if(o.lamp_version!=lamp_places_stamp) {   // the flame at this piece's place, to 0.05 units (a cell's neighbours too)
        o.lamp_version=lamp_places_stamp; o.lamp_flame=-1;
        const auto x=lamp_cell(o.view_origin.x),y=lamp_cell(o.view_origin.y),z=lamp_cell(o.view_origin.z);
        for(int64_t i=-1;i<=1 && o.lamp_flame<0;++i) for(int64_t j=-1;j<=1 && o.lamp_flame<0;++j) for(int64_t k=-1;k<=1 && o.lamp_flame<0;++k) {
            const auto [first,last]=lamp_places.equal_range(lamp_key(x+i,y+j,z+k));
            for(auto it=first;it!=last;++it) {
                const auto &a=flames[it->second].at;
                const float dx=a.x-o.view_origin.x,dy=a.y-o.view_origin.y,dz=a.z-o.view_origin.z;
                if(dx*dx+dy*dy+dz*dz<0.0025f) { o.lamp_flame=int32_t(it->second); break; }
            }
        }
    }
    return o.lamp_flame>=0 && size_t(o.lamp_flame)<flames.size() && flames[size_t(o.lamp_flame)].seen_frame+2>=frame;
}
bool SceneRegistry::view_admits_distance(const SceneObject &o,const XMFLOAT3 &eye,float &limit) const {
    limit=FLT_MAX;
    if(!view_requested || o.view_pool==UINT32_MAX) return true;
    const float own=o.view_distance_squared*view_distance_scale;   // as view_admits and scene_view_admits weigh it
    limit=o.view_own_distance && (o.admission!=SceneryAdmission::Fixed || own<view_general_distance)?own:view_general_distance;
    return view_admits(o,0,eye);
}
void SceneRegistry::record_view_selection(const SceneObject &o,unsigned view) const {
    if(!view_requested || !view_ready || view>2 || o.view_pool>=pools.size()) return;
    const auto index=(o.view_pool?pools[0].count:0)+o.view_index;
    auto &selected=view?view_eye_drawn[view-1]:view_owned_drawn;
    if(index<selected.size())selected[index]=1;
}
#ifdef XI12_SCENE_DEBUG
void SceneRegistry::record_view_stage(const SceneObject &o,uint8_t stage) const {
    if(!view_compare || o.view_pool>=pools.size()) return;
    const auto index=(o.view_pool?pools[0].count:0)+o.view_index;
    if(index<view_owned_stage.size()) view_owned_stage[index]=stage;
}
#endif
bool SceneRegistry::selected_for_view(const SceneObject &o,unsigned view) const {
    if(!view_requested) return true;
    if(!view_ready || view>2 || o.view_pool>=pools.size()) return false;
    const auto index=(o.view_pool?pools[0].count:0)+o.view_index;
    const auto &selected=view?view_eye_drawn[view-1]:view_owned_drawn;
    if(index<selected.size() && selected[index]!=0) return true;
    // Not visited piece by piece (its whole cell lay outside the view): decided all the same when the view's rules
    // admit it and it lies wholly outside, as a visited piece outside the view is.
#ifdef XI12_SCENE_DEBUG
    if(keep_outside) return false;
#endif
    if(!view_clip_ready[view]) return false;
    const auto &eye=view?view_eye[view-1]:view_main_eye;
    if(!view_admits(o,view?view_eye_list[view-1]:view_main_list,eye)) return false;
    const auto lod=this->lod(o,eye); if(lod>=3) return false;
    const auto &asset=o.lods[lod]; if(!asset || !asset->covered || asset->empty || asset->surfaces.empty()) return false;
    const auto poses=asset->surfaces.front().poses.size();
    if(poses && scenery_pose(unsigned(poses),wind_phase(o))==UINT_MAX) return false;
    XMFLOAT4X4 clip; XMStoreFloat4x4(&clip,XMLoadFloat4x4(&o.world)*XMLoadFloat4x4(&view_clip[view]));
    return !scenery_visible(asset->bounds,clip);
}
#ifdef XI12_SCENE_DEBUG
void SceneRegistry::compare_native_instance(uintptr_t p) {
    if(!view_compare) return;
    for(unsigned n=0;n<pools.size();++n) {const auto &pool=pools[n];
        if(p>=pool.placements && p-pool.placements<uintptr_t(pool.count)*layout.placement_step && (p-pool.placements)%layout.placement_step==0) {
            const auto index=(n?pools[0].count:0)+(p-pool.placements)/layout.placement_step;
            if(index<view_native_visited.size()) view_native_visited[index]=1;return;
        }
    }
}
void SceneRegistry::compare_native_draw(uintptr_t p,bool fallback) {
    if(!view_compare || !view_ready || view_native_drawn.size()!=size_t(pools[0].count)+pools[1].count) return;
    for(unsigned n=0;n<pools.size();++n) {const auto &pool=pools[n];
        if(p>=pool.placements && p-pool.placements<uintptr_t(pool.count)*layout.placement_step && (p-pool.placements)%layout.placement_step==0) {
            const auto index=(n?pools[0].count:0)+(p-pool.placements)/layout.placement_step;
            view_native_drawn[index]=1;if(fallback)view_native_fallback[index]=1;return;
        }
    }
}
void SceneRegistry::compare_view() {
    if(!view_compare || !view_requested || !view_ready) return;
    const float dx=view_native_eye.x-view_compare_eye.x,dy=view_native_eye.y-view_compare_eye.y,dz=view_native_eye.z-view_compare_eye.z;
    if(view_compare_frame!=UINT64_MAX && frame-view_compare_frame<15 && view_native_list==view_compare_list && dx*dx+dy*dy+dz*dz<.25f) return;
    view_compare_frame=frame;view_compare_list=view_native_list;view_compare_eye=view_native_eye;
    static unsigned audit_logs=0;
    if(audit_logs++<8) log("native: M1 audit compare frame=%llu registry=%p native_instances=%u native_api=%u owned_visits=%u",frame,this,view_native_instances,view_native_api_visits,view_owned_selection_visits);
    std::vector<uint8_t> native;
    const auto &pool=pools[0];
    const bool readable=scene_view_native_members(view_has_lists?view_native_list:0,pool.placements,pool.count,layout.placement_step,native);
    const auto result=scene_view_query(view_grid,view_native_eye);
    const auto owned_source=result.list?view_grid.lists[result.list-1].source:0;
    const auto main_source=view_main_list?view_grid.lists[view_main_list-1].source:0;
    unsigned game_count=0,owned_count=0,game_draw_count=0,owned_draw_count=0,game_draw_only_fallback=0,game_draw_outside_policy=0,game_visit_count=0,game_visit_outside_policy=0,policy_not_visited=0;
    std::vector<uint32_t> game_only,owned_only,game_draw_only,owned_draw_only;
    if(readable) for(unsigned n=0;n<pools.size();++n) for(uint32_t i=0;i<pools[n].count;++i) {
        const auto p=pools[n].placements+uintptr_t(i)*layout.placement_step;const uint32_t index=(n?pool.count:0)+i;
        if(rd<uint8_t>(p+layout.placement_active)<=1) continue;
        const auto origin=rd<XMFLOAT3>(p+view_layout.placement_position);
        const auto own=rd<uint8_t>(p+view_layout.own_flag)!=0;
        const auto limit=rd<float>(p+view_layout.own_distance);
        const float x=origin.x-view_native_eye.x,y=origin.y-view_native_eye.y,z=origin.z-view_native_eye.z;
        const bool distance=x*x+y*y+z*z<=(own?limit*view_distance_scale:view_general_distance);
        const bool game=(n || native[i]) && distance;
        const bool selected=scene_view_admits(view_grid,!n && view_has_lists?result.list:0,i,own,limit,view_distance_scale,view_general_distance,view_native_eye,origin);
        game_count+=game;owned_count+=selected;
        if(game && !selected)game_only.push_back(index);
        if(selected && !game)owned_only.push_back(index);
        const bool game_draw=view_native_drawn[index]!=0,owned_draw=view_owned_drawn[index]!=0;
        game_draw_count+=game_draw;owned_draw_count+=owned_draw;
        if(game_draw && !selected)++game_draw_outside_policy;
        const bool visited=index<view_native_visited.size() && view_native_visited[index]!=0;
        game_visit_count+=visited;game_visit_outside_policy+=visited && !selected;policy_not_visited+=selected && !visited;
        if(game_draw && !owned_draw){game_draw_only.push_back(index);game_draw_only_fallback+=view_native_fallback[index]!=0;}
        if(owned_draw && !game_draw)owned_draw_only.push_back(index);
    }
    FILE *f=_wfopen(view_compare_path.c_str(),L"a+");if(!f)return;
    fseek(f,0,SEEK_END);
    if(ftell(f)==0) fprintf(f,"frame,epoch,native_x,native_y,native_z,main_x,main_y,main_z,native_list,owned_at_native,owned_at_main,K,D,lists_enabled,pool0_count,native_policy_count,owned_policy_count,native_only_count,owned_only_count,native_only_indices,owned_only_indices,native_draw_api_count,owned_selected_count,native_draw_only_count,owned_selected_only_count,native_draw_only_indices,owned_selected_only_indices,native_draw_only_fallback_count,native_instance_visits,native_api_visits,owned_selection_visits,status,native_draw_only_stages,native_draw_outside_policy,native_visit_count,native_visit_outside_policy,policy_not_visited\n");
    fprintf(f,"%llu,%llu,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%u,%u,%u,%.9g,%.9g,%u,%u,%u,%u,%zu,%zu,\"",frame,epoch,view_native_eye.x,view_native_eye.y,view_native_eye.z,view_main_eye.x,view_main_eye.y,view_main_eye.z,unsigned(view_native_list),unsigned(owned_source),unsigned(main_source),view_distance_scale,view_general_distance,unsigned(view_has_lists),pool.count,game_count,owned_count,game_only.size(),owned_only.size());
    for(size_t i=0;i<game_only.size();++i) fprintf(f,"%s%u",i?";":"",game_only[i]);
    fprintf(f,"\",\"");for(size_t i=0;i<owned_only.size();++i) fprintf(f,"%s%u",i?";":"",owned_only[i]);
    fprintf(f,"\",%u,%u,%zu,%zu,\"",game_draw_count,owned_draw_count,game_draw_only.size(),owned_draw_only.size());
    for(size_t i=0;i<game_draw_only.size();++i)fprintf(f,"%s%u",i?";":"",game_draw_only[i]);
    fprintf(f,"\",\"");for(size_t i=0;i<owned_draw_only.size();++i)fprintf(f,"%s%u",i?";":"",owned_draw_only[i]);
    fprintf(f,"\",%u,%u,%u,%u,%s,\"",game_draw_only_fallback,view_native_instances,view_native_api_visits,view_owned_selection_visits,readable?"compared":"native_list_unreadable");
    unsigned stages[7]{};for(auto i:game_draw_only) if(i<view_owned_stage.size() && view_owned_stage[i]<7) ++stages[view_owned_stage[i]];
    for(unsigned i=0;i<7;++i)fprintf(f,"%s%u",i?";":"",stages[i]);
    fprintf(f,"\",%u,%u,%u,%u\n",game_draw_outside_policy,game_visit_count,game_visit_outside_policy,policy_not_visited);fclose(f);
}
#endif
// The frame's read of the game's scene reads its memory unchecked, and a model or placement the game frees in the middle of
// a change can be met before a full pass lets it go (crashes in Escha - Zi'Tah and Rolanberry). A fault
// there drops our scene instead of taking the game down; it is read anew from the game's own lists the next frame.
// So does a read the 32-bit game has no memory left for (its copies of the models' vertices).
static bool scene_read_whole(SceneRegistry &registry, const ZoneLight *light, uint64_t frame) {
    try { registry.begin(light, frame); return true; }
    catch (const std::bad_alloc &) { return false; }
}
static const char *scene_read(SceneRegistry &registry, const ZoneLight *light, uint64_t frame) {
    __try { return scene_read_whole(registry, light, frame) ? nullptr : "had no memory left"; }
    __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { return "met memory the game had freed"; }
}
bool SceneRegistry::begin_guarded(const ZoneLight *light, uint64_t current_frame) {
    if (current_frame < read_retry) return false;
    const char *fault = scene_read(*this, light, current_frame);
    if (!fault) { read_run = 0; return true; }
    ++read_faults;
    // One fault is read anew the next frame. Faults in a row wait longer each time (2, 4 ... 32 frames): the piece the
    // game freed can stay in its lists for seconds, and a whole zone read every frame until then is a frozen game.
    read_retry = current_frame + (1ull << (std::min)(read_run++, 5u));
    if (read_faults <= 8 || read_faults % 600 == 0)
        log("native: the scene read %s (frame %llu, %u so far): the scene is read anew at frame %llu", fault, current_frame, read_faults, read_retry);
    clear();
    return false;
}
void SceneRegistry::begin(const ZoneLight *light, uint64_t current_frame) {
    frame = current_frame; ++snapshot;
    if (!light || !light->player || !layout.placement_step) { if (in_world) clear(); return; }
    auto current = world_caster_pools(light->renderer, layout);
    // A mode-3 pool is drawn by the game through the moving-zone transform (ride zones: the world outside the vessel).
    // With that transform's offset discovered it is registered too, every piece placed by placement x transform.
    std::array<bool, 2> moving{};
    if (moving_transform && moving_validated > 0) for (unsigned n = 0; n < current.size(); ++n) {
        const auto base = light->renderer + n * layout.pool_step;
        if (rd<uint32_t>(base + layout.pool_mode) != 3) continue;
        current[n].placements = rd<uintptr_t>(base + layout.pool_data); current[n].count = rd<uint32_t>(base + layout.pool_count);
        moving[n] = current[n].placements && current[n].count;
        if (!moving[n]) current[n] = {};
    }
    if (moving[0] || moving[1]) moving_world = rd<XMFLOAT4X4>(light->renderer + moving_transform);
    if (in_world && renderer == light->renderer && pools[0] == current[0] && pools[0].placements && pool_moving == moving &&
        !(pools[1] == current[1])) {
        // A town's sub-area swap: the game replaces the second pool (in two changes: the old part out, the new part
        // in) and runs its state pass. The zone pool, its models, the characters and the epoch stay; only the old
        // part's pieces are retired here, and the full pass below reads the new part's and the states the game
        // rewrote. Starting a new scene here was a half-second freeze at each sub-area boundary (Lower Jeuno).
        const auto old = pools[1];
        size_t retired = 0;
        for (auto i = objects.begin(); i != objects.end();) {
            const auto p = i->second.producer;
            const bool part = i->second.family != SceneFamily::Actor && i->second.family != SceneFamily::Transport &&
                p >= old.placements && p - old.placements < uintptr_t(old.count) * layout.placement_step;
            if (part) { ++retired; i = objects.erase(i); } else ++i;
        }
        retirements += retired;
        // The lists of object pointers are rebuilt by the full pass; the lamps' game objects of the old part are gone.
        slots.clear(); dynamic.clear(); lit.clear(); toggled.clear();
        pools = current; ++pool_generation; grid_epoch = UINT64_MAX; prune_surface_assets = true;
        if (caster_copies) assets.clear();   // keyed by model address: the new part's models can reuse the old part's
        log("native: scene registry sub-area swap frame=%llu epoch=%llu second pool %u -> %u pieces, %zu retired, %zu kept",
            frame, epoch, old.count, current[1].count, retired, objects.size());
    } else if (!in_world || renderer != light->renderer || pools != current || pool_moving != moving) {
        clear(); renderer = light->renderer; pools = current; pool_moving = moving; in_world = true;
        log("native: scene registry epoch=%llu new owned scene", epoch);
        // The game in a zone with none of its scenery loaded (issue 26: from one zone change on, every zone stayed empty
        // until a restart). Its pools as the game holds them, whatever their mode; the address space shows whether the
        // 32-bit game had room left for a zone's data.
        if (!rd<uint32_t>(renderer + layout.pool_count) && !rd<uint32_t>(renderer + layout.pool_step + layout.pool_count)) {
            empty_zone_since = GetTickCount64();   // (said on the screen once it lasts: see look_values)
            MEMORYSTATUSEX m{}; m.dwLength = sizeof m; GlobalMemoryStatusEx(&m);
            log("native: scene registry epoch=%llu: the game is in a zone with no scenery loaded (both of its scenery pools empty); "
                "its address space: %llu of %llu MB free, the largest free stretch %llu MB", epoch,
                m.ullAvailVirtual >> 20, m.ullTotalVirtual >> 20, static_cast<unsigned long long>(largest_free_block() >> 20));
        }
#ifdef XI12_SCENE_DEBUG
        // Ride-zone diagnosis: both pools as the game holds them, including a mode-3 pool the registry leaves out.
        for (unsigned p = 0; p < 2; ++p) {
            const auto base = renderer + p * layout.pool_step;
            log("native: ride diag epoch=%llu pool %u mode=%u count=%u data=%08x registered=%u", epoch, p, rd<uint32_t>(base + layout.pool_mode),
                rd<uint32_t>(base + layout.pool_count), unsigned(rd<uintptr_t>(base + layout.pool_data)), pools[p].count);
        }
#endif
    }
    if(view_requested && view_layout.collision_owner) {
        const auto owner=renderer+view_layout.collision_owner;
        const char *refresh_reason=nullptr, *view_failure="unknown";
        if(!water_wanted && water_read) { water_map={}; water_read=false; ++water_generation; }
        const bool water_due=view_ready && water_wanted && !water_read;
        if(water_due) refresh_reason="Water (Trial) switched on: the zone's water is read";
        if(!view_distance_only && (!view_ready || water_due || !scene_view_refresh(owner,view_layout,view_grid,&refresh_reason))) {
            if(view_ready && refresh_reason) log("native: M1 view snapshot refresh epoch=%llu reason=%s",epoch,refresh_reason);
            LARGE_INTEGER view_started; QueryPerformanceCounter(&view_started);
            // Ride zones (airship, ship): the zone's world pool is the moving one (mode 3) and the vessel's own pieces
            // are in pool 1. The game selects both by distance only (the moving pieces from their transformed origin);
            // there is no camera-list grid to snapshot, so our view selects by distance too: empty grid, no lists.
            if(rd<uint32_t>(renderer+layout.pool_mode)==3) {
                view_grid={}; view_ready=true; view_distance_only=true;
                log("native: M1 view epoch=%llu distance-only selection (moving-zone ride: pool 0 mode 3 %s, pool 1 %u pieces)",epoch,
                    pool_moving[0]?"registered":"left to the game",pools[1].count);
            } else view_ready=scene_view_snapshot(owner,view_layout,pools[0].placements,pools[0].count,layout.placement_step,view_grid,&view_failure);
            // The zone's water map, from the snapshot's water faces (kept only as the map), while it is wanted.
            water_read=view_ready && water_wanted;
            water_map=water_read ? water_map_build(view_grid.water) : WaterMap{}; ++water_generation;
            if(view_ready && !view_distance_only) {
                if(!view_grid.water_known) log("native: water: the zone's water is not read (the collision objects are not laid out as the zone file's); the game's own stays");
                else if(!water_read && !view_grid.water.empty()) log("native: water: %zu water faces in this zone; their map is made with Water (Trial) on",view_grid.water.size());
                else if(water_map.empty()) log("native: water: %zu water faces in this zone, no map%s",view_grid.water.size(),view_grid.water.empty() ? "" : " (they span too far)");
                else log("native: water: the zone's water map: %u water faces at %u levels (the first at %.2f) over %d x %d units from %.0f %.0f; "
                         "%u squares without a level of their own took the level of the water beside them; %u squares hold a higher water over the lower",
                         water_map.faces,water_map.levels,view_grid.water.front().level,water_map.width,water_map.height,water_map.origin_x,
                         water_map.origin_z,water_map.taken,water_map.stacked);
            }
            view_grid.water.clear(); view_grid.water.shrink_to_fit();
            if(view_ready) log("native: M1 view snapshot epoch=%llu cells=%zu objects=%zu geometries=%zu collision_pairs=%zu lists=%zu ms=%.2f",epoch,size_t(view_grid.width)*view_grid.height,view_grid.objects.size(),view_grid.geometries.size(),view_grid.collisions.size(),view_grid.lists.size(),qpc_ms_since(view_started));
            // (once per scene: the snapshot is retried every frame, and its success is logged as usual)
            if(!view_ready && !view_error_logged) {log("native: M1 view selection unavailable for epoch=%llu: %s (zone pools %u and %u pieces); original path retained",
                epoch,view_failure,pools[0].count,pools[1].count);view_error_logged=true;}
        }
        if(view_ready) {
            view_has_lists=!view_distance_only && rd<uint32_t>(renderer+layout.pool_data-view_layout.pool_data_field+view_layout.pool_list_count_field)!=0;
            view_distance_scale=rd<float>(renderer+view_layout.distance_scale);
            view_general_distance=rd<float>(renderer+view_layout.general_distance);
            view_native_list=rd<uintptr_t>(renderer+view_layout.selected_list);
            view_native_eye=rd<XMFLOAT3>(renderer+view_layout.camera_position);
            if(!std::isfinite(view_distance_scale) || view_distance_scale<0 || !std::isfinite(view_general_distance) || view_general_distance<0 || !finite(view_native_eye)) view_ready=false;
        }
    }
    if(view_requested && view_audit_frame!=frame) {
        view_audit_frame=frame;const auto count=size_t(pools[0].count)+pools[1].count;
        view_owned_drawn.assign(count,0);view_eye_drawn[0].assign(count,0);view_eye_drawn[1].assign(count,0);
        view_clip_ready[0]=view_clip_ready[1]=view_clip_ready[2]=false;
#ifdef XI12_SCENE_DEBUG
        if(view_compare) {view_native_drawn.assign(count,0);view_native_fallback.assign(count,0);view_native_instances=view_native_api_visits=view_owned_selection_visits=0;
            view_owned_stage.assign(count,0);view_native_visited.assign(count,0);
        }
#endif
    }
    // A full pass reads every placement. Between full passes only what the game can change is re-read: the game
    // rewrites placement states only in its state pass, which runs on every zone load and building interior load
    // (counted where it is called), and moves only door and lift parts (the fixed list).
    bool full = !incremental || grid_epoch != epoch || grid_view_ready != view_ready;
    // Interior models can publish geometry before their texture bindings finish.
    // Watch only unresolved slots retained at admission, once per snapshot.
    // A completed binding causes one reread; resolved slots leave the list.
    if(!full && !pending_texture_slots.empty()) {
#ifdef XI12_SCENE_DEBUG
        LARGE_INTEGER start, end;
        QueryPerformanceCounter(&start);
#endif
        const bool completed=std::any_of(pending_texture_slots.begin(),pending_texture_slots.end(),
            [&](uintptr_t slot){return scenery_texture_ready(slot,layout);});
#ifdef XI12_SCENE_DEBUG
        QueryPerformanceCounter(&end);
        texture_check_ticks+=end.QuadPart-start.QuadPart;
        texture_check_max=(std::max)(texture_check_max,end.QuadPart-start.QuadPart);
        texture_check_slots+=pending_texture_slots.size();
        if(++texture_check_samples==600) {
            LARGE_INTEGER frequency; QueryPerformanceFrequency(&frequency);
            log("native: texture completion checks epoch=%llu pending=%zu average_slots=%.1f samples=600 average_us=%.3f max_us=%.3f",
                epoch,pending_texture_slots.size(),double(texture_check_slots)/600,
                1e6*double(texture_check_ticks)/600/double(frequency.QuadPart),1e6*double(texture_check_max)/double(frequency.QuadPart));
            texture_check_ticks=texture_check_max=0;texture_check_samples=texture_check_slots=0;
        }
#endif
        if(completed) {
            // Only the waiting models' texture bindings changed: the same models, rebound in place (their graphics-
            // memory copies and every placement stay). A model whose parts changed too is read again by a full pass.
            unsigned updated=0; bool reread=false;
            for(const auto &model:texture_waits) {
                if(std::none_of(model->pending_texture_slots.begin(),model->pending_texture_slots.end(),
                    [&](uintptr_t slot){return scenery_texture_ready(slot,layout);})) continue;
                uint64_t textures=0;
                const auto revision=scenery_asset_revision_guarded(model->source,layout,scenery_layout,textures,model->plain_stream);
                if(same_model(*model,revision,textures)) ++updated; else reread=true;
            }
            texture_waits.erase(std::remove_if(texture_waits.begin(),texture_waits.end(),
                [](const auto &model){return model->pending_texture_slots.empty();}),texture_waits.end());
            pending_texture_slots.clear();
            for(const auto &model:texture_waits)
                pending_texture_slots.insert(pending_texture_slots.end(),model->pending_texture_slots.begin(),model->pending_texture_slots.end());
            if(reread) full=true;
            log("native: scenery texture completion frame=%llu models_rebound=%u still_pending=%zu%s",frame,updated,
                pending_texture_slots.size(),reread?" (a model changed shape: full pass)":"");
        }
    }
    if (incremental) {
        const auto key = scene_state_passes.load(std::memory_order_acquire);
        if (!state_key_ready || key != state_key) { full = true; state_key = key; state_key_ready = true; }
    }
    // shortcut: eyes inherit this draw-order-dependent snapshot until M2 owns lamp sources; main stays original.
    for(unsigned i=0;i<4;++i)
        inherited_light_ready[i]=read_inherited_scenery_light(renderer,i,scenery_layout,input_layout,inherited_lights[i],inherited_light_active[i]);
    if(scenery_layout.pool_light_table) for(unsigned i=0;i<pools.size();++i)
        local_light_tables[i]=pools[i].count?rd<uintptr_t>(renderer+i*layout.pool_step+scenery_layout.pool_light_table):0;
    if(lamps) lamps->begin(pool_generation,frame,local_light_tables,scenery_layout,input_layout);
    actors.clear();
    LARGE_INTEGER pass_started; QueryPerformanceCounter(&pass_started);
    if (full) full_pass(*light);
    else {
        // Area light changes with the time of day and lamps flicker: both are inputs, re-read every frame. The area
        // records stay in place, so each placement's area_input pointer stays valid.
        local_inputs.clear(); ++local_generation;
        for (const auto a : areas) area_inputs[a] = read_scenery_inputs(renderer, a, input_layout);
        for (auto *o : lit) resolve_lights(*o, o->producer);
        dynamic.clear();
        fixed_pass(*light);
        for (const auto p : toggled) {
            auto *o = rd<uint8_t>(p + layout.placement_active) > 1 ? placement(rd<int16_t>(p + layout.placement_alpha_mode) == 1 ? SceneFamily::Wind : SceneFamily::Scenery, p, true) : dormant_placement(p);
            o->dynamic = true;
            if (o->listed != snapshot) { o->listed = snapshot; dynamic.push_back(o); }
        }
    }
    moving_pass();
    transport_pass();
    scan_actors();
#ifdef XI12_SCENE_DEBUG
    // The frame's draws use this first scan (the eyes right after it, at the start of the game's scene; the main
    // view at the game's own body draws). The debug view scans again at present, after the game may already have
    // hidden someone for the next frame (a cutscene's bystanders); the dump keeps both.
    if (draw_state_frame != current_frame) {
        draw_state_frame = current_frame;
        for (auto &entry : objects) if (entry.second.family == SceneFamily::Actor) entry.second.hidden_at_draw = entry.second.hidden;
    }
#endif
    bool transport_left = false;
    if (full) {
        for (auto i = objects.begin(); i != objects.end();) {
            if (i->second.seen != snapshot) {
                transport_left |= i->second.family == SceneFamily::Transport;
                ++retirements; actor_objects.erase(i->first); i = objects.erase(i);
            } else ++i;
        }
        if (prune_surface_assets) {
            prune_surface_assets = false;
            for (auto i = surface_assets.begin(); i != surface_assets.end();)
                i = !i->second || i->second->sampled_snapshot != snapshot ? surface_assets.erase(i) : std::next(i);
        }
        LARGE_INTEGER grid_started; QueryPerformanceCounter(&grid_started);
        const double read_ms = qpc_ms_since(pass_started);
        build_grid();
        // A full pass is rare (zone load, state pass, sub-area swap); its cost is a visible hitch when it is large.
        if (const double total = qpc_ms_since(pass_started); total >= 2)
            log("native: scene full pass frame=%llu epoch=%llu objects=%zu models=%zu read_ms=%.2f grid_ms=%.2f", frame, epoch, objects.size(), surface_assets.size(), read_ms, qpc_ms_since(grid_started));
        ++full_passes; full_frame = frame; grid_epoch = epoch; grid_view_ready = view_ready;
    } else {
        for (const auto k : transient) {
            const auto i = objects.find(k);
            if (i != objects.end() && i->second.seen != snapshot) { transport_left = true; ++retirements; actor_objects.erase(i->first); objects.erase(i); }
        }
        // Characters are scanned every frame (their records drive our bodies), so one the roster no longer lists goes
        // now. Only records touched since the last begin can be such a one; the scenery is not walked.
        for (const auto *keys : {&actor_keys_last, &actor_keys}) for (const auto k : *keys) {
            const auto i = objects.find(k);
            if (i != objects.end() && i->second.family == SceneFamily::Actor && i->second.seen != snapshot) { ++retirements; actor_objects.erase(i->first); objects.erase(i); }
        }
    }
    // A ship, ferry or piece of furniture that left takes its model reading with it: the game may free that model, and
    // a texture slot still watched in it would be read in freed memory. (Every transport present was read this frame.)
    if (transport_left) {
        const auto gone = [&](const std::shared_ptr<SceneryAsset> &m) { return m && m->plain_stream && m->sampled_snapshot != snapshot; };
        for (auto i = surface_assets.begin(); i != surface_assets.end();) i = gone(i->second) ? surface_assets.erase(i) : std::next(i);
        if (std::any_of(texture_waits.begin(), texture_waits.end(), gone)) {
            texture_waits.erase(std::remove_if(texture_waits.begin(), texture_waits.end(), gone), texture_waits.end());
            pending_texture_slots.clear();
            for (const auto &model : texture_waits)
                pending_texture_slots.insert(pending_texture_slots.end(), model->pending_texture_slots.begin(), model->pending_texture_slots.end());
        }
    }
    actor_keys_last.swap(actor_keys); actor_keys.clear();
    transient.clear();
    for (const auto *o : dynamic) if (o->family == SceneFamily::Transport) transient.push_back(o->key);
#ifdef XI12_SCENE_DEBUG
    if (watch) watch_step();
#endif
}
void SceneRegistry::full_pass(const ZoneLight &light) {
    pending_texture_slots.clear(); texture_waits.clear();
    area_inputs.clear(); areas.clear(); local_inputs.clear(); ++local_generation; dynamic.clear(); toggled.clear(); lit.clear();
#ifdef XI12_SCENE_DEBUG
    draw_sources.clear();
#endif
    slots.assign(size_t(pools[0].count) + pools[1].count, nullptr);
    std::vector<std::pair<uintptr_t, size_t>> dormant;
    size_t n = 0;
    for (const auto &pool : pools) {
        auto address = pool.placements;
        for (uint32_t i = 0; i < pool.count; ++i, ++n, address += layout.placement_step) {
            if (incremental && rd<uint32_t>(address + state_pass.subarea) == state_pass.marker) toggled.push_back(address);
            if (rd<uint8_t>(address + layout.placement_active) <= 1) { dormant.emplace_back(address, n); continue; }
            slots[n] = placement(rd<int16_t>(address + layout.placement_alpha_mode) == 1 ? SceneFamily::Wind : SceneFamily::Scenery, address, true);
        }
    }
    fixed_pass(light);
    for (const auto &[p, index] : dormant) slots[index] = dormant_placement(p);
    for (const auto p : toggled) {
        auto *o = objects.find(key(SceneFamily::Scenery, p)) != objects.end() ? &objects.at(key(SceneFamily::Scenery, p)) : nullptr;
        if (o && o->listed != snapshot) { o->dynamic = true; o->listed = snapshot; dynamic.push_back(o); }
    }
    if(scenery_layout.refresh_textures) for(const auto &[key,asset]:surface_assets)
        if(asset && asset->sampled_snapshot==snapshot && !asset->pending_texture_slots.empty()) {
            texture_waits.push_back(asset);
            pending_texture_slots.insert(pending_texture_slots.end(),asset->pending_texture_slots.begin(),asset->pending_texture_slots.end());
        }
}
// Moving-zone pools: the game moves the whole pool with one matrix each frame (renderer + moving_transform); the
// placement records themselves change only in the state pass, which forces a full pass, like still scenery. So a piece
// read once is only re-placed each frame: world, origin, view origin and bounds, and its lamps (they flicker). Swaying
// pieces too: their pose follows the game's live wind phase, which the views read where they draw (wind_phase), as in
// ordinary zones. A piece not yet read (or dormant at the last full pass) is read in full.
// Every active piece is dynamic: never in the still grid; views take each piece at its current place.
void SceneRegistry::moving_pass() {
    if (!pool_moving[0] && !pool_moving[1]) return;
    LARGE_INTEGER start, end;
    QueryPerformanceCounter(&start);
    unsigned pieces = 0, reread = 0;
    for (unsigned n = 0, base = 0; n < pools.size(); base += pools[n].count, ++n) {
        if (!pool_moving[n]) continue;
        auto address = pools[n].placements;
        for (uint32_t i = 0; i < pools[n].count; ++i, address += layout.placement_step) {
            if (rd<uint8_t>(address + layout.placement_active) <= 1) continue;
            auto *&slot = slots[base + i];
            const auto family = rd<int16_t>(address + layout.placement_alpha_mode) == 1 ? SceneFamily::Wind : SceneFamily::Scenery;
            if (slot && slot->family == family && slot->admission == SceneryAdmission::Ordinary && slot->transform_frame)
                move_placement(*slot, address);
            else { slot = placement(family, address, true); ++reread; }
            slot->dynamic = true; ++pieces;
            if (slot->listed != snapshot) { slot->listed = snapshot; dynamic.push_back(slot); }
        }
    }
    QueryPerformanceCounter(&end);
    moving_ticks += end.QuadPart - start.QuadPart; moving_ticks_max = (std::max)(moving_ticks_max, end.QuadPart - start.QuadPart);
    moving_reread += reread;
    if (++moving_frames == 600) {
        LARGE_INTEGER f; QueryPerformanceFrequency(&f);
        log("native: moving-zone pass epoch=%llu pieces=%u over 600 frames: average %.1f us, longest %.1f us, pieces read in full %llu",
            epoch, pieces, 1e6 * double(moving_ticks) / 600 / double(f.QuadPart), 1e6 * double(moving_ticks_max) / double(f.QuadPart), moving_reread);
        moving_ticks = moving_ticks_max = 0; moving_frames = 0; moving_reread = 0;
    }
}
void SceneRegistry::move_placement(SceneObject &o, uintptr_t p) {
    const auto placed = rd<XMFLOAT4X4>(p + layout.placement_world);
    XMFLOAT4X4 world; XMStoreFloat4x4(&world, XMLoadFloat4x4(&placed) * XMLoadFloat4x4(&moving_world));
    if (!finite(world)) { placement(o.family, p, true); return; }
    if (memcmp(&world, &o.world, sizeof world)) {
        o.world = world; o.origin = {world._41, world._42, world._43};
        if (view_requested && view_ready) {
            const auto at = rd<XMFLOAT3>(p + view_layout.placement_position);
            XMStoreFloat3(&o.view_origin, XMVector3TransformCoord(XMLoadFloat3(&at), XMLoadFloat4x4(&moving_world)));
        }
        place_bounds(o);
#ifdef XI12_SCENE_DEBUG
        register_draw_sources(o);
#endif
    }
    o.transform_frame = o.pose_frame = frame;
    if (o.local_light_ids[0] || o.local_light_ids[1] || o.local_light_ids[2] || o.local_light_ids[3]) resolve_lights(o, p);
}
// The placement's box in world space: each level of detail's box, its centre through the world matrix and its half-size
// through the matrix's absolute values (the box around its eight transformed corners), all levels together.
void SceneRegistry::place_bounds(SceneObject &o) {
    const auto m = XMLoadFloat4x4(&o.world);
    const XMMATRIX a(XMVectorAbs(m.r[0]), XMVectorAbs(m.r[1]), XMVectorAbs(m.r[2]), XMVectorZero());
    auto lower = XMVectorReplicate(FLT_MAX), upper = XMVectorReplicate(-FLT_MAX); o.world_bounds_any = false;
    const auto half = XMVectorReplicate(0.5f);
    for (const auto &l : o.lods) if (l && !l->empty) {
        const auto lo = XMLoadFloat3(&l->bounds.min), hi = XMLoadFloat3(&l->bounds.max);
        const auto c = XMVector3TransformCoord(XMVectorMultiply(XMVectorAdd(lo, hi), half), m);
        const auto e = XMVector3TransformNormal(XMVectorMultiply(XMVectorSubtract(hi, lo), half), a);
        lower = XMVectorMin(lower, XMVectorSubtract(c, e)); upper = XMVectorMax(upper, XMVectorAdd(c, e)); o.world_bounds_any = true;
    }
    XMStoreFloat3(&o.world_bounds.min, lower); XMStoreFloat3(&o.world_bounds.max, upper);
    for (unsigned i = 0; i < 3; ++i) o.world_bounds_lods[i] = o.lods[i].get();
    o.world_bounds_ready = true;
}
void SceneRegistry::fixed_pass(const ZoneLight &light) {
    const auto &f = layout.fixed;
    if (!f.record_step) return;
    for (unsigned pool = 0; pool < 2; ++pool) {
        const auto base = light.renderer + pool * layout.pool_step + layout.pool_mode;
        const auto mode = rd<uint32_t>(base);
        if (!mode || mode == 3) continue;
        auto record = rd<uintptr_t>(base + f.records);
        const auto count = rd<int32_t>(base + f.count);
        if (!record) continue;
        const unsigned capacity = (f.placement_count - f.placements) / 4;
        for (int32_t n = 0; n < count; ++n, record += f.record_step) {
            const auto placements = rd<uint8_t>(record + f.placement_count);
            if (placements > capacity) continue;
            for (unsigned j = 0; j < placements; ++j) {
                const auto address = rd<uintptr_t>(record + f.placements + j * 4);
                if (!address || rd<uint8_t>(address + layout.placement_active)) continue;
                auto *o = placement(SceneFamily::Fixed, address, true);
                o->dynamic = true;
                if (o->listed != snapshot) { o->listed = snapshot; dynamic.push_back(o); }
            }
        }
    }
}
SceneObject *SceneRegistry::dormant_placement(uintptr_t p) {
    // Already read by the fixed list this snapshot (a door or lift part): the same placement.
    const auto fixed = objects.find(key(SceneFamily::Fixed, p));
    if (fixed != objects.end() && fixed->second.seen == snapshot) return &fixed->second;
    const auto family = rd<int16_t>(p + layout.placement_alpha_mode) == 1 ? SceneFamily::Wind : SceneFamily::Scenery;
    auto *o = placement(family, p, true); o->hidden = true; o->owned = false;
    o->admission = SceneryAdmission::Dormant;
    o->reason = "dormant original placement; no ordinary/fixed-list admission; original path retained";
    return o;
}
void SceneRegistry::transport_pass() {
    if (!transport.draw || !(transport_readers || rigid_models)) return;
    using Identity = void(__thiscall *)(D3DMATRIX *);
    using Rotate = void(__thiscall *)(D3DMATRIX *, float);
    using Translate = void(__thiscall *)(D3DMATRIX *, const XMFLOAT3 *);
    D3DLIGHT8 model_light{};bool model_light_active=false;
    if(rigid_models && rd<uint32_t>(rigid.light_enabled)) {
        using Lookup=uintptr_t(__stdcall *)(uint32_t);
        if(const auto light=reinterpret_cast<Lookup>(rigid.light_lookup)(0x31305f6c)) {
            model_light=rd<D3DLIGHT8>(light+8);
            using Tint=bool(__thiscall *)(uintptr_t,D3DLIGHT8 *);
            reinterpret_cast<Tint>(input_layout.tint)(rd<uintptr_t>(input_layout.device),&model_light);
            model_light_active=true;
        }
    }
    for (auto a = rd<uintptr_t>(transport.actor_head); a; a = rd<uintptr_t>(a + transport.actor_next)) {
        const auto table = rd<uintptr_t>(a);
        if (rd<uintptr_t>(table + 0x288) != transport.draw || rd<uintptr_t>(table + 0x1bc) != transport.position_getter || rd<uintptr_t>(table + 0x1c0) != transport.angles_getter) continue;
        auto &o = touch(SceneFamily::Transport, a); o.hidden = (rd<uint8_t>(a + transport.hidden_flags) & transport.hidden_bit) != 0;
        o.dynamic = true;
        if (o.listed != snapshot) { o.listed = snapshot; dynamic.push_back(&o); }
        const auto resource = rd<uintptr_t>(a + transport.resource);
        const auto asset = resource ? rd<uintptr_t>(resource + transport.asset) : 0;
        const uintptr_t asset_fields[]{asset, asset ? rd<uintptr_t>(asset + layout.asset_groups) : 0};
        const auto revision = scene_hash(asset_fields, sizeof asset_fields);
        if (o.asset_fingerprint != revision) { o.asset = asset; o.asset_fingerprint = revision; ++o.asset_generation; }
        o.asset_producer = "transport resource asset/groups / owned caster buffer copy";
        const auto pos = rd<XMFLOAT3>(a + transport.position), angle = rd<XMFLOAT3>(a + transport.angles);
        if (!finite(pos) || !finite(angle)) {
            o.origin = {}; o.world = identity(); o.transform_frame = 0; o.status = SceneStatus::Unsupported; o.reason = "transport transform not initialized";
            o.owned = false; o.lods = {}; o.area_input = nullptr; continue;
        }
        alignas(16) D3DMATRIX world;
        reinterpret_cast<Identity>(transport.identity)(&world);
        reinterpret_cast<Rotate>(transport.rotate_z)(&world, angle.z); reinterpret_cast<Rotate>(transport.rotate_y)(&world, angle.y); reinterpret_cast<Rotate>(transport.rotate_x)(&world, angle.x);
        alignas(16) const XMFLOAT4 translated{pos.x,pos.y,pos.z,0};
        reinterpret_cast<Translate>(transport.translate)(&world,reinterpret_cast<const XMFLOAT3 *>(&translated)); memcpy(&o.world, &world, 64);
        o.origin = pos; o.transform_frame = frame; o.transform_producer = "transport stored pose + original matrix helpers";
        if (caster_copies) o.geometry = read_asset(asset, 0, false);
        const bool shaped = caster_copies ? bool(o.geometry) : asset != 0;
        o.status = shaped ? SceneStatus::Current : SceneStatus::Unsupported;
        o.reason = shaped ? "opaque transport geometry; diagnostic material" : "transport format not retained";
        if(rigid_models) {
            o.admission=SceneryAdmission::Ordinary;
            // The game's own test (discover_rigid_model): drawn while the whole hide word is 0, the key is not below 0
            // and the countdown has run out.
            o.hidden|=!rigid_model_drawn(rd<uint16_t>(a+rigid.hide),rd<uint32_t>(a+rigid.countdown),rd<float>(a+rigid.key));
            if(!asset) {o.owned=false;o.lods={};continue;}
            const auto surface=read_surfaces(asset,true);   // as the transport drawer draws: plain strips only
            o.lods.fill(surface);o.wind_phase=0; // Native rigid drawer uses its first resident buffer, not scenery wind.
            o.alpha_mode=rd<uint32_t>(a+rigid.alpha)?1:0;
            o.area=0;
            auto area=area_inputs.find(0);
            if(area==area_inputs.end()) {area=area_inputs.emplace(0,read_scenery_inputs(renderer,0,input_layout)).first;areas.push_back(0);}
            o.area_input=&area->second;
            o.local_light_count=o.eye_local_light_count=0;o.eye_local_fade={};
            if(model_light_active) {o.local_lights[o.local_light_count++]=model_light;o.eye_local_lights[o.eye_local_light_count++]=model_light;}
            o.owned=resource && surface->covered && rigid_validated>0 && compute_owned(o);
            o.pose_frame=frame;place_bounds(o);
            o.asset_producer="rigid resource asset/groups / owned textured surfaces";
            o.material_producer="native area-0/l_01 and alpha/cull/blend recipe / owned colour";
            o.pose_producer="native rigid matrix helpers and first resident buffer";
            o.reason=o.owned?"owned rigid model; native area-0/l_01 material and first buffer":surface->reason;
        }
#ifdef XI12_SCENE_DEBUG
        register_draw_sources(o);
#endif
    }
}
const char *discover_rigid_model(ClientText text,const TransportCasterLayout &transport,const WorldCasterLayout &world,
    const SceneryLayout &scenery,RigidModelLayout &out) {
    const auto d=transport.draw;
    const auto dispatch=text.find("56 6A 3C C7 05 ?? ?? ?? ?? 00 00 00 00 E8 ?? ?? ?? ?? 8B 35 ?? ?? ?? ?? 83 C4 04");
    if(!d || !text.matches(d+0x8f,"8B 86 ?? ?? ?? ?? 5F 85 C0 75") || !text.matches(d+0xb2,"48 89 86") ||
       !dispatch || !text.matches(dispatch+0xca,"66 83 BE ?? ?? ?? ?? 00 75 ?? D9 86 ?? ?? ?? ?? D8 1D ?? ?? ?? ?? DF E0 25 00 01 00 00 75") ||
       !text.matches(dispatch+0xed,"FF 90 88 02 00 00") || !text.matches(dispatch+0xf5,"66 83 BE ?? ?? ?? ?? 00 75 ?? D9 86") ||
       rd<uint32_t>(dispatch+0xcd)!=rd<uint32_t>(dispatch+0xf8))return "rigid model native admission";
    // The dispatcher draws when the whole hide word is 0 and the key compares not below 0.0 (the x87 C0 flag: NaN fails
    // too; rigid_model_drawn).
    const auto key_limit=text.data_operand(dispatch+0xdc);
    if(!key_limit || rd<float>(key_limit)!=0.f)return "rigid model key limit";
    const auto draw=text.branch(d+0xa8);
    if(!draw || !text.matches(draw+0x1e,"A1 ?? ?? ?? ?? C7 44 24 20 00 00 00 00 85 C0 74 ?? 68 6C 5F 30 31 E8"))return "rigid model l_01 lookup";
    const auto lookup=text.branch(draw+0x34);
    if(!text.matches(lookup,"8B 54 24 04 B8 ?? ?? ?? ?? 33 C9 39 10 74 0E 41 83 C0 70 81 F9 00 01 00 00 7C F0 33 C0 C2 04 00"))return "rigid light lookup stdcall/pool loop";
    // The drawer's walk: the asset's groups and their count, each group's part count and parts; per part (esi = part +
    // 4) a part without plain vertices is skipped; two-sided, texture record (its first or second binding), blend, then
    // the plain vertices; the part and group steps. Our plain-stream reading (read_scenery_asset) takes the same fields.
    const auto byte=[&](unsigned at){return unsigned(rd<uint8_t>(draw+at));};
    if(!text.matches(draw+0x543,"8B 7D") || !text.matches(draw+0x54e,"8B 45") || !text.matches(draw+0x561,"8B 07 8B 77 04") ||
       byte(0x545)!=world.asset_groups || byte(0x550)!=world.asset_group_count ||
       !text.matches(draw+0x576,"83 C6 04 8B 46 ?? 85 C0 0F 84") || !text.matches(draw+0x5f9,"0F BF 46 ?? 3B 83") ||
       !text.matches(draw+0x63f,"8B 06 85 C0 74 ?? 8B 48 ?? 85 C9 74 04 8B C1 EB 03 8B 40") ||
       !text.matches(draw+0x688,"0F BF 56 ?? 8B 08 52 6A 1B") || !text.matches(draw+0x6e4,"81 C6") || !text.matches(draw+0x6fe,"83 C7") ||
       byte(0x57b)+4!=world.mesh_buffer || byte(0x5fc)+4!=scenery.two_sided || scenery.texture!=4 ||
       byte(0x647)!=world.cutout.texture_primary || byte(0x652)!=world.cutout.texture_alternate ||
       byte(0x68b)+4!=world.mesh_blend || rd<uint32_t>(draw+0x6e6)!=world.mesh_step || byte(0x700)!=world.group_step)
        return "rigid model part fields";
    // Depth bias: the scenery's opaque bias global, set once for every part through a one-state helper.
    const auto bias_helper=text.branch(draw+0x403);
    if(!text.matches(draw+0x3fc,"8B 15 ?? ?? ?? ?? 52 E8") || rd<uint32_t>(draw+0x3fe)!=scenery.bias[0] ||
       !text.matches(bias_helper,"A1 ?? ?? ?? ?? 8B 54 24 04 52 6A 2F 8B 40 0C 50 8B 08 FF 91 C8 00 00 00 C3"))
        return "rigid model depth bias";
    if(!text.matches(d+0x9a,"8B 86 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? 50 55 E8"))return "rigid model alpha-test input";
    out={d+0xa8,draw,lookup,text.data_operand(draw+0x1f),rd<uint32_t>(d+0x2e),rd<uint32_t>(d+0x91),rd<uint32_t>(d+0x9c),rd<uint32_t>(dispatch+0xcd),rd<uint32_t>(dispatch+0xd6)};
    return out.light_lookup && out.light_enabled?nullptr:"rigid model light operands";
}
#ifdef XI12_SCENE_DEBUG
// A re-read piece replaces its own draw_sources entries: drop it from the keys it was listed under (the world matrix of
// a moving transport, or the buffers, may have changed), then list it under its current ones. Between full passes the
// same pieces are re-read every frame, so appending without this grew the map and its lists without bound.
void SceneRegistry::register_draw_sources(SceneObject &o) {
    for (const auto old : o.draw_source_keys) {
        const auto i = draw_sources.find(old);
        if (i == draw_sources.end()) continue;
        auto &keys = i->second;
        keys.erase(std::remove(keys.begin(), keys.end(), o.key), keys.end());
        if (keys.empty()) draw_sources.erase(i);
    }
    o.draw_source_keys.clear();
    if (!o.geometry) return;
    for (const auto b : o.geometry->source_buffers) {
        const auto k = source_key(b, o.world);
        auto &keys = draw_sources[k];
        if (std::find(keys.begin(), keys.end(), o.key) == keys.end()) keys.push_back(o.key);
        if (std::find(o.draw_source_keys.begin(), o.draw_source_keys.end(), k) == o.draw_source_keys.end()) o.draw_source_keys.push_back(k);
    }
}
#endif
void SceneRegistry::build_grid() {
    grid = {}; max_own_distance = 0; lit.clear();
    if (!incremental) return;   // every frame is a full pass: views walk every object
    std::vector<const SceneObject *> members;
    float x0 = FLT_MAX, z0 = FLT_MAX, x1 = -FLT_MAX, z1 = -FLT_MAX;
    const auto origin = [&](const SceneObject &o) { return view_ready ? o.view_origin : o.origin; };
    for (auto *o : slots) {
        if (!o || o->dynamic || !o->owned) continue;
        if (o->local_light_ids[0] || o->local_light_ids[1] || o->local_light_ids[2] || o->local_light_ids[3]) lit.push_back(o);
        if (!o->world_bounds_any) continue;   // no drawable level of detail
        const auto p = origin(*o);
        if (!std::isfinite(p.x) || !std::isfinite(p.z)) continue;
        members.push_back(o);
        x0 = (std::min)(x0, p.x); x1 = (std::max)(x1, p.x); z0 = (std::min)(z0, p.z); z1 = (std::max)(z1, p.z);
        if (o->view_own_distance) max_own_distance = (std::max)(max_own_distance, o->view_distance_squared);
    }
    if (members.empty()) return;
    // About 128 cells along the longer side, none smaller than 8 units.
    grid.cell = (std::max)(8.f, (std::max)(x1 - x0, z1 - z0) / 128.f);
    grid.origin_x = x0; grid.origin_z = z0;
    grid.width = int((x1 - x0) / grid.cell) + 1; grid.height = int((z1 - z0) / grid.cell) + 1;
    const auto cells = size_t(grid.width) * grid.height;
    const auto cell_of = [&](const SceneObject &o) {
        const auto p = origin(o);
        const int x = (std::min)(grid.width - 1, int((p.x - x0) / grid.cell)), z = (std::min)(grid.height - 1, int((p.z - z0) / grid.cell));
        return size_t(z) * grid.width + x;
    };
    grid.start.assign(cells + 1, 0);
    for (const auto *o : members) ++grid.start[cell_of(*o) + 1];
    for (size_t c = 0; c < cells; ++c) grid.start[c + 1] += grid.start[c];
    grid.members.resize(members.size());
    std::vector<uint32_t> fill(grid.start.begin(), grid.start.end() - 1);
    CasterBounds empty{{FLT_MAX, FLT_MAX, FLT_MAX}, {-FLT_MAX, -FLT_MAX, -FLT_MAX}};
    grid.bounds.assign(cells, empty);
    for (const auto *o : members) {
        const auto c = cell_of(*o); grid.members[fill[c]++] = o;
        auto &b = grid.bounds[c];
        XMStoreFloat3(&b.min, XMVectorMin(XMLoadFloat3(&b.min), XMLoadFloat3(&o->world_bounds.min)));
        XMStoreFloat3(&b.max, XMVectorMax(XMLoadFloat3(&b.max), XMLoadFloat3(&o->world_bounds.max)));
    }
}
float SceneRegistry::view_radius() const {
    if (!view_requested || !view_ready || !grid_view_ready) return FLT_MAX;
    const float squared = (std::max)(view_general_distance, max_own_distance * view_distance_scale);
    return std::isfinite(squared) && squared >= 0 ? std::sqrt(squared) : FLT_MAX;
}
float SceneRegistry::wind_phase(const SceneObject &o) const {
    // The wind updater advances every swaying piece's phase each frame before any view draws: read it where drawn.
    return o.family == SceneFamily::Wind && o.producer && layout.cutout.placement_phase ? rd<float>(o.producer + layout.cutout.placement_phase) : o.wind_phase;
}
SceneObject *SceneRegistry::placement(SceneFamily family, uintptr_t p, bool) {
    auto &o = read_placement(family, p);
    o.owned = compute_owned(o);
    return &o;
}
void SceneRegistry::resolve_lights(SceneObject &o, uintptr_t p) {
    o.local_light_count=o.eye_local_light_count=0; o.local_lights_ready=o.eye_local_lights_ready=true; o.inherits_lamp=false; o.eye_local_fade={};
    if(capture_light_keys) {o.local_light_keys={};o.eye_local_light_keys={};}
    unsigned pool=0;
    for(;pool<pools.size();++pool) if(p>=pools[pool].placements && p-pools[pool].placements<uintptr_t(pools[pool].count)*layout.placement_step) break;
    for(unsigned light_slot=0;light_slot<4;++light_slot) if(const auto id=o.local_light_ids[light_slot]) {
        if(pool==pools.size() || !local_light_tables[pool] || !input_layout.tint) { o.local_lights_ready=o.eye_local_lights_ready=false; continue; }
        bool owned_eye=false;
        if(lamps) {
            D3DLIGHT8 light{};uint32_t source_key=0;DirectX::XMFLOAT2 fade{};
            if(lamps->light(pool,id,light,&source_key,&fade)) {
                owned_eye=true;
                // The original excludes c* sources from terrain. They illuminate
                // actors; a furniture model's explicit l_01 slot is separate.
                if((source_key&255)!='c') {
                    if(capture_light_keys)o.eye_local_light_keys[o.eye_local_light_count]=source_key;
                    o.eye_local_fade[o.eye_local_light_count]=fade;
                    o.eye_local_lights[o.eye_local_light_count++]=light;
                }
            }
        }
        // Flat scenery keeps the native slot selection, including its distance
        // fade and inherited slots. Independent eyes use authored source state.
        LocalLightState state;const D3DLIGHT8 *record;
        if(id<=256) {
            auto &c=local_slots[pool][id];
            if(c.generation!=local_generation) { c.generation=local_generation;c.light={};c.state=read_scenery_local_light(local_light_tables[pool],id,scenery_layout,input_layout,c.light); }
            state=c.state;record=&c.light;
        } else {
            const auto slot=(uint64_t(pool)<<32)|id;
            auto input=local_inputs.find(slot);
            if(input==local_inputs.end()) {
                D3DLIGHT8 light{}; const auto read=read_scenery_local_light(local_light_tables[pool],id,scenery_layout,input_layout,light);
                input=local_inputs.emplace(slot,std::make_pair(read,light)).first;
            }
            state=input->second.first;record=&input->second.second;
        }
        if(state==LocalLightState::Resolved || state==LocalLightState::Directional) {
            // The flat slot's own lamp: the key of the light-table entry it resolved, the identity the lamp registry
            // and the eyes use. Identity only; the flat selection above is unchanged. Inherited slots keep no key.
            // A Directional record is a lamp not yet published since the game reset its lamp pool (the pool's default:
            // directional, pointing (0,1,0), every colour zero). The game still sets it in the slot (a black directional
            // light on the plain path, a zero-power point on the packed one), so that slot adds no light; the record
            // does the same on both of our paths. Before, such pieces were left to the game in the flat picture.
            if(capture_light_keys)o.local_light_keys[o.local_light_count]=rd<uint32_t>(local_light_tables[pool]+uintptr_t(id-1)*scenery_layout.light_record_stride);
            o.local_lights[o.local_light_count++]=*record;
            if(!owned_eye)o.eye_local_lights[o.eye_local_light_count++]=*record;
        } else if(state==LocalLightState::Inherited && o.observed_frame!=UINT64_MAX) {
            // Own the original's result for this placement: the lamp it actually left in the slot when it last drew it.
            o.inherits_lamp=true;
            if(o.observed_active[light_slot]) {
                o.local_lights[o.local_light_count++]=o.observed_lights[light_slot];
                if(!owned_eye)o.eye_local_lights[o.eye_local_light_count++]=o.observed_lights[light_slot];
            }
        } else {
            o.inherits_lamp=o.inherits_lamp || state==LocalLightState::Inherited;
            o.local_lights_ready=false;
            if(!owned_eye) {
                if(state!=LocalLightState::Inherited || !inherited_light_ready[light_slot]) o.eye_local_lights_ready=false;
                else if(inherited_light_active[light_slot]) o.eye_local_lights[o.eye_local_light_count++]=inherited_lights[light_slot];
            }
        }
    }
}
SceneObject &SceneRegistry::read_placement(SceneFamily family, uintptr_t p) {
    auto &o = touch(family, p); o.hidden = false; o.dynamic = false;
    o.admission = family == SceneFamily::Fixed ? SceneryAdmission::Fixed : SceneryAdmission::Ordinary;
    auto world = rd<XMFLOAT4X4>(p + layout.placement_world);
    // A moving-zone piece: the game's scenery routine draws it with placement x moving transform (and tests its
    // distance from the origin transformed the same way).
    o.moving = false;
    for (unsigned n = 0; n < pools.size(); ++n) if (pool_moving[n] && p >= pools[n].placements && p - pools[n].placements < uintptr_t(pools[n].count) * layout.placement_step) {
        o.moving = o.dynamic = true;
        XMStoreFloat4x4(&world, XMLoadFloat4x4(&world) * XMLoadFloat4x4(&moving_world));
        break;
    }
    if (memcmp(&world, &o.world, sizeof world)) { o.world = world; o.world_bounds_ready = false; }
    if (!finite(o.world)) {
        o.world = identity(); o.origin = {}; o.transform_frame = 0; o.geometry.reset(); o.geometry_inputs_ready = o.world_bounds_ready = false;
        o.status = SceneStatus::Unsupported; o.reason = "placement transform invalid or not initialized"; return o;
    }
    o.origin = {o.world._41, o.world._42, o.world._43}; o.transform_frame = frame;
    if(view_requested && view_ready) {
        o.view_pool=UINT32_MAX;
        for(uint32_t n=0;n<pools.size();++n) if(p>=pools[n].placements && p-pools[n].placements<uintptr_t(pools[n].count)*layout.placement_step && (p-pools[n].placements)%layout.placement_step==0) {
            o.view_pool=n;o.view_index=uint32_t((p-pools[n].placements)/layout.placement_step);break;
        }
        o.view_own_distance=rd<uint8_t>(p+view_layout.own_flag)!=0;
        o.view_distance_squared=rd<float>(p+view_layout.own_distance);
        o.view_origin=rd<XMFLOAT3>(p+view_layout.placement_position);
        if(o.moving) XMStoreFloat3(&o.view_origin,XMVector3TransformCoord(XMLoadFloat3(&o.view_origin),XMLoadFloat4x4(&moving_world)));
    }
    const auto asset = rd<uintptr_t>(p + layout.placement_lod);
    unsigned pose = 0;
    const bool wind = family == SceneFamily::Wind;
    o.wind_phase = wind ? rd<float>(p + layout.cutout.placement_phase) : 0;
    if (wind && asset && rd<uint32_t>(asset + layout.cutout.asset_kind) == 2) {
        const double value = double(rd<float>(asset + layout.cutout.asset_pose_count)) * rd<float>(p + layout.cutout.placement_phase);
        const auto limit = (layout.cutout.mesh_attributes - layout.cutout.mesh_pose_buffers) / 4;
        if (!(value >= 0 && value < limit)) { o.status = SceneStatus::Unsupported; o.reason = "wind pose outside verified range"; o.geometry.reset(); o.geometry_inputs_ready = false; return o; }
        pose = unsigned(value);
    }
    if (scenery_layout.instance) {
        o.reverse_cull = rd<int16_t>(p + scenery_layout.placement_cull) != 0;
        o.normalize_normals = rd<uint8_t>(p + scenery_layout.normalize_normals) != 0;
        memcpy(o.local_light_ids,reinterpret_cast<const void *>(p+scenery_layout.local_light_ids),sizeof o.local_light_ids);
        resolve_lights(o, p);
        o.alpha_mode = rd<int16_t>(p + layout.placement_alpha_mode);
        for (unsigned i = 0; i < 3; ++i) {
            // Already checked this snapshot (through another placement sharing the asset): the same retained asset.
            const auto lod = rd<uintptr_t>(p + scenery_layout.lod[i]);
            if (!lod || !o.lods[i] || o.lods[i]->source != lod || o.lods[i]->sampled_snapshot != snapshot) o.lods[i] = read_surfaces(lod);
        }
        for (unsigned i = 0; i < 2; ++i) o.lod_distance[i] = rd<float>(p + scenery_layout.distance[i]);
        if (input_layout.directional) {
            o.area = rd<uintptr_t>(p + input_layout.area);
            auto input = area_inputs.find(o.area);
            if (input == area_inputs.end()) { input = area_inputs.emplace(o.area, read_scenery_inputs(renderer, o.area, input_layout)).first; areas.push_back(o.area); }
            o.area_input = &input->second;
        }
    }
    const uint64_t asset_fields[]{asset, asset ? rd<uintptr_t>(asset + layout.asset_groups) : 0,
        o.lods[0] ? o.lods[0]->revision : 0, o.lods[1] ? o.lods[1]->revision : 0, o.lods[2] ? o.lods[2]->revision : 0};
    if (!o.fingerprints_ready || memcmp(asset_fields, o.asset_inputs, sizeof asset_fields)) {
        memcpy(o.asset_inputs, asset_fields, sizeof asset_fields);
        const auto revision = scene_hash(asset_fields, sizeof asset_fields);
        if (o.asset_fingerprint != revision) { o.asset = asset; o.asset_fingerprint = revision; ++o.asset_generation; }
    }
    const uint64_t material_fields[]{o.asset_fingerprint, uint16_t(o.alpha_mode), o.reverse_cull, o.area};
    if (!o.fingerprints_ready || memcmp(material_fields, o.material_inputs, sizeof material_fields)) {
        memcpy(o.material_inputs, material_fields, sizeof material_fields);
        const auto material = scene_hash(material_fields, sizeof material_fields);
        if (o.material_fingerprint != material) { o.material_fingerprint = material; ++o.material_version; }
    }
    o.fingerprints_ready = true;
    // read_asset's own cache key; an unchanged key returns the geometry this placement already holds.
    const uint64_t geometry_inputs[]{asset, asset_fields[1], pose, uint64_t(wind)};
    if (caster_copies && (!o.geometry_inputs_ready || memcmp(geometry_inputs, o.geometry_inputs, sizeof geometry_inputs))) {
        o.geometry = read_asset(asset, pose, wind);
        memcpy(o.geometry_inputs, geometry_inputs, sizeof geometry_inputs); o.geometry_inputs_ready = true;
    }
    if (o.world_bounds_ready) for (unsigned i = 0; i < 3; ++i) o.world_bounds_ready &= o.world_bounds_lods[i] == o.lods[i].get();
    if (!o.world_bounds_ready) place_bounds(o);
    if (o.sampled_pose != pose) { o.sampled_pose = pose; ++o.pose_version; }
    o.pose_frame = frame; o.pose_producer = wind ? "original wind placement phase / owned pose buffer copy" : "not applicable";
    const bool empty = std::all_of(o.lods.begin(), o.lods.end(), [](const auto &a) { return a && a->covered && a->empty; });
    // Without caster copies (the play build) a piece is current when its models are read.
    const bool shaped = caster_copies ? bool(o.geometry) : std::any_of(o.lods.begin(), o.lods.end(), [](const auto &a) { return a && a->covered && !a->empty; });
    o.status = empty ? SceneStatus::Empty : shaped ? SceneStatus::Current : SceneStatus::Unsupported;
    o.reason = empty ? "all resident LOD assets verified empty" : shaped ? (wind ? "wind geometry current; cutout alpha/material not owned" : "opaque geometry current; diagnostic material") : "unsupported caster geometry";
#ifdef XI12_SCENE_DEBUG
    register_draw_sources(o);
#endif
    return o;
}
const char *discover_moving_transform(ClientText t, uintptr_t instance, const WorldCasterLayout &w, uint32_t &out) {
    out = 0;
    // The scenery-instance routine's entry: the parent argument (third) is tested; when set, ebx = renderer (ebp) +
    // the moving-zone matrix, and the placement's matrix (placement + placement_world) is multiplied by it into the
    // matrix it draws with:  mov eax,[esp+0C] / sub esp,imm32 / test eax,eax / push ebx,ebp,esi,edi / mov ebp,ecx /
    // je / mov eax,[esp+disp32] / lea ebx,[ebp+disp32] / add eax,imm8 / push ebx.
    if (!instance || !t.matches(instance, "8B 44 24 0C 81 EC ?? ?? ?? ?? 85 C0 53 55 56 57 8B E9 0F 84 ?? ?? ?? ?? 8B 84 24 ?? ?? ?? ?? 8D 9D ?? ?? ?? ?? 83 C0 ?? 53"))
        return "moving-zone transform: scenery routine entry not matched";
    const auto offset = rd<uint32_t>(instance + 0x21);
    if (rd<uint8_t>(instance + 0x27) != w.placement_world) return "moving-zone transform: placement matrix operand differs from the discovered layout";
    if (!offset || (offset & 3) || offset > 0x100000) return "moving-zone transform: implausible renderer offset";
    out = offset;
    return nullptr;
}
const char *discover_scene_state_pass(ClientText t, const WorldCasterLayout &w, SceneStatePass &out) {
    out = {};
    // The state pass, for each of the two pools (count, mode and data fields and stride as the pool reader uses them):
    // every placement's state becomes 2; 0 for a keyed group member; 1 when the sub-area it stands in for is the one
    // loaded (a renderer field its callers set first). Its callers are the zone load and the two interior loads;
    // nothing else writes a placement's state but the toggle routine below.
    const auto pass = t.find("8D 91 ?? ?? ?? ?? BF 02 00 00 00 8B 42 ?? 85 C0 74 ?? 8B 1A 8B 42 04 33 F6 85 DB 7E ?? 83 C0 ?? 8B 98 ?? ?? ?? ?? "
                             "C6 00 02 85 DB 74 03 C6 00 00 8B 98 ?? ?? ?? ?? 8B A9 ?? ?? ?? ?? 3B DD 75 03 C6 00 01 8B 1A 46 05 ?? ?? ?? ?? 3B F3 7C ?? 83 C2 ?? 4F 75");
    if (!pass) return "placement state pass unresolved";
    const auto count = rd<uint32_t>(pass + 2);
    if (count != w.pool_count || count + int8_t(rd<uint8_t>(pass + 13)) != w.pool_mode || count + 4 != w.pool_data ||
        rd<uint8_t>(pass + 31) != w.placement_active || rd<uint32_t>(pass + 71) != w.placement_step || rd<uint8_t>(pass + 81) != w.pool_step)
        return "placement state pass does not walk the pools the registry reads";
    // The toggle routine: pieces whose sub-area id is one marker value get the routine's argument as their state.
    const auto toggle = t.find("8A 54 24 04 53 55 56 57 81 C1 ?? ?? ?? ?? BF 02 00 00 00 BB ?? ?? ?? ?? 8B 41 ?? 85 C0 74 ?? 8B 29 8B 41 04 33 F6 85 ED 7E ?? "
                               "83 C0 ?? 39 98 ?? ?? ?? ?? 75 02 88 10 8B 29 46 05 ?? ?? ?? ?? 3B F5 7C ?? 83 C1 ?? 4F 75 ?? 5F 5E 5D 5B C2 04 00");
    if (!toggle) return "placement state toggle unresolved";
    const auto state = rd<uint8_t>(pass + 31);
    out.group = state + rd<uint32_t>(pass + 34); out.subarea = state + rd<uint32_t>(pass + 50);
    out.marker = rd<uint32_t>(toggle + 20);
    if (rd<uint32_t>(toggle + 10) != count || int8_t(rd<uint8_t>(toggle + 26)) != int8_t(rd<uint8_t>(pass + 13)) || rd<uint8_t>(toggle + 44) != state ||
        state + rd<uint32_t>(toggle + 47) != out.subarea || rd<uint32_t>(toggle + 59) != w.placement_step || rd<uint8_t>(toggle + 69) != w.pool_step)
        { out = {}; return "placement state toggle does not match the state pass"; }
    if (out.group == out.subarea || out.group + 4 > w.placement_step || out.subarea + 4 > w.placement_step) { out = {}; return "placement state fields unresolved"; }
    // The routine itself: its four saved registers come just before the pool walk, and it ends after it (pop, ret):
    // a __thiscall with no arguments. Every direct call loads ECX from a register first.
    out.routine = pass - 4;
    if (!t.matches(out.routine, "53 55 56 57") || !t.matches(pass + 85, "5F 5E 5D 5B C3")) { out = {}; return "placement state pass entry unresolved"; }
    for (auto p = t.start + 2; p + 5 <= t.start + t.size; ++p)
        if (t.branch(p) == out.routine && rd<uint8_t>(p - 2) == 0x8b && (rd<uint8_t>(p - 1) & 0xf8) == 0xc8) out.calls.push_back(p);
    if (out.calls.empty()) { out = {}; return "placement state pass callers unresolved"; }
    return nullptr;
}
#ifdef XI12_SCENE_DEBUG
struct SceneRegistry::PlacementWatch {
    struct Example { uint64_t frame; uint32_t pool, index, offset, before, after, group, subarea; bool dynamic, full, missed; };
    struct Epoch {
        uint64_t epoch = 0, first_frame = 0, frames = 0, full_passes = 0, changed_records = 0, missed = 0;
        uint32_t counts[2]{}, toggled = 0, dynamic = 0, lit = 0, grid_members = 0, grid_cells = 0;
        std::vector<uint64_t> events;
        std::vector<uint32_t> placements, dynamic_placements, missed_by_offset;
        std::map<uint32_t, uint32_t> transitions;
        std::vector<Example> examples;
    };
    std::wstring path;
    WorldCasterPools pools{};
    uint64_t epoch = UINT64_MAX;
    std::vector<uint8_t> previous, counted, used;
    std::vector<Epoch> epochs;
};
void SceneRegistry::watch_placements(bool start, const std::wstring &path) {
    if (start) { watch = std::make_shared<PlacementWatch>(); watch->path = path; log("native: placement watch started"); return; }
    if (!watch) return;
    auto &w = *watch;
    // Assets the registry read: does any still read the same now (an asset rewritten after load would need re-reading)?
    unsigned assets_checked = 0, assets_changed = 0;
    // Only models read this frame: a ship or piece of furniture that left may have had its model freed by the game.
    for (const auto &entry : surface_assets) if (const auto &asset = entry.second; asset && asset->sampled_snapshot == snapshot) {
        uint64_t textures = 0;   // the stored shape revision, as read_surfaces keeps it
        ++assets_checked; assets_changed += scenery_asset_revision(asset->source, layout, scenery_layout, textures, asset->plain_stream) != asset->revision;
    }
    const auto temp = w.path + L".tmp";
    if (FILE *f = _wfopen(temp.c_str(), L"w")) {
        fprintf(f, "{\"incremental\":%s,\"state_pass\":{\"group\":%u,\"subarea\":%u,\"marker\":%u,\"calls\":%zu,\"passes\":%u},\"step\":%u,\"assets_checked\":%u,\"assets_changed_since_read\":%u,\"epochs\":[",
            incremental ? "true" : "false", state_pass.group, state_pass.subarea, state_pass.marker, state_pass.calls.size(), scene_state_passes.load(), layout.placement_step, assets_checked, assets_changed);
        for (size_t n = 0; n < w.epochs.size(); ++n) {
            const auto &e = w.epochs[n];
            fprintf(f, "%s\n{\"epoch\":%llu,\"first_frame\":%llu,\"frames\":%llu,\"full_passes\":%llu,\"pool_counts\":[%u,%u],\"toggled\":%u,\"dynamic\":%u,\"lit\":%u,\"grid_members\":%u,\"grid_cells\":%u,\"changed_records\":%llu,\"missed\":%llu,\"offsets\":[",
                n ? "," : "", e.epoch, e.first_frame, e.frames, e.full_passes, e.counts[0], e.counts[1], e.toggled, e.dynamic, e.lit, e.grid_members, e.grid_cells, e.changed_records, e.missed);
            bool first = true;
            for (size_t d = 0; d < e.events.size(); ++d) if (e.events[d]) {
                fprintf(f, "%s{\"offset\":%zu,\"events\":%llu,\"placements\":%u,\"dynamic_placements\":%u,\"read_by_registry\":%s,\"missed\":%u}", first ? "" : ",",
                    d * 4, e.events[d], e.placements[d], e.dynamic_placements[d], d < w.used.size() && w.used[d] ? "true" : "false", e.missed_by_offset[d]);
                first = false;
            }
            fprintf(f, "],\"state_transitions\":{"); first = true;
            for (const auto &[k, v] : e.transitions) { fprintf(f, "%s\"%u->%u\":%u", first ? "" : ",", k >> 8, k & 0xff, v); first = false; }
            fprintf(f, "},\"examples\":["); first = true;
            for (const auto &x : e.examples) {
                fprintf(f, "%s{\"frame\":%llu,\"pool\":%u,\"index\":%u,\"offset\":%u,\"before\":%u,\"after\":%u,\"group\":%u,\"subarea\":%u,\"dynamic\":%s,\"full_pass\":%s,\"missed\":%s}",
                    first ? "" : ",", x.frame, x.pool, x.index, x.offset, x.before, x.after, x.group, x.subarea, x.dynamic ? "true" : "false", x.full ? "true" : "false", x.missed ? "true" : "false");
                first = false;
            }
            fprintf(f, "]}");
        }
        fprintf(f, "\n]}\n"); fclose(f);
        MoveFileExW(temp.c_str(), w.path.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    log("native: placement watch written (%zu epochs)", w.epochs.size());
    watch.reset();
}
void SceneRegistry::watch_step() {
    auto &w = *watch; const unsigned step = layout.placement_step, words = step / 4;
    const size_t total = size_t(pools[0].count) + pools[1].count;
    if (w.epoch != epoch || w.pools != pools || w.previous.size() != total * step) {
        w.epoch = epoch; w.pools = pools; auto &e = w.epochs.emplace_back();
        e.epoch = epoch; e.first_frame = frame; e.counts[0] = pools[0].count; e.counts[1] = pools[1].count;
        e.events.assign(words, 0); e.placements.assign(words, 0); e.dynamic_placements.assign(words, 0); e.missed_by_offset.assign(words, 0);
        w.previous.resize(total * step); w.counted.assign(total * words, 0);
        size_t n = 0;
        for (const auto &pool : pools) for (uint32_t i = 0; i < pool.count; ++i, ++n) memcpy(&w.previous[n * step], reinterpret_cast<const void *>(pool.placements + uintptr_t(i) * step), step);
        // Fields this registry reads from a placement outside the per-frame reads (the wind phase is read where drawn).
        w.used.assign(words, 0);
        const auto use = [&](uint32_t offset, uint32_t bytes) { if (offset || bytes == 1) for (uint32_t b = offset; b < offset + bytes && b < step; ++b) w.used[b / 4] = 1; };
        use(layout.placement_active, 1); use(layout.placement_alpha_mode, 2); use(layout.placement_world, 64); use(layout.placement_lod, 4);
        if (scenery_layout.instance) {
            for (const auto o : scenery_layout.lod) use(o, 4);
            for (const auto o : scenery_layout.distance) use(o, 4);
            use(scenery_layout.placement_cull, 2); use(scenery_layout.normalize_normals, 1); use(scenery_layout.local_light_ids, 16);
        }
        if (input_layout.directional) use(input_layout.area, 4);
        if (view_layout.own_flag) { use(view_layout.own_flag, 1); use(view_layout.own_distance, 4); use(view_layout.placement_position, 12); }
        if (incremental) use(state_pass.subarea, 4);
        return;
    }
    auto &e = w.epochs.back(); ++e.frames;
    const bool full = full_frame == frame;
    e.full_passes += full; e.toggled = uint32_t(toggled.size()); e.dynamic = uint32_t(dynamic.size()); e.lit = uint32_t(lit.size());
    e.grid_members = uint32_t(grid.members.size()); e.grid_cells = uint32_t(size_t(grid.width) * grid.height);
    size_t n = 0;
    for (unsigned pn = 0; pn < pools.size(); ++pn) for (uint32_t i = 0; i < pools[pn].count; ++i, ++n) {
        const auto *cur = reinterpret_cast<const uint8_t *>(pools[pn].placements + uintptr_t(i) * step);
        auto *prev = &w.previous[n * step];
        if (!memcmp(cur, prev, step)) continue;
        ++e.changed_records;
        const auto *o = n < slots.size() ? slots[n] : nullptr;
        const bool dyn = !incremental || (o && o->dynamic);
        if (prev[layout.placement_active] != cur[layout.placement_active]) ++e.transitions[(uint32_t(prev[layout.placement_active]) << 8) | cur[layout.placement_active]];
        for (unsigned d = 0; d < words; ++d) {
            uint32_t a, b; memcpy(&a, prev + d * 4, 4); memcpy(&b, cur + d * 4, 4);
            if (a == b) continue;
            ++e.events[d];
            auto &c = w.counted[n * words + d];
            if (!c) { c = 1; ++e.placements[d]; e.dynamic_placements[d] += dyn; }
            const bool missed = w.used[d] && !full && !dyn;
            if (missed) { ++e.missed; ++e.missed_by_offset[d]; }
            if (e.examples.size() < 24 || (missed && e.examples.size() < 64)) {
                uint32_t group = 0, subarea = 0;
                if (state_pass.subarea) { memcpy(&group, cur + state_pass.group, 4); memcpy(&subarea, cur + state_pass.subarea, 4); }
                e.examples.push_back({frame, pn, i, d * 4, a, b, group, subarea, dyn, full, missed});
            }
        }
        memcpy(prev, cur, step);
    }
}
#endif
std::shared_ptr<SceneryAsset> SceneRegistry::read_surfaces(uintptr_t asset, bool plain_stream) {
    if (!asset) return {};
    auto &retained = surface_assets[uint64_t(asset) | uint64_t(plain_stream) << 32];
    if (retained && retained->sampled_snapshot == snapshot) return retained;
    uint64_t textures = 0;
    const auto revision = scenery_asset_revision(asset, layout, scenery_layout, textures, plain_stream);
    if (!retained || !same_model(*retained, revision, textures)) {
        retained = read_scenery_asset(asset, layout, scenery_layout, plain_stream);
        retained->revision = revision; retained->texture_revision = textures; ++surface_version;
    }
    retained->sampled_snapshot = snapshot;
    return retained;
}
bool SceneRegistry::same_model(SceneryAsset &model, uint64_t revision, uint64_t textures) {
    if (model.revision != revision) return false;
    if (model.texture_revision == textures) return true;
    if (!model.covered || !refresh_scenery_textures(model, layout, scenery_layout)) return false;
    model.texture_revision = textures;
    return true;
}
std::shared_ptr<SceneGeometry> SceneRegistry::read_asset(uintptr_t a, unsigned pose, bool wind) {
    if (!a) return {};
    const auto groups = rd<uintptr_t>(a + layout.asset_groups);
    const uint64_t asset_key[]{a, groups, pose, uint64_t(wind)};
    const uint64_t cache_key = scene_hash(asset_key, sizeof asset_key);
    if (const auto i = assets.find(cache_key); i != assets.end()) return i->second;
    auto m = std::make_shared<SceneGeometry>();
    const auto &c = layout.cutout;
    const auto kind = wind ? rd<uint32_t>(a + c.asset_kind) : 0;
    const bool packed = wind && kind == 3;
    if (wind && kind != 2 && kind != 3) { assets[cache_key] = {}; return {}; }
    if (!wind && rd<uint32_t>(a + layout.asset_topology) != D3DPT_TRIANGLESTRIP) { assets[cache_key] = {}; return {}; }
    auto group = groups;
    for (unsigned g = 0; g < rd<uint32_t>(a + layout.asset_group_count); ++g, group += layout.group_step) {
        const auto count = rd<uint32_t>(group); auto part = rd<uintptr_t>(group + 4);
        for (unsigned j = 0; j < count; ++j, part += layout.mesh_step) {
            if (rd<int16_t>(part + layout.mesh_blend)) continue;
            const auto offset = !wind ? layout.mesh_buffer : packed ? c.packed_vertices : c.mesh_pose_buffers + pose * 4;
            auto *vb = rd<VertexBuffer8 *>(part + offset);
            const auto triangles = rd<uint32_t>(part + (packed ? c.packed_triangles : layout.mesh_triangles));
            const auto stride = !wind ? rd<uint32_t>(a + layout.asset_stride) : packed ? c.packed_stride : 12;
            if (!vb || vb->buf.dynamic || vb->buf.shadow.size() != vb->buf.size || stride < 12 || !triangles) continue;
            auto *ib = wind && !packed ? rd<IndexBuffer8 *>(part + c.mesh_indices) : nullptr;
            const auto vertices = vb->buf.size / stride;
            const auto n = wind ? triangles * 3 : triangles + 2;
            if ((!ib && n > vertices) || (wind && !packed && (!ib || ib->buf.shadow.size() < size_t(n) * (ib->format == D3DFMT_INDEX32 ? 4 : 2)))) continue;
            scene_add_triangles(*m, vb->buf.shadow.data(), stride, vertices, ib ? ib->buf.shadow.data() : nullptr, ib && ib->format == D3DFMT_INDEX32, 0, n, !wind);
#ifdef XI12_SCENE_DEBUG
            m->source_buffers.push_back(uintptr_t(vb));
#endif
        }
    }
    if (m->triangles.empty()) m.reset();
    else m->fingerprint = scene_hash(m->positions.data(), m->positions.size() * 12) ^ scene_hash(m->triangles.data(), m->triangles.size() * 4);
    assets[cache_key] = m; return m;
}
void SceneRegistry::scan_actors() {
    if (!roster_ready) return;
    // Below actor_index_end, as admitted_actor: with the entity ranges unresolved that is NPCs only, and the per-eye
    // visibility's table (one record an index, the mounts' after them) is sized by it.
    for (unsigned i = 0; i < (std::min)(presence.limit, actor_index_end); ++i) {
        const auto e = rd<uintptr_t>(presence.entries + i * 4);
        if (!e || !rd<uint32_t>(e + presence.entity_id) || (rd<uint32_t>(e + entity_layout.exclusion) & (1u << 12))) continue;
        observe_actor(e);
        // A dismounted animal is touched until the game deletes it (linked_mount); then the end of begin() retires
        // its record.
        if (const auto mount = linked_mount(e)) observe_mount(e, mount);
    }
}
uintptr_t SceneRegistry::linked_mount(uintptr_t e) const {
    if (!mount_link.slot) return 0;
    const auto rider = rd<uintptr_t>(e + presence.actor), mount = rd<uintptr_t>(e + mount_link.slot);
    if (!rider || !mount || mount == rider || rd<uintptr_t>(mount + 0x70) != e) return 0;
    // While riding, the rider and the animal point at each other. The dismount (the appearance machine's state 0xf)
    // clears both links and plays the animal's leaving motion; the game keeps drawing it for about 2.8 s while it runs
    // off and fades (85 draw-step visits after each dismount). The entity's slot keeps the animal until the
    // game deletes it: the only deleter (0x10092880 in the local client, reached from the entity's release of its
    // sub-actors 0x10092910 and from the mount's re-creation in 0x1008F750) clears the slot in the same step, on the
    // game thread. So an animal whose links are both cleared is followed until then, as the game draws it.
    const auto rider_link = rd<uintptr_t>(rider + mount_link.link), mount_link_back = rd<uintptr_t>(mount + mount_link.link);
    return (rider_link == mount && mount_link_back == rider) || (!rider_link && !mount_link_back) ? mount : 0;
}
SceneObject *SceneRegistry::admitted_actor(uintptr_t actor) {
    const auto entity = rd<uintptr_t>(actor + 0x70);
    const auto index = entity ? rd<uint32_t>(entity + 0x74) : UINT32_MAX;
    if (index >= actor_index_end || rd<uintptr_t>(presence.entries + index * 4) != entity || !rd<uint32_t>(entity + presence.entity_id) ||
        (rd<uint32_t>(entity + entity_layout.exclusion) & (1u << 12))) return nullptr;
    if (rd<uintptr_t>(entity + presence.actor) == actor) return &observe_actor(entity);
    if (linked_mount(entity) == actor) return &observe_mount(entity, actor);
    return nullptr;
}
SceneObject &SceneRegistry::observe_actor(uintptr_t e) { return observe_body(e, rd<uintptr_t>(e + presence.actor), false); }
SceneObject &SceneRegistry::observe_mount(uintptr_t e, uintptr_t mount) { return observe_body(e, mount, true); }
SceneObject &SceneRegistry::observe_body(uintptr_t e, uintptr_t actor, bool mount) {
        const auto &text = actor_text;
        // The mount's record has its own producer (the entity's mount slot) and id, so it never shares the rider's.
        auto &o = touch(SceneFamily::Actor, mount ? e + mount_link.slot : e, rd<uint32_t>(e + presence.entity_id) | (mount ? scene_mount_id_bit : 0));
        o.entity = e;
        o.identity_producer = mount ? "rider's roster entry + linked mount slot (dismount site) + server id | 0x40000000 + scene epoch" :
            "logical roster + server id + observed reset + scene epoch";
        if (o.actor != actor) {
            if (actor) ++actor_reloads;
            ++o.asset_generation;
            // Retain copied data, but never revive source identities after a
            // selector release/reload even when the legacy handoff is off.
            o.native_ready = false; o.native_ready_model = 0;
#ifdef XI12_SCENE_DEBUG
            o.first_pose_qpc = o.first_assets_qpc = 0;
#endif
            o.shared_pose.reset(); o.owned_pose_model = o.owned_assets_model = 0;
            o.owned_assets_owner = o.owned_assets_revision = 0;
            o.owned_pose_frame = o.owned_pose_tick = UINT64_MAX;
        }
        o.asset_producer = "logical appearance input + resident handoff model / owned CPU geometry copy";
        o.actor = actor;
        const auto flags = rd<uint32_t>(e + entity_layout.selection);
        const bool hide_known = actor && actor_hide.bit;
        // Bit 0 is the per-frame "not drawn on the game camera" scratch bit and is no hide for
        // our views. Every other bit is a lasting cause (server or event hide, Mog House,
        // confrontation, rider waiting for its mount, listed-only NPC) and hides everywhere.
        o.native_hide_word = hide_known ? rd<uint16_t>(actor + actor_hide.offset) : uint16_t(0);
        const bool native_hidden = (o.native_hide_word & 0x1fe) != 0;
        const auto visibility = scene_actor_visibility(flags, (rd<uint32_t>(e + entity_layout.invisible) & 64) != 0,
                                                       hide_known, native_hidden);
        o.invisible = visibility.invisible; o.base_hidden = visibility.base_hidden;
        o.event_hidden = visibility.event_hidden; o.selection_hidden = visibility.selection_hidden;
        o.native_hide_known = visibility.native_hide_known; o.native_hidden = visibility.native_hidden;
        o.hidden = visibility.hidden;
        o.transform_producer = "logical position input (membership trace + reset layout); geometry has separate pose age";
        const auto input_position = rd<XMFLOAT3>(e + entity_layout.position);
        if (std::isfinite(input_position.x) && std::isfinite(input_position.y) && std::isfinite(input_position.z)) { o.origin = input_position; o.transform_frame = frame; }
        // The entity's appearance is the rider's look (gear). The mount's own body changes only with its actor and
        // model, which the actor and model checks above and below already follow.
        const auto appearance = mount ? 0 : scene_hash(reinterpret_cast<const void *>(e + entity_layout.appearance), 32);
        o.model = mount ? 0 : rd<uint16_t>(e + entity_layout.appearance);
        if (!mount && o.appearance_fingerprint != appearance) {
            o.appearance_fingerprint = appearance; ++o.asset_generation; o.empty_interaction = false; o.interaction_proxy = false;
            o.native_ready = false; o.native_ready_model = 0;
#ifdef XI12_SCENE_DEBUG
            o.first_pose_qpc = o.first_assets_qpc = 0;
#endif
            o.owned_animation.reset(); o.owned_pose.reset(); o.owned_assets.reset(); o.owned_deformation.reset();
            o.owned_cloth.clear(); o.owned_cloth_sources.clear(); o.owned_cloth_tick = UINT64_MAX; o.cloth_unseen_move = {};
            *o.owned_materials = {};
            o.actorless_continuity = false;
            o.shared_pose.reset(); o.owned_pose_model = o.owned_assets_model = 0; o.owned_assets_owner = o.owned_assets_revision = 0; o.owned_pose_frame = o.owned_pose_tick = UINT64_MAX; o.actor_ticks = 0;
        }
        if (!schedule_actor_pose)
            o.pose_producer = "existing CPU handoff / resident shadow deformation; no independent animation";
        if (!o.owned_materials->current(o.actor,o.owned_assets_model,actor_scene_ticks))
            o.material_producer = "handoff pass factors/textures fingerprint; original lighting still game-owned";
        if (actor) {
            actors[actor] = o.key;
            o.empty_interaction = empty_interaction_vtable && rd<uintptr_t>(actor) == empty_interaction_vtable;

            const auto getter = rd<uintptr_t>(rd<uintptr_t>(actor) + position_slot);
            auto [offset, first] = actor_position_offsets.try_emplace(getter, -1);
            if (first && text.matches(getter, "8D 81 ?? ?? ?? ?? C3")) offset->second = rd<int32_t>(getter + 2);
            if (offset->second >= 0) {
                const auto pos = rd<XMFLOAT3>(actor + offset->second);
                if (std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z)) { o.origin = pos; o.transform_frame = frame; }
            }
        }
        XMStoreFloat4x4(&o.world, XMMatrixTranslation(o.origin.x, o.origin.y, o.origin.z));
        return o;
}
#ifdef XI12_SCENE_DEBUG
void SceneRegistry::finish() {
    for (auto &[k, o] : objects) if (o.family == SceneFamily::Actor) {
        if (o.empty_interaction) { o.status = SceneStatus::Empty; o.reason = "empty-interaction; original query and gameplay callbacks retained"; }
        else if (o.interaction_proxy) { o.status = SceneStatus::InteractionProxy; o.reason = "interaction-proxy; original body and gameplay callbacks retained"; }
        else if (!o.geometry) { o.status = SceneStatus::Unsupported; o.reason = "no supported handoff geometry; registry marker only"; }
        else if (!o.actor || o.geometry_asset_generation != o.asset_generation || o.pose_frame != frame || o.model_visit_frame != frame || o.transform_frame != frame) { o.status = SceneStatus::Stale; o.reason = !o.actor ? "model budget release; logical transform current, owned geometry pose stale" : o.geometry_asset_generation != o.asset_generation ? "resource/appearance generation changed; retained geometry stale" : "animation freshness unqualified without a same-frame model visit"; }
        else { o.status = SceneStatus::Current; o.reason = "handoff geometry current; diagnostic shading"; }
    }
}
#endif
SceneObject *SceneRegistry::actor_record(uintptr_t actor) {
    const auto &index = actors; const auto i = index.find(actor); if (i == index.end()) return nullptr;
    const auto o = objects.find(i->second);
    return o != objects.end() && o->second.actor == actor ? &o->second : nullptr;
}
#ifdef XI12_SCENE_DEBUG
void SceneRegistry::model_visit(uintptr_t actor) {
    if (auto *o = actor_record(actor)) o->model_visit_frame = frame;
}
void SceneRegistry::actor_drawn(uintptr_t actor) {
    if (auto *o = actor_record(actor)) o->game_draw_frame = frame;
}
void SceneRegistry::actor_interaction_proxy(uintptr_t actor) {
    // The same proxy mesh also occurs on other visible entities (models 51
    // and 52). Match the logical model, not just its geometry.
    if (auto *o = actor_record(actor); o && rd<uint16_t>(o->entity + entity_layout.appearance) == 50)
        o->interaction_proxy = true;
}
#endif
void SceneRegistry::actor_scene_begin(float delta) {
    ++actor_scene_ticks; actor_scene_delta = delta;
}
void SceneRegistry::actor_scene_end() {
    if (!roster_ready || !in_world || !schedule_actor_pose) return;
    scan_actors();
    for (const auto &[key, object] : actor_objects) {
        auto &o = *object;
        if (!actor_background_consumer(o) || o.actor || o.hidden || !o.owned_animation ||
            o.last_native_scene_tick == actor_scene_ticks) continue;
        try {
            if (!o.owned_animation->advance(actor_scene_delta)) continue;
            auto pose = o.owned_animation->evaluate(o.key);
            if (!pose) continue;
            o.owned_pose = std::move(pose); o.owned_pose_frame = frame;
            o.owned_pose_tick = ++o.actor_ticks; ++o.actorless_ticks;
            o.actorless_continuity = true;
            o.pose_producer = "owned visual clock at native game-loop boundary; authoritative transform retained";
            deform_actor_snapshot(o);
        } catch (const std::runtime_error &) { o.owned_pose_tick = UINT64_MAX; }
    }
#ifdef XI12_SCENE_DEBUG
    if (actor_parity_probe) mount_probe();
#endif
}
#ifdef XI12_SCENE_DEBUG
void SceneRegistry::mount_probe() {
    // Only entities still in the roster are read (a retired record's entity is not touched). The entity offsets
    // +0x1BC (appearance state), +0xEE (motion state) and +0x170 (status) are those the appearance state machine
    // 0x1008B470 of the local client tests; measurement only.
    std::unordered_map<uintptr_t, bool> roster;
    for (unsigned i = 0; i < presence.limit; ++i) {
        const auto e = rd<uintptr_t>(presence.entries + i * 4);
        if (!e) continue;
        const auto id = rd<uint32_t>(e + presence.entity_id);
        if (id && id < 0x1000000u) roster[e] = true;
    }
    char text[320];
    for (auto &[key, o] : objects) {
        if (mount_probe_lines >= 900) return;
        if (o.family != SceneFamily::Actor || !o.entity || !roster.count(o.entity)) continue;
        const auto e = o.entity, a = o.actor;
        const auto main = rd<uintptr_t>(e + presence.actor), slot = mount_link.slot ? rd<uintptr_t>(e + mount_link.slot) : 0;
        const unsigned hide = a && actor_hide.bit ? rd<uint16_t>(a + actor_hide.offset) : 0xffffu;
        const float arrival = a ? rd<float>(a + 0x59c) : -1.f, near_fade = a ? rd<float>(a + 0x664) : -1.f;
        const bool drawable = o.owned_pose && o.owned_deformation && o.owned_pose_tick == o.actor_ticks &&
            o.owned_deformation->pose_tick == o.actor_ticks;
        snprintf(text, sizeof text, "id=%u actor=%08X main=%08X slot=%08X hide=%04X arrival=%.2f near=%.2f hidden=%d ready=%d continuity=%d drawable=%d model=%08X state=%u motion=%u status=%u",
            o.entity_id, unsigned(a), unsigned(main), unsigned(slot), hide, arrival, near_fade, int(o.hidden), int(o.native_ready),
            int(o.actorless_continuity), int(drawable), unsigned(a ? rd<uintptr_t>(a + 0x6b8) : 0), unsigned(rd<uint8_t>(e + 0x1bc)),
            unsigned(rd<uint8_t>(e + 0xee)), unsigned(rd<uint32_t>(e + 0x170)));
        if (o.mount_probe_last == text) continue;
        o.mount_probe_last = text; ++mount_probe_lines;
        log("native: scene mount probe frame=%llu tick=%llu %s", static_cast<unsigned long long>(frame), static_cast<unsigned long long>(actor_scene_ticks), text);
    }
}
#endif
#ifdef XI12_SCENE_DEBUG
// Measurement only: the pose we draw this tick against the palette the game
// publishes for its CPU readers (names, targeting, head-look).
bool SceneRegistry::measure_actor_parity(SceneObject &o, OwnedActorParity &parity) const {
    if (!o.actor || !o.owned_pose || !o.owned_assets || !o.owned_pose_model || o.owned_pose_tick != o.actor_ticks ||
        rd<uintptr_t>(o.actor + 0x6b8) != o.owned_pose_model) return false;
    const auto palette = rd<uintptr_t>(o.owned_pose_model + 0x14);
    if (!palette) return false;
    scene::PoseData native_pose = *o.owned_pose;
    memcpy(native_pose.matrices.data(), reinterpret_cast<const void *>(palette), native_pose.matrices.size() * sizeof(float));
    double max_error = 0; size_t worst = 0;
    for (size_t n = 0; n < native_pose.matrices.size(); ++n) {
        const double error = std::abs(double(o.owned_pose->matrices[n]) - native_pose.matrices[n]);
        if (!std::isfinite(error)) return false;
        if (error > max_error) { max_error = error; worst = n; }
    }
    const auto d = measure_owned_actor_displacement(*o.owned_assets, *o.owned_pose, native_pose);
    if (!d.vertices) return false;
    ++parity.samples; parity.last_cm = d.max * 100; parity.over_one_cm += d.max > .01;
    // Each sample over 1 cm, with what was going on (rare: 18 in about 36 700 own-character samples in
    // two tests); the first 100 per character. The worst bone's error is split into its rotation part (the 3x3) and
    // its translation (row 4); ours is also compared with the game's previous sample (ours late by a sample) and our
    // previous pose with the game's current one (ours early by a sample). Measured only here, at the game's draw visit:
    // in each frame the game poses a body at its draw visit before it runs that body's update, so a palette compared
    // right after our capture at the update return is the previous tick's. A second measuring point there (removed)
    // showed ours one tick ahead by construction: our previous pose equalled that palette exactly in 1 050 of 1 081
    // samples over 1 cm, while this point had none over 1 cm for any NPC.
    if (d.max > .01 && parity.over_one_cm <= 100) {
        const auto &look = o.owned_animation ? o.owned_animation->inputs().look : decltype(o.owned_animation->inputs().look){};
        const auto model = rd<uintptr_t>(o.actor + 0x6b8);
        const size_t bone = worst / 16 * 16;
        double rotation = 0, translation = 0;
        for (size_t k = 0; k < 16 && bone + k < native_pose.matrices.size(); ++k) {
            const double e = std::abs(double(o.owned_pose->matrices[bone + k]) - native_pose.matrices[bone + k]);
            if (k == 12 || k == 13 || k == 14) translation = (std::max)(translation, e);
            else if (k % 4 != 3) rotation = (std::max)(rotation, e);
        }
        double late = -1, early = -1;
        if (parity.previous_native.size() == native_pose.matrices.size()) {
            scene::PoseData other = native_pose; other.matrices = parity.previous_native;
            if (const auto e = measure_owned_actor_displacement(*o.owned_assets, *o.owned_pose, other); e.vertices) late = e.max * 100;
        }
        if (parity.previous_ours.size() == native_pose.matrices.size()) {
            scene::PoseData other = native_pose; other.matrices = parity.previous_ours;
            if (const auto e = measure_owned_actor_displacement(*o.owned_assets, other, native_pose); e.vertices) early = e.max * 100;
        }
        const auto &p = native_pose.position;
        // The place and turn our pose was taken with, against the actor's own (position and direction plus their
        // offsets, as the draw builds them) and the skeleton element the update writes: which input is a frame old.
        float ours_place[3]{}, ours_turn[3]{}, game_place[3], game_turn[3], element_place[3], element_turn[3];
        if (o.owned_animation) {
            memcpy(ours_place, o.owned_animation->inputs().state.position, sizeof ours_place);
            memcpy(ours_turn, o.owned_animation->inputs().state.direction, sizeof ours_turn);
        }
        for (int i = 0; i < 3; ++i) {
            game_place[i] = rd<float>(o.actor + 0x5fc + 4 * i) + rd<float>(o.actor + 0x60c + 4 * i);
            game_turn[i] = rd<float>(o.actor + 0x61c + 4 * i) + rd<float>(o.actor + 0x62c + 4 * i);
            element_place[i] = rd<float>(o.actor + 0x678 + 4 * i); element_turn[i] = rd<float>(o.actor + 0x688 + 4 * i);
        }
        log("native: scene actor parity over 1 cm id=%u frame=%llu cm=%.4f bone=%zu matrix_error=%.6f rotation_error=%.6f translation_error=%.6f cm_vs_game_previous=%.4f cm_ours_previous=%.4f position=%.3f,%.3f,%.3f look_ours=%u look_status=%u look_weight=%.4f game_look_weight=%.4f hide_word=%04X"
            " stepped=%d ours_place=%.4f,%.4f,%.4f game_place=%.4f,%.4f,%.4f element_place=%.4f,%.4f,%.4f ours_turn=%.5f,%.5f,%.5f game_turn=%.5f,%.5f,%.5f element_turn=%.5f,%.5f,%.5f",
            o.entity_id, static_cast<unsigned long long>(frame), d.max * 100, worst / 16, max_error, rotation, translation, late, early, p[0], p[1], p[2],
            unsigned(look.active), unsigned(look.status), double(look.weight),
            model ? double(rd<float>(model + 0xbc)) : -1.0, unsigned(o.native_hide_word), int(o.look_step_frame == frame),
            ours_place[0], ours_place[1], ours_place[2], game_place[0], game_place[1], game_place[2], element_place[0], element_place[1], element_place[2],
            ours_turn[0], ours_turn[1], ours_turn[2], game_turn[0], game_turn[1], game_turn[2], element_turn[0], element_turn[1], element_turn[2]);
        // What the pose was made of, for a gap that is not a frame's lag (seen with our own character
        // casting Geo-Regen as a geomancer, up to 96 cm on bones 78 and 90 for 2.5 s): the five bones off the most,
        // the weapon carry, and each motion node's layer, clip, time, weight, amount and next.
        std::vector<std::pair<double, size_t>> bones_off;
        for (size_t b = 0; b + 16 <= native_pose.matrices.size(); b += 16) {
            double e = 0;
            for (size_t k = 0; k < 16; ++k) e = (std::max)(e, std::abs(double(o.owned_pose->matrices[b + k]) - native_pose.matrices[b + k]));
            bones_off.push_back({e, b / 16});
        }
        std::partial_sort(bones_off.begin(), bones_off.begin() + (std::min)(size_t(5), bones_off.size()), bones_off.end(), std::greater<>());
        char detail[2400];
        int at = snprintf(detail, sizeof detail, "bones");
        for (size_t i = 0; i < (std::min)(size_t(5), bones_off.size()); ++i)
            at += snprintf(detail + at, sizeof detail - at, " %zu:%.3f", bones_off[i].second, bones_off[i].first);
        if (o.owned_animation) {
            const auto &in = o.owned_animation->inputs();
            at += snprintf(detail + at, sizeof detail - at, " carry=%d,%u,%u/%d,%u,%u nodes=%zu", int(in.carry[0].active), in.carry[0].grip,
                in.carry[0].carry, int(in.carry[1].active), in.carry[1].grip, in.carry[1].carry, in.nodes.size());
            for (const auto &n : in.nodes) {
                if (at >= int(sizeof detail) - 80) break;
                at += snprintf(detail + at, sizeof detail - at, " [%u %08llX %.2f %.3f %.3f %.3f]", n.state.layer,
                    static_cast<unsigned long long>(n.clip ? n.clip->id : 0), double(n.state.time), double(n.state.weight),
                    double(n.state.amount), double(n.state.next));
            }
        }
        // The game's own inputs at this draw visit, after it posed (the Geo-Regen gap is in the children of
        // the two hand bones, which the weapon carry rebuilds from the grip, while our capture held nothing): its
        // hold word and per-hand bytes, the carry ids in its weapon info block, the mask bytes of the five bones off
        // the most, and its motion nodes now (layer, the clip the handle names, time, weight).
        if (owned_carry.ready && model) {
            const auto engaged = rd<int16_t>(o.actor + owned_carry.engaged);
            const auto main = rd<int8_t>(o.actor + owned_carry.hands), sub = rd<int8_t>(o.actor + owned_carry.hands + 1);
            int ids[2]{-2, -2};
            const auto getter = rd<uintptr_t>(rd<uintptr_t>(o.actor) + 0x3d8);
            if (getter && rd<uint16_t>(getter) == 0x818d && rd<uint8_t>(getter + 6) == 0xc3) {
                const auto info = o.actor + rd<uint32_t>(getter + 2);
                ids[0] = rd<int8_t>(info + owned_carry.info[0]); ids[1] = rd<int8_t>(info + owned_carry.info[1]);
            }
            at += snprintf(detail + at, sizeof detail - at, " game: engaged=%d hands=%d,%d ids=%d,%d mask", int(engaged), int(main), int(sub), ids[0], ids[1]);
            const auto mask = rd<uintptr_t>(model + 0x1c);
            for (size_t i = 0; mask && i < (std::min)(size_t(5), bones_off.size()); ++i)
                at += snprintf(detail + at, sizeof detail - at, " %zu:%02X", bones_off[i].second, unsigned(rd<uint8_t>(mask + bones_off[i].second)));
            at += snprintf(detail + at, sizeof detail - at, " nodes");
            unsigned count = 0;
            for (unsigned layer = 0; layer < 7; ++layer)
                for (auto node = rd<uint32_t>(model + 0x28 + layer * 20); node && count < 32 && at < int(sizeof detail) - 60; node = rd<uint32_t>(node + 4), ++count) {
                    const auto handle = rd<uint32_t>(node + 0x34);
                    at += snprintf(detail + at, sizeof detail - at, " [%u %08X %.2f %.3f]", layer, handle ? rd<uint32_t>(handle) : 0u,
                        double(rd<float>(node + 0x24)), double(rd<float>(node + 0x10)));
                }
        }
        log("native: scene actor parity detail id=%u frame=%llu %s", o.entity_id, static_cast<unsigned long long>(frame), detail);
    }
    parity.previous_ours = o.owned_pose->matrices;
    parity.previous_native.swap(native_pose.matrices);
    parity.max_cm = (std::max)(parity.max_cm, parity.last_cm);
    parity.max_matrix_error = (std::max)(parity.max_matrix_error, max_error);
    if (parity.rejoin_pending) { parity.rejoin_pending = false; parity.rejoin_first_cm = parity.last_cm; }
    return true;
}
#endif
void SceneRegistry::actor_native_pose(uintptr_t actor, uint32_t wrapper) {
#ifdef XI12_SCENE_DEBUG
    auto *o = actor_parity_probe ? actor_record(actor) : nullptr;
    if (!o || !(rd<uint32_t>(wrapper + 0x30) & 0x10)) return;
    const bool rejoin = o->parity.rejoin_pending;
    if (measure_actor_parity(*o, o->parity) && rejoin)
        log("native: scene actor rejoin first native visit id=%u drawn_vs_native_max_cm=%.9g", o->entity_id, o->parity.last_cm);
#else
    (void)actor; (void)wrapper;
#endif
}
// Debug builds: the server id of a player's actor that has no record yet (a replacement body being built), or 0.
static uint32_t unadmitted_player(const SceneRegistry &r, uintptr_t actor, uint32_t entity_id_offset) {
    const auto entity = rd<uintptr_t>(actor + 0x70);
    const auto id = entity ? rd<uint32_t>(entity + entity_id_offset) : 0;
    return id && id < 0x1000000u && r.draw_probe_unadmitted_lines < 1500 ? id : 0;
}
void SceneRegistry::actor_sky_transform(uintptr_t actor) {
#ifndef XI12_TEST_ACTOR_ANIMATION
    if (auto *o = actor_record(actor)) ActorHandoff::scene_sky_transform(*o);
#else
    (void)actor;   // the registry tests build without the body handoff (as the include above)
#endif
}
void SceneRegistry::actor_draw_seen(uintptr_t actor, bool covered) {
#ifdef XI12_SCENE_DEBUG
    if (!actor_parity_probe) return;
    if (auto *o = actor_record(actor)) {
        o->draw_probe_drew = true; o->draw_probe_covered = covered;
        if (actor_consumers && o->consumer_gap_frame == frame) {
            ++o->consumer_returns; o->consumer_return_misses += !covered;
            if (o->consumer_returns <= 32) log("native: actor first consumer id=%u frame=%llu covered=%u cause=%s",
                o->entity_id, frame, unsigned(covered), actor_cause(*o) ? actor_cause(*o) : "none");
            o->consumer_gap_frame = UINT64_MAX;
        }
    }
    else if (const auto id = unadmitted_player(*this, actor, presence.entity_id)) {
        ++draw_probe_unadmitted_lines;
        log("native: scene actor draw probe unadmitted body draw id=%u actor=%08X frame=%llu", id, unsigned(actor), static_cast<unsigned long long>(frame));
    }
#else
    (void)actor; (void)covered;
#endif
}
void SceneRegistry::actor_draw_probe(uintptr_t actor) {
#ifdef XI12_SCENE_DEBUG
    // At each draw-step visit, before the game poses the body this frame: the palette the game last posed it with
    // (body model +0x6B8, palette +0x14) against its palette at the previous visit (game_step_cm) and against our copy
    // (ours_vs_game_cm), while our copy keeps a player's body the game is not ready to pose (actorless_continuity)
    // and for 40 visits after. A mount-up then shows whether the game's own drawing moves the rider onto the saddle
    // at once, as our copy does (68 to 95 cm in one test), or step by step. game_drew: the game came to draw the body
    // since the previous visit; ours_main: our copy replaced that draw (otherwise the main view showed the game's).
    // A player's actor with no record yet (the game builds a replacement body, as at a mount-up, while our record
    // keeps the old one on our clock): its visit, the model it has, and where its last palette and its body are.
    if (!actor_parity_probe) return;
    auto *o = actor_record(actor);
    if (!o) {
        if (const auto id = unadmitted_player(*this, actor, presence.entity_id)) {
            const auto model = rd<uintptr_t>(actor + 0x6b8);
            const auto palette = model ? rd<uintptr_t>(model + 0x14) : 0;
            ++draw_probe_unadmitted_lines;
            log("native: scene actor draw probe unadmitted visit id=%u actor=%08X frame=%llu model=%08X palette_root=%.3f,%.3f,%.3f body=%.3f,%.3f,%.3f",
                id, unsigned(actor), static_cast<unsigned long long>(frame), unsigned(model),
                palette ? rd<float>(palette + 48) : 0.f, palette ? rd<float>(palette + 52) : 0.f, palette ? rd<float>(palette + 56) : 0.f,
                rd<float>(actor + 0x998 + 48), rd<float>(actor + 0x998 + 52), rd<float>(actor + 0x998 + 56));
        }
        return;
    }
    if (actor_consumers) {
        if (o->consumer_visit_frame != UINT64_MAX && o->consumer_visit_frame + 1 < frame) o->consumer_gap_frame = frame;
        o->consumer_visit_frame = frame;
    }
    if (o->entity_id >= 0x1000000u) return;
    const bool drew = o->draw_probe_drew, covered = o->draw_probe_covered;
    o->draw_probe_drew = o->draw_probe_covered = false;
    if (o->actorless_continuity) o->draw_probe_after = 40;
    else if (!o->draw_probe_after) { o->draw_probe_previous.clear(); return; }
    else --o->draw_probe_after;
    const auto model = rd<uintptr_t>(actor + 0x6b8);
    const auto palette = model && model == o->owned_pose_model ? rd<uintptr_t>(model + 0x14) : 0;
    if (!palette || !o->owned_pose || !o->owned_assets || o->draw_probe_lines >= 400) return;
    scene::PoseData game = *o->owned_pose;
    memcpy(game.matrices.data(), reinterpret_cast<const void *>(palette), game.matrices.size() * sizeof(float));
    double step = -1;
    if (o->draw_probe_previous.size() == game.matrices.size()) {
        scene::PoseData previous = game; previous.matrices = o->draw_probe_previous;
        if (const auto e = measure_owned_actor_displacement(*o->owned_assets, previous, game); e.vertices) step = e.max * 100;
    }
    const auto ours = measure_owned_actor_displacement(*o->owned_assets, *o->owned_pose, game);
    const float *g = game.matrices.data() + 12, *u = o->owned_pose->matrices.data() + 12;
    ++o->draw_probe_lines;
    log("native: scene actor draw probe id=%u frame=%llu continuity=%d ready=%d game_drew=%d ours_main=%d game_step_cm=%.3f ours_vs_game_cm=%.3f game_root=%.3f,%.3f,%.3f ours_root=%.3f,%.3f,%.3f body=%.3f,%.3f,%.3f",
        o->entity_id, static_cast<unsigned long long>(frame), int(o->actorless_continuity), int(o->native_ready), int(drew), int(covered),
        step, ours.vertices ? ours.max * 100 : -1.0, g[0], g[1], g[2], u[0], u[1], u[2],
        rd<float>(actor + 0x998 + 48), rd<float>(actor + 0x998 + 52), rd<float>(actor + 0x998 + 56));
    o->draw_probe_previous = std::move(game.matrices);
#else
    (void)actor;
#endif
}
void SceneRegistry::actor_readiness(uintptr_t actor, bool ready) {
    if (!roster_ready) return;
    auto *record = admitted_actor(actor); if (!record) return;
    auto &o = *record;
    // The game's IsReadComplete (0x100D12E0 in build 0x6A7297F5): a pending body change (+0x8A4), any resource the
    // body has requested and not yet loaded (the list at +0x7E4), the model and one more resource. A body that keeps
    // its model and only waits for a newly requested file (the motion of a weapon draw or sheathe, an emote, a mount;
    // 2 to 3 frames) is still drawn and posed by the game meanwhile. Our copy of that body stays: the eye
    // views keep it, taken from the game's motion while the capture succeeds and moving on our clock when it
    // does not (actor_pose_snapshot; the game can start a new motion in the wait), the main view leaves
    // those frames to the game, and the game's next pose replaces ours. Releasing it here took the body out of both
    // eyes for those frames.
    if (o.native_ready && !ready && o.owned_animation && o.owned_assets) {
        const auto model = rd<uintptr_t>(actor + 0x6b8);
        if (model && model == o.owned_pose_model && model == o.owned_assets_model) {
            o.actorless_continuity = true;
            o.native_ready = false; o.native_ready_model = 0;
            return;
        }
    }
    if (o.native_ready && !ready) {
        ++o.asset_generation;
        o.shared_pose.reset(); o.owned_pose_model = o.owned_assets_model = 0;
        o.owned_assets_owner = o.owned_assets_revision = 0;
        o.owned_materials->release();
#ifdef XI12_SCENE_DEBUG
        o.first_pose_qpc = o.first_assets_qpc = 0;
#endif
    }
    o.native_ready = ready; o.native_ready_model = ready ? rd<uintptr_t>(actor + 0x6b8) : 0;
}
bool SceneRegistry::actor_inputs_ready(uintptr_t actor, uintptr_t model) {
    const auto *o = actor_record(actor);
    return o && o->native_ready && model && o->native_ready_model == model && !rd<uint8_t>(actor + 0x8a4);
}
bool SceneRegistry::actor_background_consumer(const SceneObject &o) const {
    if (!actor_consumers) return true;
    return actor_eye_consumer && (o.actor || vr_keep_unloaded_characters);
}
void SceneRegistry::actor_tick(uintptr_t actor, uint32_t model, uint32_t manager, uint32_t motion_start) {
    if (!roster_ready) return;
#ifdef XI12_SCENE_DEBUG
    {
        const auto entity = rd<uintptr_t>(actor + 0x70);
        const auto index = entity ? rd<uint32_t>(entity + 0x74) : UINT32_MAX;
        const uint8_t reason = !entity ? 1 : index >= actor_index_end ? 2 : rd<uintptr_t>(presence.entries + index * 4) != entity ? 3 :
            rd<uintptr_t>(entity + presence.actor) != actor && linked_mount(entity) != actor ? 4 : !rd<uint32_t>(entity + presence.entity_id) ? 5 :
            (rd<uint32_t>(entity + entity_layout.exclusion) & (1u << 12)) ? 6 : 0;
        if (reason && (rejected_ticks.size() < 512 || rejected_ticks.count(actor))) {
            auto &r = rejected_ticks[actor]; r.frame = frame; ++r.count; r.entity = entity; r.index = index; r.reason = reason;
        }
    }
#endif
    auto *record = admitted_actor(actor); if (!record) return;
    auto &o = *record; ++actor_update_ticks;
    o.last_native_scene_tick = actor_scene_ticks;
    ++o.actor_ticks;
    if (!actor_background_consumer(o)) {
        // The original motion queues still update. No pose/skin/material consumer exists until its draw visit.
        if (!o.owned_cloth.empty())
            for (unsigned c = 0; c < 3; ++c) o.cloth_unseen_move[c] += rd<float>(actor + owned_cloth_client.move + 4*c);
        return;
    }
    actor_pose_snapshot(actor, model, manager, motion_start, o.actor_ticks);
    if (o.actorless_continuity && o.owned_animation && o.owned_pose_tick != o.actor_ticks && !actor_inputs_ready(actor, model)) {
        // The game holds this body (a replacement actor, or the same one waiting for a file it requested) but cannot
        // pose it yet. Keep the retained visual moving until the game's first pose replaces it.
        try {
            if (o.owned_animation->advance(actor_scene_delta))
                if (auto pose = o.owned_animation->evaluate(o.key)) {
                    o.owned_pose = std::move(pose); o.owned_pose_frame = frame; o.owned_pose_tick = o.actor_ticks;
                    ++o.actorless_ticks; deform_actor_snapshot(o);
                }
        } catch (const std::runtime_error &) {}
    }
}
// The game's per-actor draw step sets this body's look target (actor +0x848) and steps its weight (model +0xBC)
// for this frame (0x100D5B20 in build 0x6A7297F5), then poses, easing the stored look point (model +0xB0) by this
// frame's steps. Our capture at the actor update, which comes after that draw step in each frame, replays the
// draw step's look as it was; the next draw step changes it again. So while a head turns, the pose captured at the
// update is one draw step late at the next draw (with our character locked on a walking NPC, 21 samples of
// 1.0 to 1.7 cm on the head, ours equal to the game's previous pose within 0.17 cm). Here, after the game has
// stepped target and weight and before it poses (and before our main-view draw), the capture is repeated with
// this frame's easing steps: the pose the game is about to compute. Only bodies whose head-look is on, or was on at
// the capture; the motion clocks are the same as at the update.
void SceneRegistry::actor_look_step(uintptr_t actor, uint32_t model, uint32_t manager, uint32_t motion_start,
                                    const float *position, const float *direction) {
    if (!actor_frame_steps || !roster_ready || !in_world || !schedule_actor_pose) return;
    auto *o = actor_record(actor);
    if (!o || actor_visual_hidden(*o) || !o->owned_animation || !o->owned_pose || !model || o->owned_pose_model != model ||
        o->owned_pose_tick != o->actor_ticks || !actor_inputs_ready(actor, model)) return; // not ready: ours moves on our clock
    // Repeated only where the draw step's inputs differ from our capture's. The body's place and direction: at every
    // draw the game's draw step builds the body's matrix from the actor's own position and direction (GetPos +0x5FC,
    // GetDir +0x61C, the arguments here) plus its place and turn offsets (+0x60C, +0x62C; discover_actor_placement).
    // The actor update writes the same sums into the skeleton element our capture reads (+0x678, +0x688), but once our
    // character has mounted and got off again a server move (the tests' !pos) lands after that update, so the element
    // was one frame old at the draw and our copy stood where the body had been (in one test: 0 late samples in 7
    // moves before a mount, 7 of 7 after). The offsets are not zero while a rider climbs onto its mount (in one test,
    // the position alone put our rider 62 cm off the saddle, closing over seconds as the offset does). The head-look:
    // the game steps target and weight at every draw step, so a body that is looking is taken again at each one,
    // including a second visit in the same frame (as at each gear change: the head one easing
    // step behind the game's, 3.4 cm).
    const auto &in = o->owned_animation->inputs();
    const auto weight = rd<float>(model + 0xbc);
    float place[3], turn[3];
    const bool drawn = position && direction && owned_placement_verified;
    for (int i = 0; i < 3; ++i) {
        place[i] = drawn ? position[i] + rd<float>(actor + 0x60c + 4 * i) : rd<float>(actor + 0x678 + 4 * i);
        turn[i] = drawn ? direction[i] + rd<float>(actor + 0x62c + 4 * i) : rd<float>(actor + 0x688 + 4 * i);
    }
    // A body the game lays on the ground (a dead one, or one of a seat class other than 3, actor +0x878) is placed
    // by a matrix the draw step builds from the smoothed ground direction it eases by
    // 0.1875 just before it poses (0x100D54D0 in build 0x6A7297F5): our update capture read the previous draw's
    // direction, one easing step late (stretches of up to 27 cm decaying by 0.81 a frame, ours equal to
    // the game's previous pose within 0.3 cm). So a changed placement matrix is also taken again here.
    const bool moved = std::memcmp(place, in.state.position, sizeof in.state.position) != 0 ||
                       std::memcmp(turn, in.state.direction, sizeof in.state.direction) != 0 ||
                       !o->owned_animation->placement_current(uint32_t(actor), place, turn);
    const bool looking = in.look.active || (weight != 0.f && weight != -1.f);
    if (!moved && (!looking || (o->look_step_frame == frame && weight == in.look.weight))) return;
    o->look_step_frame = frame;
    try {
        const char *cause = "pose capture refused";
        const float steps = actor_frame_steps();
        if (!o->owned_animation->capture(uint32_t(actor), model, manager, motion_start, &cause, steps, place, turn)) {   // (as the game's draw step eases)
            // Not this frame's pose any more: the game draws the body until the next update's capture.
            o->owned_pose.reset(); o->owned_deformation.reset(); o->pose_cause = cause; return;
        }
        auto pose = o->owned_animation->evaluate(model);
        if (!pose) { o->owned_pose.reset(); o->owned_deformation.reset(); o->pose_cause = "pose evaluation failed"; return; }
        o->owned_pose = std::move(pose); o->owned_pose_frame = frame; o->owned_deformation.reset();
        ++actor_look_steps;
        deform_actor_snapshot(*o); // cloth already stepped for this pose tick; not stepped again
    } catch (const std::runtime_error &error) {
        o->owned_pose.reset(); o->owned_deformation.reset(); o->pose_cause = scene_cause(error.what());
    }
}
void SceneRegistry::actor_pose_snapshot(uintptr_t actor, uint32_t model, uint32_t manager, uint32_t motion_start, uint64_t tick) {
    auto *o = actor_record(actor);
    if (!o) return;
    if (actor_visual_hidden(*o)) { o->pose_cause = "hidden by the game"; return; }
    if (!model) { o->pose_cause = "no model loaded yet"; return; }
    // A body that keeps its model and only waits for a file it requested (actor_readiness) is still posed by the game
    // meanwhile, and the game can turn it and start a new motion during the wait: in one test a Fomor Summoner and a
    // Combat Salvemixer noticing us waited 2 ticks while the game turned them and blended in their new motion, and our
    // copy, moving on its own clock with the old turn, was 6.7 to 23 cm off and jumped 33.7 cm when it rejoined. So
    // its motion and placement are still taken from the game's
    // whenever the capture succeeds (it refuses a clip that is not resident); otherwise our copy keeps moving on our
    // clock (actor_tick) until the game is ready.
    const bool waiting = schedule_actor_pose && !actor_inputs_ready(actor, model);
    if (waiting && !(o->actorless_continuity && o->owned_animation && o->owned_pose_model == model)) {
        o->pose_cause = "the game's body is not ready yet"; return;
    }
    if (tick == UINT64_MAX ? o->owned_pose_frame == frame : o->owned_pose_tick == tick) return;
    try {
        // On reload, keep the last snapshot until the new source is ready.
        // A fresh decoder also prevents address reuse from reviving old clips.
        std::shared_ptr<scene::PoseData> pose;
        const char *cause = "pose capture refused";
        if (!o->owned_animation || o->owned_pose_model != model) {
            auto animation = std::make_unique<OwnedActorAnimation>();
            if (!animation->capture(uint32_t(actor), model, manager, motion_start, &cause)) { o->pose_cause = cause; return; }
#ifndef XI12_TEST_ACTOR_ANIMATION
            if (share_actor_pose) pose = ActorHandoff::scene_shared_pose(*o, model, tick);
#endif
            if (!pose) pose = animation->evaluate(model);
            if (!pose) { o->pose_cause = "pose evaluation failed"; return; }
            o->owned_animation = std::move(animation); o->owned_pose_model = model;
        } else {
            if (!o->owned_animation->capture(uint32_t(actor), model, manager, motion_start, &cause)) { o->pose_cause = cause; return; }
#ifndef XI12_TEST_ACTOR_ANIMATION
            if (share_actor_pose) pose = ActorHandoff::scene_shared_pose(*o, model, tick);
#endif
            if (!pose) pose = o->owned_animation->evaluate(model);
            if (!pose) { o->pose_cause = "pose evaluation failed"; return; }
        }
        if (o->actorless_continuity && !waiting && o->owned_pose && o->owned_pose->matrices.size() == pose->matrices.size()) {
            // Measure the visible restart after our own clock (a reloaded model, or the same model the game was not
            // ready to pose); the game's pose is used unblended.
            double max_error = 0;
            for (size_t i = 0; i < pose->matrices.size(); ++i)
                max_error = (std::max)(max_error, std::abs(double(pose->matrices[i]) - o->owned_pose->matrices[i]));
            ++o->rejoin_count; o->rejoin_max_error = max_error;
#ifdef XI12_SCENE_DEBUG
            o->rejoin_displacement = o->owned_assets ? measure_owned_actor_displacement(*o->owned_assets, *o->owned_pose, *pose) : OwnedActorDisplacement{};
            o->parity.rejoin_pending = true; o->parity.rejoin_first_cm = -1;
            const auto &d = o->rejoin_displacement;
            log("native: scene actor rejoin id=%u restart_jump_max_cm=%.9g rms_cm=%.9g over_one_cm=%llu vertices=%llu actorless_ticks=%llu", o->entity_id, d.max * 100, d.rms * 100, d.over_one_cm, d.vertices, o->actorless_ticks);
#endif
        }
        o->owned_pose = std::move(pose); o->owned_pose_frame = frame;
        // Still waiting: if a later capture in the wait is refused, our copy goes on from this pose on our clock.
        if (!waiting) o->actorless_continuity = false;
        o->owned_pose_tick = tick; ++actor_pose_evaluations; o->pose_cause = nullptr;
#ifdef XI12_SCENE_DEBUG
        if (!o->first_pose_qpc) { LARGE_INTEGER stamp; QueryPerformanceCounter(&stamp); o->first_pose_qpc = stamp.QuadPart; }
#endif
        o->pose_producer = tick == UINT64_MAX ? "debug renderer-frame snapshot" : waiting ? "native actor-update return while the game waits for a file; original motion clock retained" : "native actor-update return; original motion clock retained";
        deform_actor_snapshot(*o);
    } catch (const std::runtime_error &error) {
        // Unsupported pose input retains its previous snapshot and stock path.
        o->pose_cause = scene_cause(error.what());
    }
}
bool SceneRegistry::actor_assets_needed(uintptr_t actor, uintptr_t model, uint64_t owner, uint64_t revision) {
    const auto *o = actor_record(actor);
    if (!o || !model) return false;
    // Refused lately for what its own data holds: reading it all again every tick would end the same way.
    if (o->refused_assets_model == model && o->refused_assets_owner == owner && o->refused_assets_revision == revision &&
        o->actor_ticks - o->refused_assets_tick < 30) return false;
    return !o->owned_assets || o->owned_assets_model != model || o->owned_assets_owner != owner || o->owned_assets_revision != revision;
}
void SceneRegistry::actor_assets_snapshot(uintptr_t actor, uintptr_t model, uint64_t owner, uint64_t revision, std::shared_ptr<OwnedActorAssets> assets) {
    if (auto *o = actor_record(actor); o && model && assets && !assets->parts.empty()) {
        o->owned_assets = std::move(assets); o->owned_assets_model = model; o->owned_assets_owner = owner; o->owned_assets_revision = revision;
        o->assets_cause = nullptr;
        if (o->entity && o->owned_assets->counter_proxy_mesh && rd<uint16_t>(o->entity+entity_layout.appearance)==50)
            o->interaction_proxy=true;
#ifdef XI12_SCENE_DEBUG
        if (!o->first_assets_qpc) { LARGE_INTEGER stamp; QueryPerformanceCounter(&stamp); o->first_assets_qpc = stamp.QuadPart; }
#endif
        deform_actor_snapshot(*o);
    }
}
const char *SceneRegistry::actor_cause(const SceneObject &o) const {
    if (o.family != SceneFamily::Actor) return "not an actor";
    if (!schedule_actor_pose) return "actor scheduling is off";
    if (o.empty_interaction) return "empty interaction object (door or trigger; no body to draw)";
    if (o.interaction_proxy) return "interaction proxy (tiny Auction Counter style mesh; left on the game's drawing)";
    if (o.hidden) return o.invisible ? "hidden: Invisible (drawn see-through, never lit or shadowing)" :
        o.selection_hidden ? "hidden: marked for unloading by the game (event bystander or hidden entity)" :
        (o.native_hide_word & 0x20) ? "hidden: different confrontation" :
        (o.native_hide_word & 0x40) ? "hidden: rider waiting for its mount" :
        (o.native_hide_word & 0x180) ? "hidden: listed-only NPC not on the server's list" :
        (o.native_hide_word & 0x18) ? "hidden: Mog House furniture or layout mode" :
        o.event_hidden ? "hidden: event script" : "hidden: server hide";
    if (!o.actor) return o.owned_pose && o.owned_assets ?
        (vr_keep_unloaded_characters ? "unloaded by the game: VR keep-unloaded extra enabled; retained geometry available to eyes and lighting; main view absent" :
            "unloaded by the game: main and eye views absent; retained geometry available to lighting only") :
        "no model loaded by the game (outside its model budget) and no copy taken yet";
    if (!o.native_ready) return o.pose_cause && o.owned_pose_tick != o.actor_ticks ? o.pose_cause : "the game's body is not ready yet";
    if (!o.owned_pose || o.owned_pose_tick != o.actor_ticks) return o.pose_cause ? o.pose_cause : "pose not captured this tick";
    if (!o.owned_assets || !o.owned_assets_model || o.owned_assets_model != o.owned_pose_model) return o.assets_cause ? o.assets_cause : "assets not captured";
    if (!o.owned_deformation || o.owned_deformation->pose_tick != o.actor_ticks) return "deformation not current";
    if (!o.owned_materials->current(o.actor, o.owned_assets_model, actor_scene_ticks)) return o.material_cause ? o.material_cause : "late material not published this tick";
    return nullptr;
}
void SceneRegistry::actor_excluded(uintptr_t actor, const char *cause) {
    if (auto *o = actor_record(actor)) o->pose_cause = cause;
}
void SceneRegistry::actor_assets_refused(uintptr_t actor, const char *cause, uintptr_t model, uint64_t owner, uint64_t revision) {
    auto *o = actor_record(actor);
    if (!o) return;
    o->assets_cause = cause;
    o->refused_assets_model = model; o->refused_assets_owner = owner; o->refused_assets_revision = revision; o->refused_assets_tick = o->actor_ticks;
}
void SceneRegistry::step_actor_cloth(SceneObject &o) {
    const auto &assets = *o.owned_assets;
    if (!assets.cloth_parts) { o.owned_cloth.clear(); return; }
    if (o.owned_cloth.size() != assets.cloth_parts) { o.owned_cloth.assign(assets.cloth_parts, {}); o.owned_cloth_tick = UINT64_MAX; }
    o.owned_cloth_sources.resize(assets.cloth_parts);
    if (o.owned_cloth_tick == o.owned_pose_tick) return;
    o.owned_cloth_tick = o.owned_pose_tick;
    const auto &client = owned_cloth_client;
    scene::ClothFrame f;
    f.matrices = o.owned_pose->matrices.data(); f.bones = uint32_t(o.owned_pose->matrices.size() / 16);
    f.spheres = assets.spheres.data(); f.sphere_count = uint32_t(assets.spheres.size());
    // The game's instance is only read while this actor still shows the model these assets came from.
    const bool live = o.actor && o.native_ready && o.owned_assets_model && rd<uintptr_t>(o.actor + 0x6b8) == o.owned_assets_model;
    if (live) {
        memcpy(f.moved, reinterpret_cast<const void *>(o.actor + client.move), sizeof f.moved);
        o.cloth_no_wind = rd<uint8_t>(o.actor + client.no_wind) != 0;
    }
    if (const auto zone = rd<uintptr_t>(client.zone)) {
        f.wind = !o.cloth_no_wind; f.wind_strength = rd<float>(zone + client.wind_strength);
        memcpy(f.wind_dir, reinterpret_cast<const void *>(zone + client.wind_direction), sizeof f.wind_dir);
    }
    for (float value : {f.moved[0], f.moved[1], f.moved[2], f.wind_strength, f.wind_dir[0], f.wind_dir[1], f.wind_dir[2]})
        if (!std::isfinite(value)) { memset(f.moved, 0, sizeof f.moved); f.wind = false; break; }
    // During an unseen interval the original only translates current/previous particles. The current move
    // belongs to the full step below, so remove it from the accumulated carry. Normals/sphere history stay put.
    if (actor_consumers && !actor_background_consumer(o)) {
        for (auto &state : o.owned_cloth) if (!state.reset)
            for (auto &p : state.particles) for (unsigned c = 0; c < 3; ++c) {
                const auto moved = o.cloth_unseen_move[c] - f.moved[c];
                p.cur[c] += moved; p.prev[c] += moved;
            }
        o.cloth_unseen_move = {};
    }
    size_t index = 0;
    for (const auto &part : assets.parts) {
        if (!part.cloth) continue;
        auto &source = o.owned_cloth_sources[index];
        auto &state = o.owned_cloth[index++];
        const uint32_t count = part.cloth->particles();
        // Game particle: 60 bytes; current position at +12, previous at +24, normal at +48.
        uintptr_t native = 0;
        if (live && part.native_node && !rd<uint8_t>(part.native_node + 0x3c) && rd<uint32_t>(part.native_node + 0x44) == count + 1)
            native = (rd<uintptr_t>(part.native_node + 0x40) + 15) & ~uintptr_t(15);
        if (native && (state.reset || state.particles.size() != count || source != part.native_node)) {
            // Take over where the game's simulation stands, once per game instance: the cloth
            // settles into different folds from different starts, so ours must start from the game's.
            source = part.native_node;
            state.particles.resize(count);
            for (uint32_t i = 0; i < count; ++i) {
                memcpy(state.particles[i].cur, reinterpret_cast<const void *>(native + i * 60 + 12), 12);
                memcpy(state.particles[i].prev, reinterpret_cast<const void *>(native + i * 60 + 24), 12);
                memcpy(state.particles[i].normal, reinterpret_cast<const void *>(native + i * 60 + 48), 12);
            }
            const auto spheres = part.cloth->spheres.size();
            state.sphere_prev.resize(spheres); state.sphere_prev_valid.assign(spheres, 1);
            if (spheres) memcpy(state.sphere_prev.data(), reinterpret_cast<const void *>(part.native_node + 0x48), spheres * 12);
            bool finite = true;
            for (const auto &q : state.particles) for (float value : q.cur) finite &= std::isfinite(value);
            state.reset = !finite;
#ifdef XI12_SCENE_DEBUG
            o.cloth_seeds += finite;
#endif
            // Then step as usual: the game takes its own step for this frame when it draws,
            // with the same pose, so both stay on the same step count.
        }
#ifdef XI12_SCENE_DEBUG
        // Compare only where the game also simulates: it draws the body (no suppression) and visited the model.
        const bool compare = actor_parity_probe && !actor_body_suppression && native && o.model_visit_frame == frame && state.particles.size() == count;
        const auto measure = [&](OwnedActorParity &parity) {
            double worst = 0;
            for (uint32_t i = 0; i < count; ++i) {
                double square = 0;
                for (unsigned c = 0; c < 3; ++c) { const double d = double(state.particles[i].cur[c]) - rd<float>(native + i * 60 + 12 + c * 4); square += d * d; }
                worst = (std::max)(worst, std::sqrt(square));
            }
            ++parity.samples; parity.last_cm = worst * 100; parity.over_one_cm += worst > .01;
            parity.max_cm = (std::max)(parity.max_cm, parity.last_cm);
        };
        if (compare) measure(o.cloth_parity_before);
#endif
        scene::cloth_step(*part.cloth, state, f);
#ifdef XI12_SCENE_DEBUG
        ++o.cloth_steps;
        if (compare) measure(o.cloth_parity);
#endif
    }
}
void SceneRegistry::deform_actor_snapshot(SceneObject &o) {
    const bool current = o.owned_pose_tick == UINT64_MAX ? o.owned_pose_frame == frame : o.owned_pose_tick == o.actor_ticks;
    if (!o.owned_pose || !current || !o.owned_assets ||
        (o.actor && !o.actorless_continuity && (!o.owned_pose_model || o.owned_pose_model != o.owned_assets_model))) return;
    if (o.owned_deformation && o.owned_deformation->frame == o.owned_pose_frame && o.owned_deformation->pose_tick == o.owned_pose_tick &&
        o.owned_deformation->assets_owner == o.owned_assets_owner &&
        o.owned_deformation->assets_revision == o.owned_assets_revision) return;
    step_actor_cloth(o);
    auto deformation = deform_owned_actor(*o.owned_assets, *o.owned_pose, &o.owned_cloth, actor_gpu_skin);
    if (!deformation) return;
    if (actor_gpu_skin) deformation->gpu_pose = o.owned_pose;
    deformation->frame = o.owned_pose_frame; deformation->pose_tick = o.owned_pose_tick;
    deformation->assets_owner = o.owned_assets_owner;
    deformation->assets_revision = o.owned_assets_revision; o.owned_deformation = std::move(deformation);
}
void SceneRegistry::resource_retired(uintptr_t actor) {
    if (auto *o = actor_record(actor)) {
        ++o->asset_generation; o->actor = 0;
        o->native_ready = false; o->native_ready_model = 0;
        o->owned_materials->release();
        o->shared_pose.reset(); o->owned_pose_model = o->owned_assets_model = 0; o->owned_assets_owner = o->owned_assets_revision = 0; o->owned_pose_frame = o->owned_pose_tick = UINT64_MAX;
    }
}
#ifdef XI12_SCENE_DEBUG
void SceneRegistry::actor_geometry(uintptr_t actor, uintptr_t model, std::shared_ptr<SceneGeometry> geometry, uint64_t material) {
    auto *record = actor_record(actor); if (!record || !geometry || geometry->triangles.empty()) return;
    auto &o = *record;
    if (o.asset != model) { o.asset = model; ++o.asset_generation; }
    geometry->fingerprint = scene_hash(geometry->positions.data(), geometry->positions.size() * 12) ^ scene_hash(geometry->triangles.data(), geometry->triangles.size() * 4);
    if (!o.geometry || o.geometry->fingerprint != geometry->fingerprint) { ++o.pose_version; o.geometry = std::move(geometry); }
    o.pose_frame = frame; o.geometry_asset_generation = o.asset_generation; o.world_space_geometry = true; o.geometry_origin = o.origin;
    if (o.material_fingerprint != material) { o.material_fingerprint = material; ++o.material_version; }
}
void SceneRegistry::observe_draw(VertexBuffer8 *buffer, const D3DMATRIX &world) {
    XMFLOAT4X4 matrix; memcpy(&matrix, &world, 64);
    const auto i = draw_sources.find(source_key(uintptr_t(buffer), matrix));
    if (i == draw_sources.end()) return;
    // find, not operator[]: a transport retired between full passes keeps its key here until the next full pass.
    for (const auto k : i->second) if (const auto o = objects.find(k); o != objects.end()) o->second.game_draw_frame = frame;
}
#endif
void SceneRegistry::reset_entity(uintptr_t entity) {
    const auto i = objects.find(key(SceneFamily::Actor, entity)); if (i == objects.end()) return;
    const auto &o = i->second;
    // Constructors enter reset before registration. Never follow their uninitialized actor field.
    bool registered = false;
    for (unsigned n = 0; n < presence.limit; ++n) if (rd<uintptr_t>(presence.entries + 4 * n) == entity) { registered = true; break; }
    if (!registered || rd<uint32_t>(entity + presence.entity_id) != o.entity_id) return;
    actor_objects.erase(i->first); objects.erase(i); ++resets;
    if (mount_link.slot) {
        const auto mount = key(SceneFamily::Actor, entity + mount_link.slot);
        actor_objects.erase(mount); objects.erase(mount);
    } // its mount goes with it
}
#ifdef XI12_SCENE_DEBUG
void SceneRegistry::dump(const std::wstring &path) const {
    FILE *f = _wfopen(path.c_str(), L"w"); if (!f) return;
    SceneStatusCounts counts{};
    size_t hidden = 0, evicted = 0, drawn = 0, unlocated = 0;
    for (const auto &[k,o] : objects) { ++counts[unsigned(o.status)]; hidden += o.hidden; evicted += o.family == SceneFamily::Actor && !o.actor; drawn += o.game_draw_frame == frame; unlocated += o.family == SceneFamily::Actor && !o.transform_frame; }
    fprintf(f, "{\"interaction_proxies\":%zu,", counts[4]);
    fprintf(f, "\"pending_texture_slots\":%zu,", pending_texture_slots.size());
    fprintf(f, "\"actor_update_ticks\":%llu,\"actor_pose_evaluations\":%llu,\"actor_look_steps\":%llu,", actor_update_ticks, actor_pose_evaluations, actor_look_steps);
    fprintf(f, "\"draw_comparison\":\"positive buffer/world or native handoff submit matches only; null is unqualified, not GPU visibility\",\"model_limit\":%d,\"model_selected\":%d,", entity_layout.budget_limit ? rd<int32_t>(entity_layout.budget_limit) : -1, entity_layout.budget_count ? rd<int32_t>(entity_layout.budget_count) : -1);
    fprintf(f, "\"renderer\":%u,\"epoch\":%llu,\"frame\":%llu,\"objects\":%zu,\"current\":%zu,\"stale\":%zu,\"unsupported\":%zu,\"empty\":%zu,\"hidden\":%zu,\"actorless\":%zu,\"game_drawn\":%zu,\"unlocated\":%zu,\"resets\":%llu,\"retirements\":%llu,\"actor_reloads\":%llu,\"coverage\":\"%s\",\"incremental\":%s,\"full_passes\":%llu,\"dynamic\":%zu,\"lit\":%zu,\"grid_members\":%zu,\"entries\":[\n", unsigned(renderer), epoch, frame, objects.size(), counts[0],counts[1],counts[2],counts[3],hidden,evicted,drawn,unlocated,resets,retirements,actor_reloads,coverage_reason,incremental?"true":"false",full_passes,dynamic.size(),lit.size(),grid.members.size());
    bool first = true;
    for (const auto &[k,o] : objects) {
        fprintf(f, "%s{\"key\":%llu,\"id\":%u,\"generation\":%llu,\"asset_generation\":%llu,\"geometry_asset_generation\":%llu,\"pose_version\":%llu,\"material_version\":%llu,\"family\":\"%s\",\"status\":\"%s\",\"reason\":\"%s\",\"entity\":%u,\"actor\":%u,\"asset\":%u,\"hidden\":%s,\"invisible\":%s,\"event_hidden\":%s,\"selection_hidden\":%s,\"position\":[%.6f,%.6f,%.6f],\"transform_frame\":%llu,\"pose_frame\":%llu,\"game_drawn\":%s,\"model_visited\":%s,\"vertices\":%zu,\"triangles\":%zu,\"producers\":{\"identity\":\"%s\",\"asset\":\"%s\",\"transform\":\"%s\",\"pose\":\"%s\",\"material\":\"%s\"},\"world\":[", first ? "" : ",\n", k,o.entity_id,o.generation,o.asset_generation,o.geometry_asset_generation,o.pose_version,o.material_version,families[unsigned(o.family)],scene_status_names[unsigned(o.status)],o.reason,unsigned(o.entity),unsigned(o.actor),unsigned(o.asset),o.hidden?"true":"false",o.invisible?"true":"false",o.event_hidden?"true":"false",o.selection_hidden?"true":"false",o.origin.x,o.origin.y,o.origin.z,o.transform_frame,o.pose_frame,o.game_draw_frame==frame?"true":"null",o.model_visit_frame==frame?"true":"null",o.geometry?o.geometry->positions.size():0,o.geometry?o.geometry->triangles.size()/3:0,o.identity_producer,o.asset_producer,o.transform_producer,o.pose_producer,o.material_producer);
        for (unsigned n = 0; n < 16; ++n) fprintf(f, "%s%.7g", n?",":"", reinterpret_cast<const float *>(&o.world)[n]);
        fprintf(f, "],\"hidden_at_draw\":%s,\"base_hidden\":%s,\"native_hide_word\":%u,\"native_hide_known\":%s,\"native_hidden\":%s,\"classification\":\"%s\"", o.hidden_at_draw?"true":"false", o.base_hidden?"true":"false", unsigned(o.native_hide_word), o.native_hide_known?"true":"false", o.native_hidden?"true":"false", o.empty_interaction?"empty-interaction":o.interaction_proxy?"interaction-proxy":"unclassified");
        if (o.local_light_count || o.eye_local_light_count)
            fprintf(f, ",\"light_keys\":[%u,%u,%u,%u],\"light_count\":%u,\"eye_light_keys\":[%u,%u,%u,%u],\"eye_light_count\":%u", o.local_light_keys[0], o.local_light_keys[1], o.local_light_keys[2], o.local_light_keys[3], o.local_light_count, o.eye_local_light_keys[0], o.eye_local_light_keys[1], o.eye_local_light_keys[2], o.eye_local_light_keys[3], o.eye_local_light_count);
        actor_view_fade_dump(f,o); // Primary runtime registry; normal confirmation uses standard transport, not a detached inspector.
        fprintf(f, ",\"owned_pose_frame\":%lld,\"owned_pose_bones\":%zu,\"owned_pose_hash\":%llu", o.owned_pose_frame == UINT64_MAX ? -1ll : static_cast<long long>(o.owned_pose_frame), o.owned_pose ? o.owned_pose->matrices.size() / 16 : 0, o.owned_pose ? scene_hash(o.owned_pose->matrices.data(), o.owned_pose->matrices.size() * sizeof(float)) : 0);
        fprintf(f, ",\"actor_ticks\":%llu,\"owned_pose_tick\":%lld,\"native_ready\":%s,\"native_ready_model\":%u", o.actor_ticks, o.owned_pose_tick == UINT64_MAX ? -1ll : static_cast<long long>(o.owned_pose_tick), o.native_ready?"true":"false", unsigned(o.native_ready_model));
        fprintf(f, ",\"consumer_returns\":%llu,\"consumer_return_misses\":%llu", o.consumer_returns, o.consumer_return_misses);
        static const OwnedActorMaterials no_materials;   // (a scenery piece has none: its empty values are written, as before)
        const auto &mat = o.owned_materials ? *o.owned_materials : no_materials;
        fprintf(f, ",\"late_material_native_checks\":%llu,\"late_material_native_failures\":%llu", mat.native_checks, mat.native_failures);
        fprintf(f, ",\"late_material\":{\"tick\":%llu,\"publications\":%llu,\"ambient\":%u,\"fog\":[%u,%u,%u],\"selection\":%u,\"pulse\":%u,\"groups\":[", mat.tick, mat.publications, mat.ambient, mat.material.state[scene::FogColor], mat.material.state[scene::FogStart], mat.material.state[scene::FogEnd], mat.selection, mat.pulse);
        for (unsigned n=0;n<mat.groups.size();++n) fprintf(f,"%s%u",n?",":"",mat.groups[n]);
        fprintf(f,"],\"light_keys\":[%u,%u,%u,%u]",mat.light_keys[0],mat.light_keys[1],mat.light_keys[2],mat.light_keys[3]);
        if (const auto *keys = o.actor && lamps ? lamps->body_keys(o.actor) : nullptr) fprintf(f,",\"body_lamp_keys\":[%u,%u,%u,%u]",(*keys)[0],(*keys)[1],(*keys)[2],(*keys)[3]);
        fprintf(f,",\"lights\":[");
        for (unsigned n=0;n<mat.material.light_count;++n) { fprintf(f,"%s[",n?",":""); const auto *words=reinterpret_cast<const uint32_t *>(&mat.material.lights[n]); for(unsigned w=0;w<sizeof(scene::Light)/4;++w) fprintf(f,"%s%u",w?",":"",words[w]); fprintf(f,"]"); }
        fprintf(f,"]}");
        fprintf(f, ",\"visual_clock_issue\":\"%s\",\"visual_clock_delta\":%.9g", o.owned_animation && o.owned_animation->clock_issue() ? o.owned_animation->clock_issue() : "none", actor_scene_delta);
        // Head-look in our last capture: whether our copy turned the head, and the weight the game had set.
        // Only for bodies we copy: other actor classes (an interaction-only NPC, where reading one crashed) are smaller,
        // so +0x6b8 is not a model there.
        if (o.owned_animation) {
            const auto &look = o.owned_animation->inputs().look;
            fprintf(f, ",\"look\":{\"ours\":%s,\"status\":%u,\"weight\":", look.active ? "true" : "false", look.status);
            number(f, look.weight);
            fputc('}', f);
            const auto model = o.actor && readable(o.actor, 0x6bc) ? rd<uintptr_t>(o.actor + 0x6b8) : 0;
            if (model && readable(model, 0xc0)) { fputs(",\"game_look_weight\":", f); number(f, rd<float>(model + 0xbc)); }
        }
        fprintf(f, ",\"actor_scene_tick\":%llu,\"actorless_ticks\":%llu,\"actorless_continuity\":%s,\"rejoin_count\":%llu,\"rejoin_max_error\":%.9g", actor_scene_ticks, o.actorless_ticks, o.actorless_continuity?"true":"false", o.rejoin_count, o.rejoin_max_error);
        { const auto &d = o.rejoin_displacement;
          fprintf(f, ",\"rejoin_restart_jump\":{\"vertices\":%llu,\"max_cm\":%.9g,\"rms_cm\":%.9g,\"over_one_cm\":%llu}", d.vertices, d.max * 100, d.rms * 100, d.over_one_cm); }
        if (o.owned_assets && o.owned_assets->cloth_parts && o.owned_cloth.size() == o.owned_assets->cloth_parts) {
            // Particle-level view for diagnosing the cloth port: ours against the game's instance.
            const auto &client = owned_cloth_client; const auto zone = rd<uintptr_t>(client.zone);
            const bool live = o.actor && o.native_ready && o.owned_assets_model && rd<uintptr_t>(o.actor + 0x6b8) == o.owned_assets_model;
            fprintf(f, ",\"cloth_debug\":{\"live\":%s,\"wind_strength\":", live?"true":"false");
            number(f, zone ? rd<float>(zone + client.wind_strength) : 0.f);
            fputs(",\"wind_direction\":[", f);
            for (unsigned c = 0; c < 3; ++c) { if (c) fputc(',', f); number(f, zone ? rd<float>(zone + client.wind_direction + c * 4) : 0.f); }
            fputs("],\"moved\":[", f);
            for (unsigned c = 0; c < 3; ++c) { if (c) fputc(',', f); number(f, live ? rd<float>(o.actor + client.move + c * 4) : 0.f); }
            fputs("],\"parts\":[", f);
            size_t index = 0; bool first_part = true;
            for (const auto &part : o.owned_assets->parts) {
                if (!part.cloth) continue;
                const auto &spec = *part.cloth; const auto &state = o.owned_cloth[index++];
                const uint32_t count = spec.particles();
                const uintptr_t node = live ? part.native_node : 0;
                const uintptr_t native = node ? (rd<uintptr_t>(node + 0x40) + 15) & ~uintptr_t(15) : 0;
                fprintf(f, "%s{\"one\":%u,\"two\":%u,\"pins\":[%u,%u],\"edges\":%zu,\"group1\":%u,\"k\":[%.9g,%.9g],\"damping\":%.9g,\"gravity\":%.9g,\"inertia\":%.9g,\"required_bones\":%u,\"native_reset\":%d,\"native_count\":%d,\"spheres\":[",
                    first_part?"":",", spec.one, spec.two, spec.pins_one, spec.pins_two, spec.edges.size(), spec.group1, spec.k[0], spec.k[1], spec.damping, spec.gravity, spec.inertia, spec.required_bones,
                    node ? int(rd<uint8_t>(node + 0x3c)) : -1, node ? int(rd<uint32_t>(node + 0x44)) : -1);
                // The game's values are written as they are, a non-number as null (valid JSON).
                // While the game's reset flag is set it has not stepped this cloth since it was loaded or
                // last reset, and its sphere history is memory the game never wrote (game step 0x10023be0 sweeps from
                // it unchecked); the counts say whether the game's own state holds non-numbers.
                uint32_t prev_nonfinite = 0, particle_nonfinite = 0;
                for (size_t n = 0; n < spec.spheres.size(); ++n) {
                    const auto slot = spec.spheres[n]; const auto *sphere = slot < o.owned_assets->spheres.size() ? &o.owned_assets->spheres[slot] : nullptr;
                    fprintf(f, "%s{\"slot\":%u,\"bone\":%d,\"radius\":%.9g,\"offset\":[%.9g,%.9g,%.9g],\"prev\":[", n?",":"", slot, sphere?sphere->bone:-99999, sphere&&std::isfinite(sphere->radius)?sphere->radius:-1.f,
                        sphere&&std::isfinite(sphere->offset[0])?sphere->offset[0]:0.f, sphere&&std::isfinite(sphere->offset[1])?sphere->offset[1]:0.f, sphere&&std::isfinite(sphere->offset[2])?sphere->offset[2]:0.f);
                    for (unsigned c = 0; c < 3; ++c) { if (c) fputc(',', f); number(f, n < state.sphere_prev.size() ? state.sphere_prev[n][c] : 0.f); }
                    fputs("],\"native_prev\":", f);
                    if (!node) fputs("null", f);
                    else {
                        fputc('[', f);
                        for (unsigned c = 0; c < 3; ++c) { const float v = rd<float>(node + 0x48 + n * 12 + c * 4); prev_nonfinite += !std::isfinite(v); if (c) fputc(',', f); number(f, v); }
                        fputc(']', f);
                    }
                    fputc('}', f);
                }
                fprintf(f, "],\"bones\":[");
                for (size_t n = 0; n < spec.bones.size(); ++n) fprintf(f, "%s%u", n?",":"", spec.bones[n]);
                fprintf(f, "],\"particles\":[");
                for (uint32_t n = 0; n < count && n < state.particles.size(); ++n) {
                    const auto &q = state.particles[n];
                    fprintf(f, "%s[", n?",":"");
                    for (unsigned c = 0; c < 3; ++c) { number(f, q.cur[c]); fputc(',', f); }
                    // The game's particle: current, previous, then the third vector (normal), 60 bytes apart.
                    static constexpr unsigned offsets[9] = {12, 16, 20, 0, 4, 8, 24, 28, 32};
                    for (unsigned c = 0; c < 9; ++c) {
                        const float v = native ? rd<float>(native + n * 60 + offsets[c]) : 0.f;
                        particle_nonfinite += !std::isfinite(v);
                        if (c) fputc(',', f);
                        number(f, v);
                    }
                    fputc(']', f);
                }
                fprintf(f, "],\"native_prev_nonfinite\":%u,\"native_particle_nonfinite\":%u}", prev_nonfinite, particle_nonfinite); first_part = false;
            }
            fprintf(f, "]}");
        }
        fprintf(f, ",\"cloth_before\":{\"parity_samples\":%llu,\"parity_samples_over_one_cm\":%llu,\"parity_max_cm\":%.9g,\"parity_last_cm\":%.9g}", o.cloth_parity_before.samples, o.cloth_parity_before.over_one_cm, o.cloth_parity_before.max_cm, o.cloth_parity_before.last_cm);
        fprintf(f, ",\"parity\":{\"samples\":%llu,\"samples_over_one_cm\":%llu,\"max_cm\":%.9g,\"last_cm\":%.9g,\"max_matrix_error\":%.9g,\"rejoin_first_cm\":%.9g}", o.parity.samples, o.parity.over_one_cm, o.parity.max_cm, o.parity.last_cm, o.parity.max_matrix_error, o.parity.rejoin_first_cm);
#ifndef XI12_TEST_ACTOR_ANIMATION
        ActorHandoff::scene_shared_dump(f, o);
#endif
        { const auto *cause = actor_cause(o); fprintf(f, ",\"owned_cause\":\"%s\"", cause ? cause : ""); }
        fprintf(f, ",\"cloth\":{\"parts\":%u,\"seeds\":%llu,\"steps\":%llu,\"no_wind\":%s,\"parity_samples\":%llu,\"parity_samples_over_one_cm\":%llu,\"parity_max_cm\":%.9g,\"parity_last_cm\":%.9g}", o.owned_assets ? o.owned_assets->cloth_parts : 0, o.cloth_seeds, o.cloth_steps, o.cloth_no_wind?"true":"false", o.cloth_parity.samples, o.cloth_parity.over_one_cm, o.cloth_parity.max_cm, o.cloth_parity.last_cm);
        // Other actor classes keep unrelated data at these offsets; never print a non-number.
        const auto opacity = [&](uint32_t offset) { const float v = o.actor ? rd<float>(o.actor + offset) : -1.f; return std::isfinite(v) ? v : -1.f; };
        fprintf(f, ",\"pose_cause\":\"%s\",\"assets_cause\":\"%s\",\"material_cause\":\"%s\",\"arrival_alpha\":%.9g,\"near_alpha\":%.9g", o.pose_cause ? o.pose_cause : "", o.assets_cause ? o.assets_cause : "", o.material_cause ? o.material_cause : "", opacity(0x59c), opacity(0x664));
        // The body colour (actor +0x660; the draw keeps its red, green and blue: actor_appearance.hpp).
        fprintf(f, ",\"body_colour\":%u", o.actor ? unsigned(rd<uint32_t>(o.actor + 0x660)) : 0u);
        fprintf(f, ",\"owned_actor_parts\":%zu,\"owned_assets_revision\":%llu,\"first_pose_qpc\":%llu,\"first_assets_qpc\":%llu", o.owned_assets ? o.owned_assets->parts.size() : 0, o.owned_assets_revision, o.first_pose_qpc, o.first_assets_qpc);
        fprintf(f, ",\"owned_recipes\":[");
        if (o.owned_assets) for (size_t p = 0; p < o.owned_assets->parts.size(); ++p) {
            const auto &part = o.owned_assets->parts[p];
            fprintf(f, "%s{\"hidden_groups\":%u,\"reflective\":%s,\"passes\":[", p?",":"", part.authored_groups, part.reflective?"true":"false");
            for (size_t n = 0; n < part.recipes.size(); ++n) {
                const auto &r = part.recipes[n];
                fprintf(f, "%s{\"first\":%u,\"count\":%u,\"topology\":%u,\"mirror\":%u,\"texture\":%llu,\"authored\":[", n?",":"", r.draw.first, r.draw.count, r.draw.topology, r.draw.mirror, r.draw.textures[0]);
                for (unsigned a = 0; a < 11; ++a) fprintf(f, "%s%u", a?",":"", r.authored[a]);
                fprintf(f, "]}");
            }
            fprintf(f, "]}");
        }
        fprintf(f, "]");
        fprintf(f, ",\"owned_deformation_frame\":%lld,\"owned_deformation_parts\":%zu", o.owned_deformation ? static_cast<long long>(o.owned_deformation->frame) : -1ll, o.owned_deformation ? o.owned_deformation->parts.size() : 0);
        if (o.actor && o.owned_pose_model && o.owned_pose && (o.owned_pose_tick == UINT64_MAX ? o.owned_pose_frame == frame : o.owned_pose_tick == o.actor_ticks) && o.model_visit_frame == frame) {
            const auto palette = rd<uintptr_t>(o.owned_pose_model + 0x14);
            if (palette) {
                size_t unequal = 0; double max_error = 0; bool finite = true;
                for (size_t n = 0; n < o.owned_pose->matrices.size(); ++n) {
                    const float original = rd<float>(palette + n * sizeof(float)), owned = o.owned_pose->matrices[n];
                    unequal += std::memcmp(&original, &owned, sizeof(float)) != 0;
                    if (!std::isfinite(original) || !std::isfinite(owned)) finite = false;
                    else max_error = (std::max)(max_error, std::abs(double(original) - double(owned)));
                }
                fprintf(f, ",\"pose_compared_words\":%zu,\"pose_unequal_words\":%zu,\"pose_max_abs_error\":%.9g,\"pose_all_finite\":%s", o.owned_pose->matrices.size(), unequal, max_error, finite?"true":"false");
            }
        }
        fprintf(f, ",\"owned_scenery\":%s",o.owned?"true":"false");
        fprintf(f, ",\"rigid_native_calls\":%llu,\"rigid_suppressed_draws\":%llu",o.rigid_native_calls,o.rigid_suppressed_draws);
        fprintf(f, ",\"lod_assets\":[%u,%u,%u],\"lod_distance\":[%.7g,%.7g],\"reverse_cull\":%s,\"alpha_mode\":%d,\"area\":%u,\"admission\":\"%s\",\"local_light_ids\":[%u,%u,%u,%u],\"local_lights_ready\":%s,\"local_light_count\":%u,\"eye_local_lights_ready\":%s,\"eye_local_light_count\":%u", o.lods[0] ? unsigned(o.lods[0]->source) : 0, o.lods[1] ? unsigned(o.lods[1]->source) : 0, o.lods[2] ? unsigned(o.lods[2]->source) : 0, o.lod_distance[0], o.lod_distance[1], o.reverse_cull?"true":"false", o.alpha_mode, unsigned(o.area), o.admission==SceneryAdmission::NotScenery?"not_scenery":o.admission==SceneryAdmission::Dormant?"dormant":o.admission==SceneryAdmission::Fixed?"fixed":"ordinary",o.local_light_ids[0],o.local_light_ids[1],o.local_light_ids[2],o.local_light_ids[3],o.local_lights_ready?"true":"false",o.local_light_count,o.eye_local_lights_ready?"true":"false",o.eye_local_light_count);
        if (o.family == SceneFamily::Wind) {
            // The sway pose the views draw now: the phase is read live, so no full pass is needed to see it move.
            const auto asset = o.producer ? rd<uintptr_t>(o.producer + layout.placement_lod) : 0;
            const double value = asset && rd<uint32_t>(asset + layout.cutout.asset_kind) == 2 ? double(rd<float>(asset + layout.cutout.asset_pose_count)) * wind_phase(o) : -1;
            fprintf(f, ",\"wind_phase\":%.7g,\"wind_pose\":%d", wind_phase(o), value >= 0 ? int(value) : -1);
        }
        fprintf(f, "}"); first = false;
    }
    fprintf(f, "\n],\"surface_assets\":[");
    first = true;
    for (const auto &[key, a] : surface_assets) {
        fprintf(f, "%s{\"source\":%u,\"revision\":%llu,\"kind\":%u,\"covered\":%s,\"empty\":%s,\"reason\":\"%s\",\"surfaces\":[", first ? "" : ",", unsigned(a->source), a->revision, a->kind, a->covered ? "true" : "false", a->empty ? "true" : "false", a->reason);
        bool first_surface = true;
        for (const auto &s : a->surfaces) {
            fprintf(f, "%s{\"vertices\":%zu,\"indices\":%zu,\"poses\":%zu,\"blend\":%s,\"two_sided\":%s,\"bump\":%s,\"base_bound\":%s,\"normal_bound\":%s}", first_surface ? "" : ",", s.vertices.size(), s.indices.size(), s.poses.size(), s.blend ? "true" : "false", s.two_sided ? "true" : "false", s.bump ? "true" : "false", s.texture?"true":"false", s.normal_map?"true":"false");
            first_surface = false;
        }
        fprintf(f, "],\"bounds\":[%.9g,%.9g,%.9g,%.9g,%.9g,%.9g],\"groups\":%u,\"parts\":%u,\"plain_primitives\":%llu,\"bump_primitives\":%llu,\"header_hex\":\"", a->bounds.min.x,a->bounds.min.y,a->bounds.min.z,a->bounds.max.x,a->bounds.max.y,a->bounds.max.z,a->groups, a->parts, a->plain_primitives, a->bump_primitives);
        for (auto b : a->header_bytes) fprintf(f, "%02x", b);
        fprintf(f, "\"}"); first = false;
    }
    // Step 4 probe: every roster entity's actor slots (+0xA0..+0xD0) with class, links and model, and the actor
    // updates turned away above. Pointers are only followed after VirtualQuery says the page is readable.
    fprintf(f, "],\"entity_actors\":["); first = true;
    if (roster_ready) for (unsigned i = 0; i < presence.limit; ++i) {
        const auto e = rd<uintptr_t>(presence.entries + i * 4);
        if (!e || !readable(e, 0xd4)) continue;
        const auto main = rd<uintptr_t>(e + presence.actor);
        bool extra = false;
        for (unsigned off = 0xa0; off <= 0xd0; off += 4) { const auto a = rd<uintptr_t>(e + off); if (a && a != main) extra = true; }
        if (main && readable(main, 0x770) && (rd<uintptr_t>(main + 0x768) || rd<uintptr_t>(main + 0x76c))) extra = true;
        if (!extra) continue;
        fprintf(f, "%s{\"index\":%u,\"id\":%u,\"entity\":%u,\"presence_actor_offset\":%u,\"slots\":[", first ? "" : ",", i, rd<uint32_t>(e + presence.entity_id), unsigned(e), unsigned(presence.actor));
        bool first_slot = true;
        for (unsigned off = 0xa0; off <= 0xd0; off += 4) {
            const auto a = rd<uintptr_t>(e + off);
            if (!a) continue;
            fprintf(f, "%s{\"offset\":%u,\"actor\":%u", first_slot ? "" : ",", off, unsigned(a)); first_slot = false;
            if (readable(a, 0x8a8)) {
                const auto model = rd<uintptr_t>(a + 0x6b8);
                fprintf(f, ",\"vtable\":%u,\"entity\":%u,\"link_768\":%u,\"link_76c\":%u,\"kind_a4\":%u,\"model\":%u,\"model_link\":%u,\"hide_b2\":%u,\"arrival\":%.9g",
                    unsigned(rd<uintptr_t>(a)), unsigned(rd<uintptr_t>(a + 0x70)), unsigned(rd<uintptr_t>(a + 0x768)), unsigned(rd<uintptr_t>(a + 0x76c)),
                    unsigned(rd<uint32_t>(a + 0xa4)), unsigned(model), model && readable(model, 8) ? unsigned(rd<uintptr_t>(model + 4)) : 0u,
                    unsigned(rd<uint16_t>(a + 0xb2)), game_float(a + 0x59c));
                const auto r = rejected_ticks.find(a);
                if (r != rejected_ticks.end()) fprintf(f, ",\"rejected_tick\":{\"frame\":%llu,\"count\":%llu,\"reason\":%u}", r->second.frame, r->second.count, unsigned(r->second.reason));
                const auto known = actors.find(a);
                fprintf(f, ",\"registered\":%s", known != actors.end() ? "true" : "false");
            }
            fprintf(f, "}");
        }
        fprintf(f, "]}"); first = false;
    }
    fprintf(f, "],\"rejected_actor_ticks\":["); first = true;
    for (const auto &[a, r] : rejected_ticks) {
        if (r.frame + 120 < frame) continue;
        fprintf(f, "%s{\"actor\":%u,\"entity\":%u,\"index\":%u,\"reason\":%u,\"count\":%llu,\"frame\":%llu,\"vtable\":%u}", first ? "" : ",", unsigned(a), unsigned(r.entity), r.index, unsigned(r.reason), r.count, r.frame,
            readable(a, 4) ? unsigned(rd<uintptr_t>(a)) : 0u);
        first = false;
    }
    fprintf(f, "],\"area_inputs\":["); first = true;
    for (const auto &[area, input] : area_inputs) {
        const auto &d = input.shader_directional.Diffuse; const auto &v = input.shader_directional.Direction; const auto &a = input.shader_ambient;
        fprintf(f, "%s{\"area\":%u,\"ready\":%s,\"ambient\":%lu,\"shader_ambient\":[%.9g,%.9g,%.9g,%.9g],\"shader_diffuse\":[%.9g,%.9g,%.9g],\"direction\":[%.9g,%.9g,%.9g],\"fog_color\":%lu,\"fog_start\":%.9g,\"fog_end\":%.9g,\"fixed_lights\":[",first?"":",",unsigned(area),input.ready?"true":"false",input.ambient,a.x,a.y,a.z,a.w,d.r,d.g,d.b,v.x,v.y,v.z,input.fog_color,input.fog_start,input.fog_end);
        for (unsigned i=0;i<input.light_count;++i) { const auto &l=input.directional[i]; fprintf(f,"%s{\"diffuse\":[%.9g,%.9g,%.9g],\"direction\":[%.9g,%.9g,%.9g]}",i?",":"",l.Diffuse.r,l.Diffuse.g,l.Diffuse.b,l.Direction.x,l.Direction.y,l.Direction.z); }
        fprintf(f,"]}"); first=false;
    }
    fprintf(f, "],\"local_inputs\":["); first=true;
    const auto dump_input=[&](uint64_t id,const std::pair<LocalLightState,D3DLIGHT8> &input) {
        const auto &l=input.second;
        fprintf(f,"%s{\"id\":%u,\"pool\":%u,\"ready\":%s,\"state\":%u,\"position\":[%.9g,%.9g,%.9g],\"direction\":[%.9g,%.9g,%.9g],\"diffuse\":[%.9g,%.9g,%.9g],\"ambient\":[%.9g,%.9g,%.9g],\"range\":%.9g,\"attenuation\":[%.9g,%.9g,%.9g]}",first?"":",",unsigned(id),unsigned(id>>32),(input.first==LocalLightState::Resolved || input.first==LocalLightState::Directional)?"true":"false",unsigned(input.first),l.Position.x,l.Position.y,l.Position.z,l.Direction.x,l.Direction.y,l.Direction.z,l.Diffuse.r,l.Diffuse.g,l.Diffuse.b,l.Ambient.r,l.Ambient.g,l.Ambient.b,l.Range,l.Attenuation0,l.Attenuation1,l.Attenuation2); first=false;
    };
    for(const auto &[id,input]:local_inputs) dump_input(id,input);
    for(unsigned pool=0;pool<local_slots.size();++pool) for(uint32_t id=1;id<local_slots[pool].size();++id)
        if(const auto &c=local_slots[pool][id];c.generation==local_generation) dump_input((uint64_t(pool)<<32)|id,{c.state,c.light});
    fprintf(f,"]");
    if(lamps) { fprintf(f,",\"owned_lamps\":");lamps->dump(f); }
    fprintf(f, ",\"pools\":[");
    for (unsigned i=0;i<pools.size();++i) fprintf(f,"%s{\"start\":%u,\"count\":%u,\"step\":%u}",i?",":"",unsigned(pools[i].placements),pools[i].count,layout.placement_step);
    fprintf(f, "],\"unregistered_pool_placements\":["); first=true;
    for (unsigned pool=0;pool<pools.size();++pool) for (unsigned i=0;i<pools[pool].count;++i) {
        const auto p=pools[pool].placements+uintptr_t(i)*layout.placement_step;
        if (objects.count(key(SceneFamily::Scenery,p)) || objects.count(key(SceneFamily::Wind,p)) || objects.count(key(SceneFamily::Fixed,p))) continue;
        const auto world=rd<XMFLOAT4X4>(p+layout.placement_world); const bool valid=finite(world);
        fprintf(f,"%s{\"pool\":%u,\"index\":%u,\"producer\":%u,\"active\":%u,\"world_valid\":%s,\"origin\":[%g,%g,%g],\"lod_assets\":[%u,%u,%u]}",first?"":",",pool,i,unsigned(p),unsigned(rd<uint8_t>(p+layout.placement_active)),valid?"true":"false",valid?world._41:0,valid?world._42:0,valid?world._43:0,
            scenery_layout.instance?unsigned(rd<uintptr_t>(p+scenery_layout.lod[0])):0,scenery_layout.instance?unsigned(rd<uintptr_t>(p+scenery_layout.lod[1])):0,unsigned(rd<uintptr_t>(p+layout.placement_lod)));
        first=false;
    }
    fprintf(f, "]}\n"); fclose(f);
}
#endif
}
