#include "scenery_assets.hpp"
#include "left_models.hpp"
#include "guarded_read.hpp"
#include "xi.hpp"
#include <chrono>
#include <cmath>
#include <cfloat>
#include <cstdint>
#include <cstring>
#include <limits>

namespace xi12::native {
namespace {
// `n` bytes the game holds, as text (a zero a space, anything else unprintable a '?'); empty where they cannot be read.
void text_at(uintptr_t from, char *out, size_t n) noexcept {
    out[0] = 0;
    __try {
        for (size_t i = 0; i < n; ++i) { const char c = *reinterpret_cast<const char *>(from + i); out[i] = c >= 32 && c <= 126 ? c : c ? '?' : ' '; }
        out[n] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
}
// Finiteness on the bits: these helpers run per piece and per view every frame, and over every vertex as a zone
// arrives, where the CRT's isfinite is a call.
inline bool finite_bits(float v) { uint32_t u; std::memcpy(&u, &v, 4); return (u & 0x7f800000u) != 0x7f800000u; }
bool finite(const DirectX::XMFLOAT3 &v) { return finite_bits(v.x) && finite_bits(v.y) && finite_bits(v.z); }
bool retained(const BufferStore &b) { return !b.dynamic && b.size && b.shadow.size() == b.size; }
}
LeftModels &left_models() {
    static LeftModels session;
    static const bool read = [] {
        session.names = LeftModels::parse(cfg("native.leave_models", ""));
        std::string list;
        for (const auto &n : session.names) list += (list.empty() ? "" : ", ") + n;
        if (!list.empty()) log("native: models left to the game's own drawing (native.leave_models): %s", list.c_str());
        return true;
    }();
    (void)read;
    return session;
}
double left_models_clock() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
unsigned scenery_pose(unsigned count, float phase) {
    if (!count || !finite_bits(phase)) return UINT_MAX;
    // The game's own phase passes 1 by up to about 0.002 at the end of a sway (issue 15, La Theine Plateau): the last
    // pose, not a piece without one (which made the whole frame the game's own picture).
    return unsigned(double(count-1)*(phase < 0 ? 0.f : phase > 1 ? 1.f : phase));
}
unsigned scenery_lod(const float (&distance)[2], const DirectX::XMFLOAT3 &eye, const DirectX::XMFLOAT3 &origin) {
    const auto x = eye.x - origin.x, y = eye.y - origin.y, z = eye.z - origin.z;
    const auto d2 = x*x + y*y + z*z;
    if (!finite_bits(d2) || !finite_bits(distance[0]) || !finite_bits(distance[1])) return UINT_MAX;
    return d2 > distance[1] ? 0 : d2 > distance[0] ? 1 : 2;
}
bool scenery_visible(const CasterBounds &b, const DirectX::XMFLOAT4X4 &m) {
    // Adapted from Vana render/cull.rs + zone.wgsl (MIT; see THIRD_PARTY_NOTICES.md).
    // Test this view's six D3D clip planes, never the game's camera mask/PVS.
    const auto ok = finite_bits;
    if (!ok(b.min.x) || !ok(b.min.y) || !ok(b.min.z) || !ok(b.max.x) || !ok(b.max.y) || !ok(b.max.z) ||
        b.min.x > b.max.x || b.min.y > b.max.y || b.min.z > b.max.z) return false;
    unsigned outside = 63;
    const auto matrix = DirectX::XMLoadFloat4x4(&m);
    for (unsigned i = 0; i < 8; ++i) {
        DirectX::XMFLOAT4 p;
        const auto corner = DirectX::XMVectorSet(i&1 ? b.max.x : b.min.x, i&2 ? b.max.y : b.min.y, i&4 ? b.max.z : b.min.z, 1);
        DirectX::XMStoreFloat4(&p, DirectX::XMVector4Transform(corner, matrix));
        if (!ok(p.x) || !ok(p.y) || !ok(p.z) || !ok(p.w)) return false;
        const unsigned mask = unsigned(p.x < -p.w) | (unsigned(p.x > p.w)<<1) | (unsigned(p.y < -p.w)<<2) |
            (unsigned(p.y > p.w)<<3) | (unsigned(p.z < 0)<<4) | (unsigned(p.z > p.w)<<5);
        outside &= mask;
    }
    return !outside;
}
const char *discover_scenery_inputs(ClientText text, const SceneryLayout &s, SceneryInputLayout &out) {
    if (!s.instance || !text.contains(s.instance, 0x1440)) return "scenery input body unresolved";
    auto body = text; body.start = s.instance; body.size = 0x1440;
    SceneryInputLayout r{};
    const auto area = body.find("8B 85 ?? ?? ?? ?? 8B 8E ?? ?? ?? ?? 3B C1 0F 84 ?? ?? ?? ?? 85 C9 89 8D ?? ?? ?? ?? 0F 84");
    const auto fog = body.find("8D 85 ?? ?? ?? ?? 8D 9D ?? ?? ?? ?? 6A 00 8D B5 ?? ?? ?? ?? 50 53 56 E8");
    const auto direction = body.find("8B 8D ?? ?? ?? ?? 8D B5 ?? ?? ?? ?? 85 FF 0F 84 ?? ?? ?? ?? 6A 00 56 E8");
    const auto dual = body.find("8B 85 ?? ?? ?? ?? 85 C0 74 ?? 8D BD ?? ?? ?? ?? 57 56 E8");
    const auto ambient = body.find("8B 8D ?? ?? ?? ?? 8D B5 ?? ?? ?? ?? 6A 00 56 E8");
    const auto floats = body.find("8B 0D ?? ?? ?? ?? 50 E8 ?? ?? ?? ?? D9 85 ?? ?? ?? ?? D8 A5");
    const auto defaults = body.find("85 FF 8D B5 ?? ?? ?? ?? 0F 84 ?? ?? ?? ?? 8B 85 ?? ?? ?? ?? 8B 8D ?? ?? ?? ?? 8B 95");
    const auto packed = body.find("A1 ?? ?? ?? ?? 8B 95 ?? ?? ?? ?? 52 68 8B 00 00 00 8B 40 0C 50 8B 08 FF 91 C8 00 00 00");
    const auto tint = body.find("8B 0D ?? ?? ?? ?? 8D 44 24 2C 50 E8 ?? ?? ?? ?? 8B 8D");
    if (!area || !fog || !direction || !dual || !ambient || !floats || !defaults || !packed || !tint)
        return "scenery area/light/ambient/fog call contracts unresolved";
    r.area = rd<uint32_t>(area + 8); r.default_light = rd<uint32_t>(defaults + 4);
    r.default_ambient = rd<uint32_t>(packed + 7); r.dual = rd<uint32_t>(dual + 2);
    r.environment = text.data_operand(floats + 2); r.device = text.data_operand(tint + 2);
    r.fog = text.branch(fog + 23); r.directional = text.branch(direction + 23);
    r.dual_directional = text.branch(dual + 18); r.ambient = text.branch(ambient + 15);
    r.ambient_float = text.branch(floats + 7); r.tint = text.branch(tint + 11);
    // Validate call targets/ABI and the default light -> ambient -> fog storage relationship.
    if (!r.environment || !r.device || r.default_ambient != r.default_light + 2 * sizeof(D3DLIGHT8) ||
        rd<uint32_t>(fog + 2) != rd<uint32_t>(fog + 8) + 4 || rd<uint32_t>(fog + 8) != rd<uint32_t>(fog + 16) + 4 ||
        !text.matches(r.directional, "83 EC 30 53 56 8B 74 24 3C 57 8B D9 33 FF 89 7E") ||
        !text.matches(r.dual_directional, "83 EC 10 53 56 57 8B F1 E8") ||
        !text.matches(r.ambient, "8B 41 E4 83 EC 20 83 F8 01 56 74 11 8B 44 24 28") ||
        !text.matches(r.ambient_float, "8B 41 E4 83 EC 20 83 F8 01 74 1A 8B 44 24 24 B9") ||
        !text.matches(r.fog, "55 56 8B F1 57 8B 46 E4 83 F8 01 8B 44 24 10 74") ||
        !text.matches(r.tint, "A1 ?? ?? ?? ?? 83 EC 10 85 C0 0F 84"))
        return "scenery input helper ABI / storage relationships unresolved";
    out = r; return nullptr;
}
SceneryInputs read_scenery_inputs(uintptr_t renderer, uintptr_t area, const SceneryInputLayout &l) {
    SceneryInputs r{};
    if (!l.directional) return r;
    const auto environment = rd<uintptr_t>(l.environment), device = rd<uintptr_t>(l.device);
    if (!environment || !device) return r;
    using Directional = void(__thiscall *)(uintptr_t, D3DLIGHT8 *, int);
    using Dual = void(__thiscall *)(uintptr_t, D3DLIGHT8 *, D3DLIGHT8 *);
    using Ambient = void(__thiscall *)(uintptr_t, DWORD *, int);
    using FloatAmbient = void(__thiscall *)(uintptr_t, DirectX::XMFLOAT4 *);
    using Fog = void(__thiscall *)(uintptr_t, DWORD *, float *, float *, int);
    using Tint = bool(__thiscall *)(uintptr_t, D3DLIGHT8 *);
    const bool dual = rd<uint32_t>(renderer + l.dual) != 0;
    r.light_count = dual ? 2 : 1;
    if (area) {
        reinterpret_cast<Directional>(l.directional)(area, &r.shader_directional, 0);
        if (dual) reinterpret_cast<Dual>(l.dual_directional)(area, &r.directional[0], &r.directional[1]);
        else r.directional[0] = r.shader_directional;
        reinterpret_cast<Ambient>(l.ambient)(area, &r.ambient, 0);
        reinterpret_cast<Fog>(l.fog)(area, &r.fog_color, &r.fog_end, &r.fog_start, 0);
    } else {
        memcpy(r.directional, reinterpret_cast<void *>(renderer + l.default_light), sizeof r.directional);
        r.shader_directional = r.directional[0];
        r.ambient = rd<DWORD>(renderer + l.default_ambient);
        r.fog_color = rd<DWORD>(renderer + l.default_ambient + 4);
        r.fog_end = rd<float>(renderer + l.default_ambient + 8); r.fog_start = rd<float>(renderer + l.default_ambient + 12);
    }
    // These helpers write only our destinations. Do not SetLight/SetRenderState or
    // touch the original renderer's cached current-area/material/light slots.
    reinterpret_cast<FloatAmbient>(l.ambient_float)(area ? area : environment, &r.shader_ambient);
    reinterpret_cast<Tint>(l.tint)(device, &r.shader_directional);
    for (unsigned i = 0; i < r.light_count; ++i) reinterpret_cast<Tint>(l.tint)(device, &r.directional[i]);
    r.ready = true;
    return r;
}
namespace {
// The game's own far and middle operand bytes, noted when first read unchanged (note_scenery_detail): full detail
// rewrites them, so a later discovery (the inspection view's) reads the noted originals and knows the change is ours.
uintptr_t noted_select = 0;
uint8_t noted_bytes[2]{};
}
void note_scenery_detail(uintptr_t select) {
    noted_select = select;
    noted_bytes[0] = rd<uint8_t>(select + 28);
    noted_bytes[1] = rd<uint8_t>(select + 52);
}
uint8_t scenery_detail_original(uintptr_t select, unsigned offset) {
    if (select == noted_select && (offset == 28 || offset == 52)) return noted_bytes[offset == 52];
    return rd<uint8_t>(select + offset);
}
const char *discover_scenery_detail(ClientText text, uintptr_t &instance, uintptr_t &select) {
    instance = text.find("8B 44 24 0C 81 EC C4 01 00 00 85 C0 53 55 56 57 8B E9 0F 84");
    if (!instance) return "scenery surface draw contract unresolved";
    select = instance + 0x1a2;
    if (!text.matches(select, "8B 8C 24 DC 01 00 00 D9 44 24 14 D8 99 ?? ?? ?? ?? DF E0 25 00 41 00 00 75 05 8B 59 ?? EB 1B D9 44 24 14 D8 99 ?? ?? ?? ?? DF E0 25 00 41 00 00 75 05 8B 59 ?? EB 03 8B 59 ?? 85 DB 89 5C 24 14"))
        return "scenery three-LOD selection contract unresolved";
    // All three loads reading the near slot without our note: another tool (the lodfix add-on) changed the choice.
    if (scenery_detail_original(select, 28) == rd<uint8_t>(select + 57) && scenery_detail_original(select, 52) == rd<uint8_t>(select + 57))
        return "the game's scenery detail choice is already changed (another tool such as the lodfix add-on)";
    return nullptr;
}
const char *discover_scenery_layout(ClientText text, const WorldCasterLayout &w, SceneryLayout &out) {
    SceneryLayout result{};
    uintptr_t lod = 0;
    if (const auto *reason = discover_scenery_detail(text, result.instance, lod)) return reason;
    if (!w.cutout.mesh_texture || !w.cutout.packed_vertices) return "scenery surface draw contract unresolved";
    result.lod[0] = scenery_detail_original(lod, 28); result.lod[1] = scenery_detail_original(lod, 52); result.lod[2] = rd<uint8_t>(lod + 57);
    result.distance[0] = rd<uint32_t>(lod + 37); result.distance[1] = rd<uint32_t>(lod + 13);
    if (result.lod[2] != w.placement_lod || result.lod[0] + 4 != result.lod[1] || result.lod[1] + 4 != result.lod[2] || result.distance[0] + 4 != result.distance[1])
        return "scenery LOD field relationships unresolved";
    const auto sided = result.instance + 0x11a6;
    if (!text.matches(sided, "0F BF 46 ?? 3B 85 ?? ?? ?? ?? 74 ?? 85 C0 89 85 ?? ?? ?? ?? 74 ?? A1") || rd<uint32_t>(sided + 6) != rd<uint32_t>(sided + 16))
        return "scenery per-surface culling contract unresolved";
    result.two_sided = rd<uint8_t>(sided + 3);
    const auto cull = result.instance + 0xfd7;
    if (!text.matches(cull, "0F BF 86 ?? ?? ?? ?? 39 85 ?? ?? ?? ?? 74 ?? 89 85 ?? ?? ?? ?? 8B 15 ?? ?? ?? ?? 85 C0 8B 42 0C 8B 08 74 ?? 6A 02 EB ?? 6A 03 6A 16") ||
        rd<uint32_t>(cull + 9) != rd<uint32_t>(cull + 17)) return "scenery placement winding contract unresolved";
    result.placement_cull = rd<uint32_t>(cull + 3);
    result.texture = w.cutout.mesh_texture;
    result.bump_vertices = w.cutout.packed_vertices; result.bump_triangles = w.cutout.packed_triangles;
    const auto normal = result.instance + 0x1237;
    if (!text.matches(normal, "8B 86 ?? ?? ?? ?? 85 C0 74 ?? 8B 48 ?? 85 C9 74 ?? 8B C1 EB ?? 8B 40 ??") ||
        rd<uint8_t>(normal + 12) != w.cutout.texture_primary || rd<uint8_t>(normal + 23) != w.cutout.texture_alternate)
        return "scenery normal texture contract unresolved";
    result.bump_texture = rd<uint32_t>(normal + 2);
    const auto normalize = result.instance + 0xfa1;
    if (!text.matches(normalize,"8B 8D ?? ?? ?? ?? 33 C0 8A 46 ?? 3B C8") ||
        !text.matches(normalize+0x2a,"68 8F 00 00 00 50 FF 91 C8 00 00 00")) return "scenery normal-normalization contract unresolved";
    result.normalize_normals = rd<uint8_t>(normalize + 10);
    if (!text.matches(result.instance+0x202,"8B 81 ?? ?? ?? ?? 3B D0") ||
        !text.matches(result.instance+0x21a,"8D 14 C0 8D 04 50 8B 44 87 ?? 85 C0 74 ?? 8B 50 ?? 8D 70 ?? 85 D2 74 ?? 80 38 63")) return "scenery local light references unresolved";
    result.local_light_ids = rd<uint32_t>(result.instance+0x204);
    const unsigned slot_writes[]{0x237,0x2d3,0x36f,0x411};
    for(unsigned i=0;i<4;++i) {
        const auto site=result.instance+slot_writes[i];
        if(!text.matches(site,"89 B5 ?? ?? ?? ??")) return "scenery inherited light-slot store unresolved";
        const auto offset=rd<uint32_t>(site+2);
        if(!i) result.inherited_light_slots=offset;
        else if(offset!=result.inherited_light_slots+i*4) return "scenery inherited light-slot relationship unresolved";
    }
    // Optional: lets the owned draw read which lamp the original left in a slot whose reference is switched off.
    // Without it those placements simply stay on the original path.
    const auto counter=result.instance+0x1e8;
    if(text.matches(counter,"8B B5 ?? ?? ?? ?? 8B 95 ?? ?? ?? ?? 8B BC 24 ?? ?? ?? ?? 46 89 B5 ?? ?? ?? ??") && rd<uint32_t>(counter+2)==rd<uint32_t>(counter+22))
        result.drawn_counter=rd<uint32_t>(counter+2);
    const auto iterator=text.find("8B 85 ?? ?? ?? ?? 8D 8D ?? ?? ?? ?? 83 C4 08 89 9D ?? ?? ?? ?? 89 9D");
    const auto table=text.find("8B 56 ?? 33 FF 83 F8 03 89 54 24 1C");
    if(!iterator || !table) return "scenery pool light-table producer unresolved";
    const auto pool=rd<uint32_t>(iterator+8);
    auto iterator_body=text; iterator_body.start=iterator; iterator_body.size=0x90;
    const auto mode=iterator_body.find("8B 46 ?? 3B C3");
    if(!mode || pool+rd<int8_t>(mode+2)!=w.pool_mode) return "scenery pool iterator relationship unresolved";
    result.pool_light_table=pool+rd<uint8_t>(table+2);
    result.light_record_stride = (1+2*9)*4;
    result.light_record_bias = rd<int8_t>(result.instance+0x223);
    result.light_data = rd<uint8_t>(result.instance+0x22a);
    const auto bias = result.instance + 0x1162;
    if (!text.matches(bias,"8B 15 ?? ?? ?? ?? EB ?? 6A 00 6A 1B 50 FF 91 C8 00 00 00") ||
        !text.matches(result.instance + 0x1194,"8B 15 ?? ?? ?? ?? 8B 08 52 6A 2F")) return "scenery submesh bias contract unresolved";
    result.bias[1] = text.data_operand(bias+2); result.bias[0] = text.data_operand(result.instance+0x1196);
    unsigned calls = 0;
    for (auto p=text.start;p+5<=text.start+text.size;++p) if (rd<uint8_t>(p)==0xe8 && text.branch(p)==result.instance) {
        if (calls==result.calls.size()) return "scenery call cohort ambiguous";
        result.calls[calls++] = p;
    }
    if (calls!=4 || !result.bias[0] || !result.bias[1]) return "scenery call/bias cohort unresolved";
    out = result; return nullptr;
}
LocalLightState read_scenery_local_light(uintptr_t table,uint32_t id,const SceneryLayout &l,const SceneryInputLayout &inputs,D3DLIGHT8 &out) {
    if(!table || !id) return LocalLightState::Unsupported;
    const auto record=rd<uintptr_t>(table+uintptr_t(id)*l.light_record_stride+l.light_record_bias);
    // An empty/'c'/zero-type record retains the previous slot in the original.
    if(!record || rd<uint8_t>(record)=='c' || !rd<D3DLIGHTTYPE>(record+l.light_data)) return LocalLightState::Inherited;
    const auto type=rd<D3DLIGHTTYPE>(record+l.light_data);
    if(type!=D3DLIGHT_POINT && type!=D3DLIGHT_DIRECTIONAL) return LocalLightState::Unsupported;
    out=rd<D3DLIGHT8>(record+l.light_data);
    using Tint=bool(__thiscall *)(uintptr_t,D3DLIGHT8 *);
    reinterpret_cast<Tint>(inputs.tint)(rd<uintptr_t>(inputs.device),&out);
    return type==D3DLIGHT_POINT ? LocalLightState::Resolved : LocalLightState::Directional;
}
bool read_inherited_scenery_light(uintptr_t renderer,unsigned slot,const SceneryLayout &l,const SceneryInputLayout &inputs,D3DLIGHT8 &out,bool &active) {
    if(!l.inherited_light_slots || !inputs.tint || slot>=4) return false;
    const auto source=rd<uintptr_t>(renderer+l.inherited_light_slots+slot*4);active=source!=0;
    if(!active) return true;
    const auto type=rd<D3DLIGHTTYPE>(source);
    if(type!=D3DLIGHT_POINT && type!=D3DLIGHT_DIRECTIONAL) return false;
    out=rd<D3DLIGHT8>(source);
    using Tint=bool(__thiscall *)(uintptr_t,D3DLIGHT8 *);
    reinterpret_cast<Tint>(inputs.tint)(rd<uintptr_t>(inputs.device),&out);return true;
}
// A model waiting for its textures can be freed by the game before a full pass lets it go (Escha - Zi'Tah:
// a waiting slot held 0x60 and reading through it crashed the game). A slot that cannot be read, or holds no pointer,
// counts as ready: the model is then read again (scenery_asset_revision_guarded), found changed, and a full pass reads the
// scene anew.
static unsigned freed_said = 0;
static void freed_waiting_model(uintptr_t slot) {
    if (freed_said < 8) { ++freed_said; log("native: a model waiting for its textures was freed by the game (slot %08x): the scene is read again", unsigned(slot)); }
}
bool scenery_texture_ready(uintptr_t slot, const WorldCasterLayout &w) {
    __try {
        const auto record=rd<uintptr_t>(slot);
        if(record && record<0x10000) { freed_waiting_model(slot); return true; }   // (not a pointer: the memory is another's now)
        return record && (rd<uintptr_t>(record+w.cutout.texture_primary) || rd<uintptr_t>(record+w.cutout.texture_alternate));
    } __except (EXCEPTION_EXECUTE_HANDLER) { freed_waiting_model(slot); return true; }
}
uint64_t scenery_asset_revision_guarded(uintptr_t a, const WorldCasterLayout &w, const SceneryLayout &l, uint64_t &textures, bool plain_stream) {
    __try { return scenery_asset_revision(a, w, l, textures, plain_stream); }
    __except (EXCEPTION_EXECUTE_HANDLER) { textures = 0; return 0; }   // (freed: 0 is no model's revision, so it reads as changed)
}
uint64_t scenery_asset_revision(uintptr_t a, const WorldCasterLayout &w, const SceneryLayout &l, uint64_t &textures, bool plain_stream) {
    // Once per resident asset per scene snapshot, never per placement/draw/view.
    // Hash identities + write versions, not all retained vertex bytes every frame.
    // The texture bindings go in a hash of their own: an interior's textures finish loading after its models, and
    // only those bindings then change (refresh_scenery_textures).
    uint64_t h = 14695981039346656037ull;
    textures = h;
    const auto mix = [](uint64_t &x, uint64_t v) { x = (x ^ v) * 1099511628211ull; };
    const auto add = [&](uint64_t v) { mix(h, v); };
    const auto buffer = [&](VertexBuffer8 *v) { add(uintptr_t(v)); if (v) { add(v->buf.content_version); add(v->buf.size); } };
    const auto texture = [&](uintptr_t p) {
        mix(textures, p); if (p) { mix(textures, rd<uintptr_t>(p + w.cutout.texture_primary)); mix(textures, rd<uintptr_t>(p + w.cutout.texture_alternate)); }
    };
    if (!a || !l.instance) return 0;
    const auto kind = rd<uint32_t>(a + w.cutout.asset_kind);
    const bool packed = kind == 3 && !plain_stream;
    add(kind); add(plain_stream); add(rd<uint32_t>(a + w.asset_topology)); add(rd<uint32_t>(a + w.asset_stride));
    const auto count = rd<uint32_t>(a + w.asset_group_count); auto group = rd<uintptr_t>(a + w.asset_groups);
    add(count); add(group);
    if (kind > 3 || count > 4096 || (count && !group)) return h;
    unsigned poses = 0;
    if (kind == 2) {
        const auto steps = rd<float>(a + w.cutout.asset_pose_count); add(rd<uint32_t>(a + w.cutout.asset_pose_count));
        if (!(steps >= 0 && steps < (w.cutout.mesh_attributes - w.cutout.mesh_pose_buffers) / 4) || std::floor(steps) != steps) return h;
        poses = unsigned(steps) + 1;
    }
    for (unsigned g = 0; g < count; ++g, group += w.group_step) {
        const auto parts = rd<uint32_t>(group); auto p = rd<uintptr_t>(group + 4);
        add(parts); add(p); if (parts > 65536 || (parts && !p)) return h;
        for (unsigned j = 0; j < parts; ++j, p += w.mesh_step) {
            const auto plain = rd<uint32_t>(p + w.mesh_triangles), bump = rd<uint32_t>(p + l.bump_triangles);
            add(plain); add(bump);
            if (packed ? !bump : !plain) continue;   // kind 3 draws bump triangles only (see read_scenery_asset)
            add(rd<uint16_t>(p + w.mesh_blend)); add(rd<uint16_t>(p + l.two_sided));
            texture(rd<uintptr_t>(p + l.texture));
            if (packed) texture(rd<uintptr_t>(p + l.bump_texture));
            if (kind == 2) {
                for (unsigned pose = 0; pose < poses; ++pose) buffer(rd<VertexBuffer8 *>(p + w.cutout.mesh_pose_buffers + 4 * pose));
                buffer(rd<VertexBuffer8 *>(p + w.cutout.mesh_attributes));
                auto *ib = rd<IndexBuffer8 *>(p + w.cutout.mesh_indices);
                add(uintptr_t(ib)); if (ib) { add(ib->buf.content_version); add(ib->buf.size); add(ib->format); }
            } else buffer(rd<VertexBuffer8 *>(p + (packed ? l.bump_vertices : w.mesh_buffer)));
        }
    }
    return h;
}
uint64_t scenery_asset_revision(uintptr_t a, const WorldCasterLayout &w, const SceneryLayout &l, bool plain_stream) {
    uint64_t textures = 0;
    const auto shape = scenery_asset_revision(a, w, l, textures, plain_stream);
    return (shape ^ textures) * 1099511628211ull;
}
namespace {
IDirect3DBaseTexture8 *bound_texture(uintptr_t record, const WorldCasterLayout &w) {
    if (!record) return nullptr;
    auto *t = rd<IDirect3DBaseTexture8 *>(record + w.cutout.texture_primary);
    return t ? t : rd<IDirect3DBaseTexture8 *>(record + w.cutout.texture_alternate);
}
}
// The texture records' picture resources (the texture reload work's named-image layout, checked once against the game's
// own name resolver: a texture record's +8 is its resource, kind 0x20 at +0x24, its 16-character name at +0x31; each
// resource's 4-character tag at +0x20 and its owner, a handle, at +0x28).
namespace {
bool named_image_layout() {
    static const bool known = [] {
        const auto text = ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
        const auto resolver = text.find("8B 4C 24 0C 8B 41 24 83 E0 7F 3C 01 74 ?? 8B 49 28 85 C9 74 ?? 8B 09 EB ?? 33 C9 6A 00 6A 20 8D 54 24 14 51 52 E8");
        const auto walk = resolver ? text.branch(resolver + 0x25) : 0;
        const bool valid = walk && text.matches(walk + 0x35, "39 51 20") &&
            text.matches(resolver + 0x44, "8D 77 31 33 C9") && text.matches(resolver + 0x5b, "83 F9 10 7C") &&
            text.matches(resolver + 0x74, "39 79 08 74 ?? 8D 41 ?? 8B 49 ??");
        log("native: scenery texture names %s", valid ? "verified" : "unresolved; the material maps find textures by their pictures alone");
        return valid;
    }();   // (once: the identities and the water sheet ask it)
    return known;
}
}
uint64_t scenery_texture_identity(uintptr_t record) {
    static const bool supported = named_image_layout();
    if (!supported || !record) return 0;
    auto node = rd<uintptr_t>(record + 8);
    if (!node || (rd<uint8_t>(node + 0x24) & 127) != 32) return 0;
    uint64_t h = 0xCBF29CE484222325ull;   // FNV-1a 64, as scripts/material-names.py
    const auto mix = [&](uintptr_t at, unsigned n) { for (unsigned i = 0; i < n; ++i) h = (h ^ rd<uint8_t>(at + i)) * 0x100000001B3ull; };
    mix(node + 0x31, 16);
    for (unsigned depth = 0; depth < 32; ++depth) {
        mix(node + 0x20, 4);
        const auto owner = rd<uintptr_t>(node + 0x28);
        const auto parent = owner ? rd<uintptr_t>(owner) : 0;
        if (!parent || parent == node) return h;   // (the file's top resource owns itself)
        if ((rd<uint8_t>(parent + 0x24) & 127) != 1) return 0;
        node = parent;
    }
    return 0;
}
bool scenery_texture_water(uintptr_t record) {
    if (!named_image_layout() || !record) return false;
    const auto node = rd<uintptr_t>(record + 8);
    return node && (rd<uint8_t>(node + 0x24) & 127) == 32 && !memcmp(reinterpret_cast<const void *>(node + 0x31 + 8), "suime", 5);   // ("model   suimen  ", "... suime2")
}
// (The words found in no level picture but the water's, every zone's files read December 8: no lava, sulphur or poison.)
bool scenery_texture_water_picture(uintptr_t record) {
    if (!named_image_layout() || !record) return false;
    const auto node = rd<uintptr_t>(record + 8);
    if (!node || (rd<uint8_t>(node + 0x24) & 127) != 32) return false;
    char low[9]{};
    for (size_t i = 0; i < 8; ++i) { const char c = rd<char>(node + 0x31 + 8 + i); low[i] = c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }
    for (const char *word : {"umi", "sea", "riv", "lake", "suime"})
        if (strstr(low, word)) return true;
    return false;
}
// The water's surface is a model named "water", "water2", "water0" to "water9" in the zones looked at (Bastok Markets,
// Windurst Waters). The other words are the game's usual ones for water, not seen on a model yet: harmless, since a
// surface must also be level, not see-through and without a picture.
bool scenery_water_name(const char *model) {
    char low[17]{};
    for (size_t i = 0; i < 16 && model[i]; ++i) low[i] = model[i] >= 'A' && model[i] <= 'Z' ? char(model[i] - 'A' + 'a') : model[i];
    for (const char *word : {"water", "sea", "umi", "mizu", "lake", "pond", "river", "kawa"})
        if (!strncmp(low, word, strlen(word))) return true;
    return false;
}
bool refresh_scenery_textures(SceneryAsset &asset, const WorldCasterLayout &w, const SceneryLayout &l) {
    // The same walk as read_scenery_asset: the parts with primitives, in order, one surface each.
    const auto a = asset.source;
    if (!a || !l.instance || !asset.covered || rd<uint32_t>(a + w.cutout.asset_kind) != asset.kind) return false;
    const bool packed_asset = asset.kind == 3 && !asset.plain_stream;
    const auto group_count = rd<uint32_t>(a + w.asset_group_count);
    auto group = rd<uintptr_t>(a + w.asset_groups);
    if ((group_count && !group) || group_count > 4096) return false;
    std::vector<std::pair<IDirect3DBaseTexture8 *, IDirect3DBaseTexture8 *>> bound;
    std::vector<uint64_t> identities; std::vector<bool> sheets, pictures;
    bound.reserve(asset.surfaces.size());
    std::vector<uintptr_t> pending;
    for (unsigned g = 0; g < group_count; ++g, group += w.group_step) {
        const auto count = rd<uint32_t>(group); auto part = rd<uintptr_t>(group + 4);
        if ((count && !part) || count > 65536) return false;
        for (unsigned j = 0; j < count; ++j, part += w.mesh_step) {
            const bool bump = packed_asset;   // the same parts as read_scenery_asset
            if (!rd<uint32_t>(part + (bump ? l.bump_triangles : w.mesh_triangles))) continue;
            if ((bump || asset.plain_stream) && !rd<uintptr_t>(part + (bump ? l.bump_vertices : w.mesh_buffer))) continue;
            if (bound.size() == asset.surfaces.size() || asset.surfaces[bound.size()].bump != bump) return false;
            auto *base = bound_texture(rd<uintptr_t>(part + l.texture), w);
            auto *normal = bump ? bound_texture(rd<uintptr_t>(part + l.bump_texture), w) : nullptr;
            if ((base && base->GetType() != D3DRTYPE_TEXTURE) || (normal && normal->GetType() != D3DRTYPE_TEXTURE)) return false;
            if (l.refresh_textures) {
                if (!base) pending.push_back(part + l.texture);
                if (bump && !normal) pending.push_back(part + l.bump_texture);
            }
            bound.emplace_back(base, normal);
            identities.push_back(base ? scenery_texture_identity(rd<uintptr_t>(part + l.texture)) : 0);
            sheets.push_back(base && scenery_texture_water(rd<uintptr_t>(part + l.texture)));
            pictures.push_back(base && scenery_texture_water_picture(rd<uintptr_t>(part + l.texture)));
        }
    }
    if (bound.size() != asset.surfaces.size()) return false;
    for (size_t i = 0; i < bound.size(); ++i) {
        asset.surfaces[i].texture = bound[i].first; asset.surfaces[i].normal_map = bound[i].second;
        auto &surface = asset.surfaces[i];
        if (surface.texture_identity != identities[i]) surface.label = material_label(identities[i], asset.name);
        surface.texture_identity = identities[i]; surface.water_sheet = sheets[i]; surface.water_picture = surface.level && pictures[i];
    }
    asset.pending_texture_slots = std::move(pending);
    return true;
}
std::shared_ptr<SceneryAsset> read_scenery_asset(uintptr_t a, const WorldCasterLayout &w, const SceneryLayout &l, bool plain_stream) {
    auto result = std::make_shared<SceneryAsset>(); result->source = a; result->plain_stream = plain_stream;
    const auto fail = [&](const char *reason) { result->surfaces.clear(); result->source_buffers.clear(); result->pending_texture_slots.clear(); result->reason = reason; return result; };
    if (!a || !l.instance) return fail("missing asset or unqualified scenery layout");
    result->kind = rd<uint32_t>(a + w.cutout.asset_kind);
    text_at(a + 8, result->name, 16);
    if (left_models().left(result->name)) return fail("left to the game's own drawing (native.leave_models)");
#ifdef XI12_SCENE_DEBUG
    memcpy(result->header_bytes.data(), reinterpret_cast<const void *>(a), result->header_bytes.size());
#endif
    if (result->kind > 3) return fail("unsupported scenery asset kind");
    const auto topology = rd<uint32_t>(a + w.asset_topology);
    if (topology != D3DPT_TRIANGLESTRIP && topology != D3DPT_TRIANGLELIST) return fail("unsupported scenery topology");
    const bool split = result->kind == 2, packed_asset = result->kind == 3 && !plain_stream;
    if (split && topology != D3DPT_TRIANGLELIST) return fail("unqualified split scenery topology");
    if (split && plain_stream) return fail("split scenery in the transport drawer");
    const auto group_count = rd<uint32_t>(a + w.asset_group_count); result->groups = group_count;
    auto group = rd<uintptr_t>(a + w.asset_groups);
    if ((group_count && !group) || group_count > 4096) return fail("invalid scenery group extent");
    unsigned pose_count = 0;
    if (split) {
        const auto steps = rd<float>(a + w.cutout.asset_pose_count);
        const auto capacity = (w.cutout.mesh_attributes - w.cutout.mesh_pose_buffers) / 4;
        if (!(steps >= 0 && steps < capacity) || std::floor(steps) != steps) return fail("unqualified scenery pose count");
        pose_count = unsigned(steps) + 1;
    }
    const auto texture = [&](uintptr_t record) { return bound_texture(record, w); };
    result->bounds.min = {FLT_MAX, FLT_MAX, FLT_MAX}; result->bounds.max = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    const auto bounds = [&](const DirectX::XMFLOAT3 &p) {
        result->bounds.min.x = (std::min)(result->bounds.min.x, p.x); result->bounds.max.x = (std::max)(result->bounds.max.x, p.x);
        result->bounds.min.y = (std::min)(result->bounds.min.y, p.y); result->bounds.max.y = (std::max)(result->bounds.max.y, p.y);
        result->bounds.min.z = (std::min)(result->bounds.min.z, p.z); result->bounds.max.z = (std::max)(result->bounds.max.z, p.z);
    };
    for (unsigned g = 0; g < group_count; ++g, group += w.group_step) {
        const auto count = rd<uint32_t>(group); auto part = rd<uintptr_t>(group + 4);
        if ((count && !part) || count > 65536) return fail("invalid scenery submesh extent");
        for (unsigned j = 0; j < count; ++j, part += w.mesh_step) {
            ++result->parts;
            result->plain_primitives += rd<uint32_t>(part + w.mesh_triangles);
            result->bump_primitives += rd<uint32_t>(part + l.bump_triangles);
            // Kind 3 (bump-mapped, packed): the game draws each part's bump triangles and skips a part with none or with no
            // packed vertices (its plain strip there is all zero-area triangles: the loader counts a strip's triangles with
            // three different indices as its bump triangles), so such a model is drawn exactly as the game draws it.
            // The transport drawer (plain_stream) draws every part with plain vertices, whatever the kind, and skips a
            // part without them.
            const bool bump = packed_asset;
            const auto primitives = rd<uint32_t>(part + (bump ? l.bump_triangles : w.mesh_triangles));
            if (!primitives) continue;
            if ((bump || plain_stream) && !rd<uintptr_t>(part + (bump ? l.bump_vertices : w.mesh_buffer))) continue;
            auto *vb = rd<VertexBuffer8 *>(part + (split ? w.cutout.mesh_pose_buffers : bump ? l.bump_vertices : w.mesh_buffer));
            auto *attributes = split ? rd<VertexBuffer8 *>(part + w.cutout.mesh_attributes) : vb;
            auto *ib = split ? rd<IndexBuffer8 *>(part + w.cutout.mesh_indices) : nullptr;
            const auto stride = split ? 12u : bump ? w.cutout.packed_stride : rd<uint32_t>(a + w.asset_stride);
            if (!vb || !attributes || !retained(vb->buf) || !retained(attributes->buf)) return fail("nonresident or dynamic scenery vertices");
            if (stride != (split ? 12u : bump ? 48u : 36u) || vb->buf.size % stride) return fail("unqualified scenery vertex layout");
            const auto vertices = vb->buf.size / stride;
            const auto index_count = (split || bump || topology == D3DPT_TRIANGLELIST) ? uint64_t(primitives) * 3 : uint64_t(primitives) + 2;
            if (ib && ib->format != D3DFMT_INDEX16 && ib->format != D3DFMT_INDEX32) return fail("unsupported scenery index format");
            const auto index_stride = ib && ib->format == D3DFMT_INDEX32 ? 4u : 2u;
            if (split && (!ib || !retained(ib->buf) || index_count * index_stride > ib->buf.size || uint64_t(vertices) * 24 > attributes->buf.size))
                return fail("nonresident or truncated scenery attributes/indices");
            if (!split && index_count > vertices) return fail("scenery primitive count exceeds vertices");
            result->source_buffers.emplace_back(vb);
            if (attributes != vb) result->source_buffers.emplace_back(attributes);
            if (ib) result->source_buffers.emplace_back(ib);
            auto *base = texture(rd<uintptr_t>(part + l.texture));
            auto *normal = bump ? texture(rd<uintptr_t>(part + l.bump_texture)) : nullptr;
            if(l.refresh_textures) {
                if(!base) result->pending_texture_slots.push_back(part+l.texture);
                if(bump && !normal) result->pending_texture_slots.push_back(part+l.bump_texture);
            }
            // Both original branches explicitly bind null when the resource record/binding is absent.
            if ((base && base->GetType() != D3DRTYPE_TEXTURE) || (normal && normal->GetType() != D3DRTYPE_TEXTURE)) return fail("unsupported scenery texture type");
            ScenerySurface surface; surface.texture = base; surface.normal_map = normal; surface.bump = bump;
            surface.texture_identity = base ? scenery_texture_identity(rd<uintptr_t>(part + l.texture)) : 0;
            surface.label = material_label(surface.texture_identity, result->name);
            surface.water_sheet = base && scenery_texture_water(rd<uintptr_t>(part + l.texture));
            surface.blend = rd<int16_t>(part + w.mesh_blend) != 0; surface.two_sided = rd<int16_t>(part + l.two_sided) != 0;
            surface.vertices.resize(vertices);
            for (unsigned v = 0; v < vertices; ++v) {
                auto &vertex = surface.vertices[v]; const auto *pos = vb->buf.shadow.data() + size_t(v) * stride;
                memcpy(&vertex.position, pos, 12);
                const auto *attr = split ? attributes->buf.shadow.data() + size_t(v) * 24 : pos + 12;
                memcpy(&vertex.normal, attr, 12); memcpy(&vertex.color, attr + 12, 4); memcpy(&vertex.uv, attr + 16, 8);
                if (bump) memcpy(&vertex.tangent, pos + 36, 12);
                if (!finite(vertex.position) || !finite(vertex.normal) || !finite_bits(vertex.uv.x) || !finite_bits(vertex.uv.y) || (bump && !finite(vertex.tangent))) return fail("nonfinite scenery vertex");
                bounds(vertex.position);
            }
            // Level, and the water's surface: in a model named as water, with no picture `water`, with one `sea`; in any
            // model, a picture named as the water's surface.
            if (vertices && !surface.blend) {
                float low = FLT_MAX, high = -FLT_MAX;
                bool flat = true;
                surface.box[0] = surface.box[1] = FLT_MAX, surface.box[2] = surface.box[3] = -FLT_MAX;
                for (const auto &v : surface.vertices) {
                    low = (std::min)(low, v.position.y); high = (std::max)(high, v.position.y); flat = flat && std::fabs(v.normal.y) > 0.999f;
                    surface.box[0] = (std::min)(surface.box[0], v.position.x); surface.box[1] = (std::min)(surface.box[1], v.position.z);
                    surface.box[2] = (std::max)(surface.box[2], v.position.x); surface.box[3] = (std::max)(surface.box[3], v.position.z);
                }
                surface.level = flat && high - low < 0.02f;
                surface.water_picture = surface.level && base && scenery_texture_water_picture(rd<uintptr_t>(part + l.texture));
                if (scenery_water_name(result->name)) {
                    surface.water = surface.level && !rd<uintptr_t>(part + l.texture);
                    surface.sea = surface.level && !surface.water && !_strnicmp(result->name, "sea1_", 5);
                    surface.height = 0.5f * (low + high);
                }
            }
            surface.indices.reserve(size_t(index_count));
            for (unsigned i = 0; i < index_count; ++i) {
                const auto index = !split ? i : index_stride == 4 ? rd<uint32_t>(uintptr_t(ib->buf.shadow.data()) + 4 * i) : rd<uint16_t>(uintptr_t(ib->buf.shadow.data()) + 2 * i);
                if (index >= vertices) return fail("scenery index outside vertex range");
                surface.indices.push_back(index);
            }
            // Keep source topology as triangles; alternate strip winding is part of the material/cull contract.
            if (!split && !bump && topology == D3DPT_TRIANGLESTRIP) {
                std::vector<uint32_t> triangles; triangles.reserve(size_t(primitives) * 3);
                for (unsigned i = 0; i < primitives; ++i) {
                    auto x = surface.indices[i], y = surface.indices[i + 1], z = surface.indices[i + 2];
                    if (i & 1) std::swap(x, y);
                    triangles.insert(triangles.end(), {x, y, z});
                }
                surface.indices = std::move(triangles);
            }
            for (unsigned pose = 0; pose < pose_count; ++pose) {
                auto *p = rd<VertexBuffer8 *>(part + w.cutout.mesh_pose_buffers + pose * 4);
                if (!p || !retained(p->buf) || p->buf.size != vb->buf.size) return fail("nonresident scenery wind pose");
                if (pose) result->source_buffers.emplace_back(p);
                auto &positions = surface.poses.emplace_back(vertices);
                memcpy(positions.data(), p->buf.shadow.data(), size_t(vertices) * 12);
                for (const auto &position : positions) { if (!finite(position)) return fail("nonfinite scenery wind pose"); bounds(position); }
            }
            result->surfaces.push_back(std::move(surface));
        }
    }
    result->covered = true; result->empty = result->surfaces.empty();
    // Issue 46: each model as it becomes ours, once by name, with `dred = 1` (the setting for a lost graphics card).
    static const bool name_models = cfg_int("dred") != 0;
    if (left_models().joined(result->name, left_models_clock()) && name_models) {
        size_t vertices = 0, indices = 0;
        for (const auto &s : result->surfaces) { vertices += s.vertices.size(); indices += s.indices.size(); }
        log("native: model taken over: '%.*s' (%s), %zu surfaces, %zu vertices, %zu indices", int(LeftModels::trimmed(result->name).size()),
            result->name, plain_stream ? "furniture family" : "scenery", result->surfaces.size(), vertices, indices);
    }
    if (result->empty) result->bounds = {};
    result->reason = result->empty ? "verified zero drawable primitives" : "all scenery surfaces resident and retained";
    return result;
}
}
