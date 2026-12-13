#pragma once
#include "world_casters.hpp"
#include "material_maps.hpp"
#include <memory>
#include <wrl/client.h>

namespace xi12::native {
// Discovered from the loaded scenery draw, not a table of client-build offsets.
struct SceneryLayout {
    uintptr_t instance = 0;
    uint32_t lod[3]{}, distance[2]{}; // low, medium, high; squared near/far boundaries
    uint32_t placement_cull = 0;
    uint32_t texture = 0, two_sided = 0, bump_vertices = 0, bump_triangles = 0, bump_texture = 0;
    uint32_t normalize_normals = 0;
    bool refresh_textures = false;
    uint32_t local_light_ids = 0;
    uint32_t inherited_light_slots = 0;
    uint32_t drawn_counter = 0; // incremented by the original routine once a placement passed its own distance/cull/LOD tests
    uint32_t pool_light_table = 0;
    uintptr_t bias[2]{};
    int32_t light_record_bias = 0;
    uint32_t light_record_stride = 0, light_data = 0;
    std::array<uintptr_t,4> calls{};
};
struct SceneryInputLayout {
    uintptr_t directional = 0, dual_directional = 0, ambient = 0, ambient_float = 0, fog = 0, tint = 0;
    uintptr_t environment = 0, device = 0;
    uint32_t area = 0, default_light = 0, default_ambient = 0, dual = 0;
};
struct SceneryInputs {
    D3DLIGHT8 directional[2]{}; // original fixed-function lights, after the game's tint (its gamma emulation for dim lights)
    D3DLIGHT8 shader_directional{}; // packed scenery always uses the single-light query
    alignas(16) DirectX::XMFLOAT4 shader_ambient{}; // native output, complete aligned RGBA; not packed ambient / 255
    DWORD ambient = 0, fog_color = 0;
    float fog_start = 0, fog_end = 0;
    unsigned light_count = 0;
    bool ready = false;
};
const char *discover_scenery_inputs(ClientText text, const SceneryLayout &scenery, SceneryInputLayout &out);
SceneryInputs read_scenery_inputs(uintptr_t renderer, uintptr_t area, const SceneryInputLayout &layout);
// Directional: the game's lamp-pool default (a lamp not yet published since the pool reset), set by the game and adding
// no light; drawn like Resolved.
enum class LocalLightState { Resolved, Inherited, Unsupported, Directional };
LocalLightState read_scenery_local_light(uintptr_t table, uint32_t id, const SceneryLayout &layout, const SceneryInputLayout &inputs, D3DLIGHT8 &out);
bool read_inherited_scenery_light(uintptr_t renderer,unsigned slot,const SceneryLayout &layout,const SceneryInputLayout &inputs,D3DLIGHT8 &out,bool &active);
const char *discover_scenery_layout(ClientText text, const WorldCasterLayout &world, SceneryLayout &out);
// The game's three-way detail choice inside its scenery routine `instance`: at `select`, mesh-slot loads for far (+28),
// middle (+52) and near (+57) by squared distance (+37, +13). Full detail changes the far and middle operand bytes to
// the near slot's, as the lodfix add-on does; refused when they already read so.
const char *discover_scenery_detail(ClientText text, uintptr_t &instance, uintptr_t &select);
// Notes the game's own far and middle bytes at `select` (read unchanged, before full detail writes them); afterwards a
// discovery of the same code reads the noted originals and accepts our own change.
void note_scenery_detail(uintptr_t select);
uint8_t scenery_detail_original(uintptr_t select, unsigned offset);   // offset 28 or 52: the noted byte; else the live one
unsigned scenery_pose(unsigned count, float phase);
unsigned scenery_lod(const float (&distance)[2], const DirectX::XMFLOAT3 &eye, const DirectX::XMFLOAT3 &origin);
bool scenery_visible(const CasterBounds &bounds, const DirectX::XMFLOAT4X4 &world_to_clip);

struct SceneryVertex {
    DirectX::XMFLOAT3 position, normal;
    uint32_t color;
    DirectX::XMFLOAT2 uv;
    DirectX::XMFLOAT3 tangent;
};
static_assert(sizeof(SceneryVertex) == 48);
struct ScenerySurface {
    std::vector<SceneryVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<std::vector<DirectX::XMFLOAT3>> poses;
    Microsoft::WRL::ComPtr<IDirect3DBaseTexture8> texture, normal_map;
    uint64_t texture_identity = 0;   // the texture's identity as the game names it (scenery_texture_identity; 0: unknown)
    MaterialLabel label;
    bool blend = false, two_sided = false, bump = false;
    // The water's surface (path tracing's water mirrors): a surface with no picture of its own, level at one height, in
    // a model the game names as water (scenery_water_name), painted the water's colour (the
    // sea in Mhaura and Selbina; under the game's effects in Bastok Markets); it says where the water's surface is. `height`: that height; `box`: its extent on
    // the ground (min x, min z, max x, max z); both in the model's own space.
    bool water = false;
    float height = 0, box[4]{};
    // The sea round a ship (the models "sea1_h", "sea1_m", "sea1_l" of the nine ship zones, the only ones so named in
    // the game's files): the same surface with a picture of its own, the game's picture of the sea. Where it does not
    // lie under the zone's water, path tracing leaves it to the game's light (scenery_renderer.cpp).
    bool sea = false;
    // The water's surface as a picture (Al'Taieu's sea, a cut-out whose texture the game names "suimen", water surface):
    // kept out of the rays, as the game's own water is, so its solid texels cast no lattice on the sea floor below.
    bool water_sheet = false;
    // Level (not see-through, every corner at one height, every corner's normal straight up or down), and a level picture
    // the game names as the water's surface (scenery_texture_water_picture: Mount Zhayolm's river, a sea's picture at the
    // zone's level): the water's surface itself, whatever the zone's water says under it (scenery_renderer.cpp).
    bool level = false, water_picture = false;
};
// Whether a texture record's picture is named as the water's surface: a sea ("umi", "sea"), a river ("riv"), a lake
// ("lake": Uleguerand's ice), Al'Taieu's sea ("suime").
bool scenery_texture_water_picture(uintptr_t record);
// Whether the game's own name for a model says water.
bool scenery_water_name(const char *model);
// A texture record's identity as the game names its picture (the material maps' names file, scripts/material-names.py):
// FNV-1a 64 over its 16-character name, its own 4-character tag and its folders' tags up to the file's top. The same
// whether the picture is the game's or an HD pack's, so a replaced texture still finds its maps. 0: unknown.
uint64_t scenery_texture_identity(uintptr_t record);
// Whether the game names a texture record's picture as the water's surface ("suimen", "suime2": the name's second eight
// characters, after its group's; false where names are unresolved).
bool scenery_texture_water(uintptr_t record);
struct SceneryAsset {
    uintptr_t source = 0;
    // revision: the shape (buffers, counts, flags); texture_revision: the texture bindings (scenery_asset_revision).
    uint64_t revision = 0, texture_revision = 0, sampled_snapshot = 0;
    std::vector<Microsoft::WRL::ComPtr<IDirect3DResource8>> source_buffers; // pin identities across replacement
    unsigned kind = 0, groups = 0, parts = 0;
    char name[17]{};   // the model's name as the game holds it
    uint64_t plain_primitives = 0, bump_primitives = 0;
#ifdef XI12_SCENE_DEBUG
    std::array<uint8_t, 32> header_bytes{}; // raw diagnostic window, never a layout/admission/discovery key
#endif
    const char *reason = "unread asset";
    // plain_stream: read as the game's transport drawer draws (every part's plain strip, whatever the kind; see
    // read_scenery_asset); the scenery routine draws a kind-3 model's bump triangles instead.
    bool covered = false, empty = false, plain_stream = false;
    CasterBounds bounds{};
    std::vector<ScenerySurface> surfaces;
    std::vector<uintptr_t> pending_texture_slots;
};
// Called at zone/resource admission, never from the D3D8 per-draw path. A failed
// submesh rejects the entire asset; no partially owned placement can be suppressed.
std::shared_ptr<SceneryAsset> read_scenery_asset(uintptr_t asset, const WorldCasterLayout &world, const SceneryLayout &layout,
    bool plain_stream = false);
// The asset's shape revision, with the revision of its texture bindings in `textures`; the second form mixes both.
uint64_t scenery_asset_revision(uintptr_t asset, const WorldCasterLayout &world, const SceneryLayout &layout, uint64_t &textures,
    bool plain_stream = false);
uint64_t scenery_asset_revision(uintptr_t asset, const WorldCasterLayout &world, const SceneryLayout &layout, bool plain_stream = false);
// Only the texture bindings changed (same shape revision): rebinds the read surfaces' textures and the slots still
// waiting, in place. False when the parts no longer match the read surfaces (read the asset again).
bool refresh_scenery_textures(SceneryAsset &asset, const WorldCasterLayout &world, const SceneryLayout &layout);
// A slot of a model still waiting for its textures: bound now, or the model is gone (true too: read it again).
bool scenery_texture_ready(uintptr_t slot, const WorldCasterLayout &world);
// scenery_asset_revision for a model the game may have freed meanwhile: 0 (changed) where it can no longer be read.
uint64_t scenery_asset_revision_guarded(uintptr_t asset, const WorldCasterLayout &world, const SceneryLayout &layout, uint64_t &textures,
    bool plain_stream);
}
