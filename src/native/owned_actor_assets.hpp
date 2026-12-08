#pragma once
#include "native.hpp"
#include "owned_actor_vertices.hpp"
#include "client_discovery.hpp"
#include "../scene/skin_work.hpp"
#include "../scene/cloth.hpp"
#include <wrl/client.h>

namespace xi12::native {
struct OwnedActorGpuMesh;
// Source mesh and authored recipe retained independently of the game's model
// allocation. Per-frame light, group and fade inputs are still game-owned.
struct OwnedActorPart {
    unsigned vertices = 0, mirrors = 0, one = 0, two = 0, required_bones = 0;
    DWORD declaration = 0;
    uint32_t authored_groups = 0;
    bool reflective = false;
    OwnedActorVertices source;
    std::vector<scene::SkinWork> work;
    std::vector<scene::RecipeDraw> recipes;
    Microsoft::WRL::ComPtr<IDirect3DVertexBuffer8> uv;
    Microsoft::WRL::ComPtr<IDirect3DIndexBuffer8> indices;
    std::vector<Microsoft::WRL::ComPtr<IDirect3DBaseTexture8>> textures;
    // Simulated mesh: drawn vertices take their position and normal from particles.
    std::shared_ptr<scene::ClothSpec> cloth;
    std::vector<uint16_t> cloth_particle; // particle of each drawn vertex
    uint32_t native_node = 0;             // the game's instance; read only while its model is current
};
struct OwnedActorAssets {
    std::shared_ptr<OwnedActorGpuMesh> gpu_mesh; // immutable bind/work upload, one per captured model generation
    bool counter_proxy_mesh = false; // Exact verified rig/recipe/vertices; logical model must also match.
    std::vector<OwnedActorPart> parts;
    unsigned cloth_parts = 0;
    std::vector<scene::ClothSphere> spheres; // skeleton collision spheres, for cloth
};
// Loaded-client cloth contract (zone wind, per-actor inputs), discovered once.
using OwnedClothClient = ClothClient;
extern OwnedClothClient owned_cloth_client;
// Our own UV/index buffers for meshes the game draws without prebuilt buffers.
using OwnedActorBufferFactory = bool (*)(const float *uv, uint32_t vertices, const uint16_t *indices, uint32_t count,
    Microsoft::WRL::ComPtr<IDirect3DVertexBuffer8> &uv_buffer, Microsoft::WRL::ComPtr<IDirect3DIndexBuffer8> &index_buffer);
extern OwnedActorBufferFactory owned_actor_buffer_factory;
// Read-only resident data acquisition. No original draw, light preparation or
// palette-valid publication is needed to copy an ordinary NPC's body.
bool capture_owned_actor_vertices(OwnedActorPart &part, uint32_t raw, uint32_t buffer);
// One cloth mesh resource (kind 1) into a part: simulation input, drawn corners, our buffers. Null, or the cause.
const char *capture_owned_cloth_part(OwnedActorPart &part, uint32_t raw, uint32_t node, DWORD declaration);
// On refusal `cause` names the first unsupported or unready input (static text), and `lasting` says whether the
// model's own data was refused (it reads the same until the model changes) and not something still to come.
std::shared_ptr<OwnedActorAssets> capture_owned_actor_assets(uint32_t model, uint32_t manager,
    uint32_t textures, uint32_t default_factor, const char **cause = nullptr, bool *lasting = nullptr);
}
