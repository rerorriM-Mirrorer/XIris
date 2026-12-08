#include "owned_actor_assets.hpp"
#include "interaction_proxy.hpp"
#include "../scene/recipes.hpp"
#include "../scene/animation_input.hpp"
#include <cmath>
#include <array>
#include <map>

namespace xi12::native {
const char *scene_cause(const char *text);
using namespace scene;
using animation_input::read;
using animation_input::rd;
OwnedClothClient owned_cloth_client;
OwnedActorBufferFactory owned_actor_buffer_factory = nullptr;
// Cloth resource: header at raw+0x30 as in every 0x2A mesh; the cloth fields
// follow the vertex block (pins, edges, constants, sphere list).
const char *capture_owned_cloth_part(OwnedActorPart &part, uint32_t raw, uint32_t node, DWORD declaration) {
    if (!owned_cloth_client.ready) return "cloth mesh: simulation contract not found in this client";
    if (!owned_actor_buffer_factory || !declaration) return "cloth mesh: waiting for an ordinary mesh to share its vertex layout";
    if (read<uint8_t>(raw + 0x34) & 1) return "cloth mesh: mirrored cloth (the game draws none)";
    auto spec = std::make_shared<ClothSpec>();
    const auto counts = read<const uint16_t *>(raw + 0x42);
    spec->one = counts[0]; spec->two = counts[1];
    const uint32_t count = spec->particles();
    spec->pins_one = read<uint16_t>(raw + 0x5a); spec->pins_two = read<uint16_t>(raw + 0x5c);
    if (!count || count > 0x7fff || spec->pins_one > spec->one || spec->pins_two > spec->two) return "cloth mesh: particle counts invalid";
    const auto edges = rd(raw + 0x5e);
    const uint32_t group1 = read<uint16_t>(raw + 0x64) >> 2, group2 = read<uint16_t>(raw + 0x66) >> 2;
    spec->group1 = group1;
    for (uint32_t i = 0; i < group1 + group2; ++i) {
        const ClothEdge e{read<uint16_t>(edges + i * 8), read<uint16_t>(edges + i * 8 + 2), read<float>(edges + i * 8 + 4)};
        if ((e.a & 0x7fffu) >= count || (e.b & 0x7fffu) >= count || !std::isfinite(e.rest)) return "cloth mesh: edge list invalid";
        spec->edges.push_back(e);
    }
    spec->k[0] = read<float>(raw + 0x68); spec->k[1] = read<float>(raw + 0x6c);
    spec->damping = read<float>(raw + 0x70); spec->gravity = read<float>(raw + 0x74); spec->inertia = read<float>(raw + 0x78);
    for (float value : {spec->k[0], spec->k[1], spec->damping, spec->gravity, spec->inertia})
        if (!std::isfinite(value) || std::abs(value) > 16) return "cloth mesh: constants invalid";
    const auto sphere_list = rd(raw + 0x7c);
    const uint32_t sphere_count = read<uint16_t>(raw + 0x80);
    if (sphere_count > 32) return "cloth mesh: more than 32 collision spheres";
    for (uint32_t i = 0; i < sphere_count; ++i) spec->spheres.push_back(read<uint16_t>(sphere_list + i * 2));
    const auto refs = rd(raw + 0x48), remap = (read<uint8_t>(raw + 0x32) & 128) ? rd(raw + 0x3c) : 0u;
    for (uint32_t i = 0; i < count; ++i)
        for (unsigned word = 0; word < 2; ++word) {
            uint32_t bone = read<uint8_t>(refs + i * 4 + (i < spec->one ? 0 : word * 2)) & 127;
            if (remap) bone = read<uint16_t>(remap + bone * 2);
            if (bone >= 128) return "cloth mesh: bone reference invalid";
            spec->required_bones = (std::max)(spec->required_bones, bone + 1);
            spec->bones.push_back(bone);
        }
    const auto *source = read<const float *>(raw + 0x4e);
    if (!source) return "cloth mesh: no vertex source";
    spec->source.assign(source, source + size_t(spec->one) * 3 + size_t(spec->two) * 8);
    // Triangle stream: normals use every primitive; only textured ones are drawn,
    // one corner record at a time (particle index plus its own texture coordinate).
    std::vector<float> uv; std::vector<uint16_t> indices;
    std::map<std::array<uint32_t, 3>, uint16_t> corners;
    bool valid = true;
    const auto corner = [&](uint32_t particle, uint32_t uv_address) {
        particle &= 0x7fff;
        if (particle >= count) { valid = false; return; }
        std::array<uint32_t, 3> key{particle};
        memcpy(&key[1], reinterpret_cast<const void *>(uv_address), 8);
        auto found = corners.find(key);
        if (found == corners.end()) {
            if (part.cloth_particle.size() >= 0xffff) { valid = false; return; }
            found = corners.emplace(key, uint16_t(part.cloth_particle.size())).first;
            part.cloth_particle.push_back(uint16_t(particle));
            float coordinate[2]; memcpy(coordinate, &key[1], 8);
            uv.insert(uv.end(), coordinate, coordinate + 2);
        }
        indices.push_back(found->second);
    };
    const auto triangle = [&](uint32_t a, uint32_t b, uint32_t c) {
        a &= 0x7fff; b &= 0x7fff; c &= 0x7fff;
        if (a >= count || b >= count || c >= count) { valid = false; return; }
        spec->triangles.push_back({uint16_t(a), uint16_t(b), uint16_t(c)});
    };
    const auto strip = [&](const std::vector<uint16_t> &v) {
        // Original parity: the first triangle as listed, then alternating.
        if (v.size() < 3) { valid = false; return; }
        triangle(v[0], v[1], v[2]);
        for (size_t i = 3; i < v.size(); ++i) {
            if ((i - 3) % 2 == 0) triangle(v[i-2], v[i], v[i-1]);
            else triangle(v[i-2], v[i-1], v[i]);
        }
    };
    const auto start = rd(raw + 0x36);
    for (uint32_t offset = 0; valid;) {
        if (offset > 1024 * 1024) return "cloth mesh: triangle stream unterminated";
        const auto at = start + offset; const auto op = read<uint16_t>(at);
        if (op == 0xffff) break;
        if (op & 0x8000) {
            const auto kind = (op >> 4) & 15;
            if (kind == 0) offset += 18; else if (kind == 1) offset += 46; else return "cloth mesh: unknown material command";
            continue;
        }
        const uint32_t n = read<uint16_t>(at + 2);
        if (op == 0x54) {
            for (uint32_t t = 0; t < n; ++t) {
                const auto record = at + 4 + t * 30;
                triangle(read<uint16_t>(record), read<uint16_t>(record + 2), read<uint16_t>(record + 4));
                for (unsigned c = 0; c < 3; ++c) corner(read<uint16_t>(record + c * 2), record + 6 + c * 8);
            }
            offset += 4 + n * 30;
        } else if (op == 0x5453) {
            if (!n) return "cloth mesh: empty strip";
            std::vector<uint16_t> v;
            for (unsigned c = 0; c < 3; ++c) { v.push_back(read<uint16_t>(at + 4 + c * 2)); corner(v.back(), at + 10 + c * 8); }
            for (uint32_t t = 1; t < n; ++t) { const auto record = at + 34 + (t - 1) * 10; v.push_back(read<uint16_t>(record)); corner(v.back(), record + 2); }
            strip(v);
            offset += 24 + n * 10;
        } else if (op == 0x43) {
            for (uint32_t t = 0; t < n; ++t) { const auto record = at + 4 + t * 10; triangle(read<uint16_t>(record), read<uint16_t>(record + 2), read<uint16_t>(record + 4)); }
            offset += 4 + n * 10;
        } else if (op == 0x4353) {
            if (!n) return "cloth mesh: empty strip";
            std::vector<uint16_t> v{read<uint16_t>(at + 4), read<uint16_t>(at + 6), read<uint16_t>(at + 8)};
            for (uint32_t t = 1; t < n; ++t) v.push_back(read<uint16_t>(at + 14 + (t - 1) * 2));
            strip(v);
            offset += 12 + n * 2;
        } else return "cloth mesh: unknown primitive record";
    }
    if (!valid) return "cloth mesh: triangle stream invalid";
    if (indices.empty()) return "cloth mesh: no textured triangles";
    part.vertices = unsigned(part.cloth_particle.size()); part.mirrors = 1; part.one = spec->one; part.two = spec->two;
    part.required_bones = spec->required_bones; part.declaration = declaration;
    if (!owned_actor_buffer_factory(uv.data(), part.vertices, indices.data(), uint32_t(indices.size()), part.uv, part.indices))
        return "cloth mesh: buffer creation failed";
    part.cloth = std::move(spec); part.native_node = node;
    return nullptr;
}
bool capture_owned_actor_vertices(OwnedActorPart &part, uint32_t raw, uint32_t buffer) {
    const auto counts = read<const uint16_t *>(raw + 0x42);
    Mesh mesh{};
    mesh.one = counts[0]; mesh.two = counts[1];
    mesh.duplicates = rd(buffer + 0x60);
    mesh.mirrored = read<uint8_t>(raw + 0x34) & 1;
    mesh.remaps = (read<uint8_t>(raw + 0x32) & 128) ? 128 : 0;
    part.vertices = mesh.one + mesh.two + mesh.duplicates;
    part.mirrors = 1 + mesh.mirrored; part.one = mesh.one; part.two = mesh.two;
    if (!part.vertices || part.vertices > rd(buffer + 0x58)) return false;
    part.work = skin_work(mesh, read<const uint16_t *>(raw + 0x48),
        read<const uint16_t *>(raw + 0x3c), read<const uint16_t *>(buffer + 0x5c), part.required_bones);
    if (part.work.empty()) return false;
    const auto source_floats = (mesh.one * 24 + mesh.two * 56) / sizeof(float);
    for (unsigned mirror = 0; mirror < part.mirrors; ++mirror) {
        const auto *source = read<const float *>(buffer + 0x6e + mirror * 8);
        if (!source) return false;
        part.source.capture(mirror, source, source_floats);
    }
    return true;
}
std::shared_ptr<OwnedActorAssets> capture_owned_actor_assets(uint32_t model, uint32_t manager,
    uint32_t textures, uint32_t default_factor, const char **cause, bool *lasting) {
    const auto refuse = [&](const char *why, bool by_its_data = false) -> std::shared_ptr<OwnedActorAssets> {
        if (cause) *cause = why;
        if (lasting) *lasting = by_its_data;
        return {};
    };
    if (!model) return refuse("no model");
    if (rd(model + 4)) return refuse("linked model (mount/attachment chain)");
    // Only a guard against a damaged part list: an offline sweep of every model file finds up to
    // 22 parts for a player in the largest pieces and 26 in one NPC model file. Nothing downstream is sized by it.
    constexpr size_t most_parts = 64;
    auto assets = std::make_shared<OwnedActorAssets>();
    float light_gain = 1.f;
    uint64_t carried_texture = 0; // the game keeps the last texture it set across parts (see resolve_recipes)
    static DWORD ordinary_declaration = 0; // one fixed-function layout serves every skinned mesh
    for (auto node = rd(model + 0x20); node; node = rd(node + 4)) {
        const auto handle = rd(node + 8);
        if (rd(node + 0xc) || !handle) continue;
        const auto raw = animation_input::resident(handle, manager);
        if (!raw) return refuse("mesh resource not resident yet");
        const auto kind = read<uint8_t>(raw + 0x32) & 127;
        if (kind == 1) {
            if (assets->parts.size() == most_parts) return refuse("more than 64 mesh parts");
            auto &part = assets->parts.emplace_back();
            if (const char *why = capture_owned_cloth_part(part, raw, node, ordinary_declaration))
                return refuse(why, (read<uint8_t>(raw + 0x34) & 1) != 0);   // (mirrored cloth is never taken)
            const auto bind = [](void *context, uint32_t address) -> uint64_t {
                auto &textures = *static_cast<std::vector<Microsoft::WRL::ComPtr<IDirect3DBaseTexture8>> *>(context);
                auto *texture = reinterpret_cast<IDirect3DBaseTexture8 *>(address);
                if (std::none_of(textures.begin(), textures.end(), [=](const auto &t) { return t.Get() == texture; })) textures.emplace_back(texture);
                return address;
            };
            part.recipes = resolve_recipes(raw, textures, 0, bind, &part.textures, 0, true, default_factor, light_gain, true, nullptr, nullptr, &carried_texture);
            if (part.recipes.empty()) return refuse("cloth mesh: material recipe unsupported or texture not uploaded yet");
            ++assets->cloth_parts;
            continue;
        }
        if (kind) return refuse("unknown mesh kind", true);
        const auto buffer = rd(raw + 0x5e);
        if (!buffer) return refuse("mesh buffers not built yet");
        if (rd(buffer + 0x38) != 8) return refuse("unexpected mesh buffer format");
        if (!rd(buffer + 0x40) && !rd(buffer + 0x4c)) continue;
        if (!rd(buffer + 0x40) || !rd(buffer + 0x4c) || !read<uint8_t>(buffer + 0x68)) return refuse("mesh buffers incomplete");
        if (assets->parts.size() == most_parts) return refuse("more than 64 mesh parts");
        auto &part = assets->parts.emplace_back();
        if (!capture_owned_actor_vertices(part, raw, buffer)) return refuse("mesh vertex source unreadable");
        part.declaration = rd(buffer + 0x64);
        if (!part.declaration) return refuse("no vertex declaration");
        ordinary_declaration = part.declaration;
        part.authored_groups = authored_hidden_groups(raw);
        part.reflective = read<uint8_t>(buffer + 0x69) != 0;
        part.uv = read<IDirect3DVertexBuffer8 *>(buffer + 0x4c);
        part.indices = read<IDirect3DIndexBuffer8 *>(buffer + 0x40);
        const auto bind = [](void *context, uint32_t address) -> uint64_t {
            auto &textures = *static_cast<std::vector<Microsoft::WRL::ComPtr<IDirect3DBaseTexture8>> *>(context);
            auto *texture = reinterpret_cast<IDirect3DBaseTexture8 *>(address);
            if (std::none_of(textures.begin(), textures.end(), [=](const auto &t) { return t.Get() == texture; })) textures.emplace_back(texture);
            return address;
        };
        const char *recipe_cause = "mesh has no drawable triangles"; uint32_t recipe_detail = 0;
        part.recipes = resolve_recipes(raw, textures, 0, bind, &part.textures, 0, true, default_factor, light_gain, false, &recipe_cause, &recipe_detail, &carried_texture);
        if (part.recipes.empty()) {
            char text[160]; snprintf(text, sizeof text, "%s (code 0x%x, mesh part %zu)", recipe_cause, recipe_detail, assets->parts.size());
            return refuse(scene_cause(text), recipe_detail != 0);   // (a code: a record of the mesh's own that we do not read)
        }
        if (assets->parts.size()==1 && part.one==3 && !part.two && part.recipes.size()==1 &&
            read<uint8_t>(raw+0x32)==128 && counter_proxy_vertices(read<const void *>(buffer+0x6e))) {
            const auto &draw=part.recipes[0].draw;
            const auto rig=animation_input::resident(rd(model+0xc),manager);
            assets->counter_proxy_mesh=rig && read<uint16_t>(rig+0x32)==2 && draw.count==3 && draw.topology==4 && !draw.mirror;
        }
    }
    assets->counter_proxy_mesh=assets->counter_proxy_mesh && assets->parts.size()==1;
    if (assets->parts.empty()) return refuse("model has no drawable mesh parts");
    if (assets->cloth_parts) {
        // Collision spheres: 64 slots of 18 bytes, 0x6c past the skeleton's point table.
        const auto rig = animation_input::resident(rd(model + 0xc), manager);
        if (!rig) return refuse("cloth mesh: skeleton resource not resident");
        const auto points = rig + 0x34 + read<uint16_t>(rig + 0x32) * 30u;
        const auto table = points + 4 + read<uint16_t>(points) * 26u + 0x6c;
        for (unsigned i = 0; i < 64; ++i) {
            ClothSphere sphere;
            sphere.bone = read<int16_t>(table + i * 18); sphere.radius = read<float>(table + i * 18 + 2);
            memcpy(sphere.offset, reinterpret_cast<const void *>(table + i * 18 + 6), 12);
            assets->spheres.push_back(sphere);
        }
    }
    return assets;
}
}
