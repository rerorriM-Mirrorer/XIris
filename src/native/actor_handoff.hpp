#pragma once
#include "native.hpp"
#include "../scene/protocol.hpp"
#include <array>
#include <DirectXMath.h>
#include <memory>
#include <wrl/client.h>
#include <cstdio>

namespace xi12::scene { struct PoseData; }

namespace xi12::native {
struct SceneRegistry;
struct SceneObject;
struct SharedActorPose;
struct ClientText;
struct SceneryTarget;
struct ActorView {
    const SceneryTarget &target;
    const DirectX::XMFLOAT4X4 &view, &projection;
    uint32_t lamp_lights = 0;   // bit i: the material's light i came from a lamp (its lamp key; L4a's sun copies skip it)
    bool glows = false;         // the body carries a glow (an aura definition): it keeps light of its own (LookOptions::glow_light)
};
struct ActorPass {
    IDirect3DBaseTexture8 *texture;
    DWORD ambient, factor;
    float light_gain;
    UINT first, count;
    D3DPRIMITIVETYPE type;
    UINT mirror;
    IDirect3DBaseTexture8 *environment;
    float emissive = 0; // cloth: the material glows by its light factor above 1.5
    // How an environment pass generates its stage-1 coordinates: the camera-space normal through the game's
    // environment matrix (the actor's own map, +0x858), or the camera-space reflection vector through the sky
    // reflection matrix (the actor's sky map, +0x868). See ActorEnvironment.
    DWORD environment_coords = D3DTSS_TCI_CAMERASPACENORMAL;
    // What the game multiplied the zone's flat light by in `ambient` (the light factor; 1 for cloth, whose flat light is as it is).
    float ambient_gain = 1;
    float flash = 0;   // the target flash (0 to 1): under GI, the game's flat light takes back that share
};
// The two stage-1 texture matrices the game's body draw (0x1002B6F0 in the local client) uses for environment passes:
// `normal` for the actor's environment map (its +0x858, coordinates from the camera-space normal), `reflection` for
// the sky reflection (its +0x868, coordinates from the camera-space reflection vector).
struct ActorEnvironment {
    D3DMATRIX normal{}, reflection{};
};

#ifdef XI12_SCENE_DEBUG
extern uint32_t scene_draw_actor_debug; // the actor whose owned body draw is being recorded (env audit)
#endif
struct ActorPartDraw {
    VertexBuffer8 *uv;
    IndexBuffer8 *indices;
    DWORD declaration;
    D3D12_VERTEX_BUFFER_VIEW streams[2][2]; // mirror, position/normal
    std::vector<ActorPass> passes;
};

using ActorLightTint = uint32_t (__thiscall *)(uint32_t, scene::Light *);

struct ActorMaterialEffects {
    IDirect3DBaseTexture8 *shine = nullptr;
    IDirect3DTexture8 *refraction = nullptr;
    uint32_t color = 0, refraction_factor = 0;
    float u = 0, v = 0, level = 0;
    bool refract = false,wrap_shine = false;
};

bool draw_actor(Device *device, const scene::Material &material, const std::vector<ActorPartDraw> &parts, ActorLightTint tint, uint32_t game_device, bool write_depth, const ActorEnvironment *environment = nullptr, const ActorView *view = nullptr, const ActorMaterialEffects *effects = nullptr);
// A body's aura outline as the game draws it now (discover_actor_aura): its definition (the count byte at +0x31,
// eight-byte entries from +0x3C: radius, then colour) and its turning angle in whole degrees.
struct ActorAura {
    uint32_t definition;
    int32_t angle;
    float radius_scale, degree;
};
// A partly transparent body (colour alpha below 0x80), or any body with an aura, drawn as the game draws it: opaque
// into a cleared offscreen target that shares the view's depth, then laid over the view with the alpha, its glow behind it
// (when `aura`: body_glow.hpp).
bool draw_actor_faded(Device *device, const scene::Material &material, const std::vector<ActorPartDraw> &parts, ActorLightTint tint, uint32_t game_device, const ActorView &view, uint8_t alpha, const ActorEnvironment *environment = nullptr, const ActorAura *aura = nullptr, const ActorMaterialEffects *effects = nullptr, bool over_light = false);
Device *actor_device();
bool actor_declaration(Device *device, DWORD handle);
// The body observer: the game's two model-draw calls (owned bodies) and its actor destructor call sites.
bool install_actor_client();
// The game is about to draw `actor` with `model` (its model draw), or has finished (0, 0).
void scene_actor_body_scope(Device *device, uintptr_t actor, const float *position = nullptr, const float *direction = nullptr,
                            uint32_t body = 0, uint32_t look = 0, uint32_t color = 0x80808080);
bool scene_actor_replace_body(Device *device,uint32_t self,uint32_t actor,uint32_t body,uint32_t look);
void remove_actor_client();
bool scene_actor_buffers(const float *uv, uint32_t vertices, const uint16_t *indices, uint32_t count,
    Microsoft::WRL::ComPtr<IDirect3DVertexBuffer8> &uv_buffer, Microsoft::WRL::ComPtr<IDirect3DIndexBuffer8> &index_buffer);

class ActorHandoff {
public:
    static bool npc_shadow_candidate(uint32_t actor);
    static bool scene_pose_ready(ClientText text);
    static void scene_pose_tick(SceneRegistry &scene, uint32_t actor);
    // The game's per-actor draw step, before its pose: this frame's head-look inputs (SceneRegistry::actor_look_step).
    static void scene_look_step(SceneRegistry &scene, uint32_t actor, const float *position, const float *direction);
    // Private native calculation; native CPU storage is published only at its original admitted model visit.
    static std::shared_ptr<scene::PoseData> scene_shared_pose(SceneObject &object, uint32_t model, uint64_t tick,
        const float *body = nullptr, uint32_t look = 0, bool reuse = false);
#ifdef XI12_SCENE_DEBUG
    static void scene_shared_dump(FILE *file, const SceneObject &object);
#endif
    static bool scene_shared_draw_pose(SceneRegistry &scene, uint32_t actor, uint32_t body, uint32_t look,
        const float *position, const float *direction);
    static void scene_material_tick(SceneRegistry &scene);
    static void scene_material_object(SceneRegistry &scene, SceneObject &object);
    // At the game's model draw of `object` (the point where its body draw computes it): the sky reflection matrix.
    static void scene_sky_transform(SceneObject &object);
    // The same matrix from the game's current inputs (false when they were not found).
    static bool sky_transform(D3DMATRIX &out);
    // What the game draws of the model the actor holds now (+0x6B8): the model, its part nodes, their meshes and hide
    // bytes (0 without one). Our copy is current only while its parts carry this signature.
    static uint64_t actor_parts_signature(uint32_t actor);
    // 0: unavailable (retain stock); 1: native pose/validity published; 2: native pose failed (stock also draws nothing).
    static unsigned scene_body_pose(uint32_t self,uint32_t actor,uint32_t body,uint32_t look,uint32_t model,uint32_t triangles);
    static bool scene_draw(Device *device, const scene::Material &material,
        const std::vector<ActorPartDraw> &parts, const ActorView &view, uint8_t alpha = 128,
        const ActorEnvironment *environment = nullptr, // required when a pass carries an environment map
        uint32_t actor = 0, // its aura outline, when it carries one
        bool over_light = false); // laid over the finished light (an Invisible body, issue 98): Device::draw_actor_faded
    // The aura outline `actor` carries now ({} without one, while the game's aura setting is off, or when the client's
    // aura passes were not found).
    static ActorAura scene_aura(uint32_t actor);
    // The game's draw of this body was replaced by ours this frame: turn its aura as that draw would have.
    static void scene_aura_step(uint32_t actor);
};
}
