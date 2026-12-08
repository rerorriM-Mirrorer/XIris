#pragma once
#include "actor_handoff.hpp"
#include "scene_registry.hpp"
#include "scenery_renderer.hpp"
#include "../scene/recipes.hpp"
#include "owned_actor_gpu_skin.hpp"

namespace xi12::native {
struct MotionSink;
inline std::vector<std::vector<ActorPass>> owned_actor_passes(const OwnedActorAssets &assets,
    const OwnedActorMaterials &material) {
    uint32_t hidden = 0;
    for (unsigned i = 0; i < material.groups.size(); ++i) hidden |= uint32_t(material.groups[i] != 0) << i;
    // Stock draws persist authored exclusions in the actor. Resolve them for
    // the entire owned model so cold ownership does not require a stock draw
    // to hide an earlier base part excluded by a later garment.
    for (const auto &part : assets.parts) hidden |= part.authored_groups;
    std::vector<std::vector<ActorPass>> result(assets.parts.size());
    for (size_t p = 0; p < assets.parts.size(); ++p) {
        const auto &part = assets.parts[p];
        for (const auto &recipe : part.recipes) {
            if (hidden & (1u << scene::recipe_group(recipe.authored[3],recipe.authored[7],part.reflective))) continue;
            float gain; memcpy(&gain,&recipe.authored[4],sizeof gain);
            // Body: ambient scaled by the light factor. Cloth: ambient as is, emissive above 1.5.
            uint32_t ambient = part.cloth ? material.ambient & 0xffffff : 0;
            if (!part.cloth) for (unsigned shift : {0u,8u,16u})
                ambient |= uint32_t((std::min)(255.0,double((material.ambient >> shift)&255)*gain)) << shift;
            const auto &d = recipe.draw;
            // A reflective pass adds an environment map, weighted by its authored strength (word 9, a float) in the
            // factor's alpha (the game's stage 1: MODULATEALPHA_ADDCOLOR); it is not blended. The body draw
            // (0x1002B6F0 in the local client) picks the actor's own map when the recipe's word 3 has a high half and
            // the actor carries one; otherwise, when word 10 (a float) is non-zero, the sky reflection.
            auto *environment = recipe.authored[3] >> 16 ? material.environment.Get() : nullptr;
            DWORD coords = D3DTSS_TCI_CAMERASPACENORMAL;
            float sky_strength, strength;
            memcpy(&sky_strength,&recipe.authored[10],sizeof sky_strength);
            memcpy(&strength,&recipe.authored[9],sizeof strength);
            if (!environment && sky_strength != 0.f && material.sky && material.sky_transform_ready) {
                environment = material.sky.Get(); coords = D3DTSS_TCI_CAMERASPACEREFLECTIONVECTOR;
            }
            const uint32_t alpha = environment ? uint32_t(int32_t(strength * .5f)) & 255 : 128u;
            ActorPass pass{reinterpret_cast<IDirect3DBaseTexture8 *>(uintptr_t(d.textures[0])),ambient,
                (alpha << 24) | (recipe.authored[0]&0xffffff),gain,d.first,d.count,D3DPRIMITIVETYPE(d.topology),d.mirror,environment,
                part.cloth && gain > 1.5f ? gain - 1.5f : 0.f};
            pass.environment_coords = coords;
            if (!part.cloth) pass.ambient_gain = gain;
            pass.flash = material.flash;
            result[p].push_back(pass);
        }
    }
    return result;
}
// The colour alpha the game gives this body's draw, as a byte out of 128 (PerActor_FourBucketStaggeredUpdate,
// 0x100CBF06..0x100CBF6C in the local client): the near-camera fade (x1.25 below 0.8, else 1) times the arrival fade,
// capped at 1, times 128, truncated. At or below 1e-4 the game skips the draw; 0 draws nothing either. Live state,
// read on the game thread like the rest of the draw.
inline uint8_t owned_actor_alpha(uintptr_t actor) {
    if (!actor) return 128;
    float arrival,near_camera;
    memcpy(&arrival,reinterpret_cast<const void *>(actor+0x59c),sizeof arrival);
    memcpy(&near_camera,reinterpret_cast<const void *>(actor+0x664),sizeof near_camera);
    // x87 compares: an unordered (NaN) near fade takes the scaled branch, an unordered product is kept (and draws
    // nothing), only a product above 1 is capped.
    double p=!(near_camera>=0.8f) ? double(near_camera)*1.25 : 1.0;
    p*=arrival;
    if (p>1.0) p=1.0;
    if (!(p>double(1e-4f))) return 0;
    return uint8_t(int(128.0*p));
}
inline bool owned_actor_current(const SceneRegistry &scene,const SceneObject &o) {
    return scene.schedule_actor_pose && o.family==SceneFamily::Actor && o.actor && !o.hidden && o.native_ready &&
        !o.empty_interaction && !o.interaction_proxy &&
        o.owned_assets && o.owned_deformation && o.owned_assets_model && o.owned_assets_model==o.owned_pose_model &&
        o.owned_pose_tick==o.actor_ticks && o.owned_deformation->pose_tick==o.actor_ticks &&
        o.owned_deformation->assets_owner==o.owned_assets_owner && o.owned_deformation->assets_revision==o.owned_assets_revision &&
        o.owned_materials.current(o.actor,o.owned_assets_model,scene.actor_scene_ticks);
}
// Lighting can use retained geometry after a distance or budget release.
// Eye admission separately preserves the game's model limits by default.
// Only an eye may admit the optional Invisible publication; lighting keeps logical hiding.
inline bool owned_actor_retained(const SceneRegistry &scene,const SceneObject &o,bool eye_view=false) {
    return scene.schedule_actor_pose && o.family==SceneFamily::Actor && !(eye_view ? scene.actor_visual_hidden(o) : o.hidden) &&
        !o.empty_interaction && !o.interaction_proxy && o.owned_assets && o.owned_deformation && o.owned_pose &&
        o.owned_pose_tick==o.actor_ticks && o.owned_deformation->pose_tick==o.actor_ticks &&
        o.owned_deformation->assets_owner==o.owned_assets_owner && o.owned_deformation->assets_revision==o.owned_assets_revision &&
        o.owned_materials.publications;
}
inline bool owned_actor_eye_visible(const SceneRegistry &scene,const SceneObject &o) {
    return owned_actor_retained(scene,o,true) &&
        (scene.vr_keep_unloaded_characters ||
            (o.actor && o.owned_pose_model && o.owned_pose_model==o.owned_assets_model));
}
struct OwnedActorView {
    uint64_t frame=UINT64_MAX,tick=0,pose_tick=0,material_tick=0; unsigned passes=0;bool culled=false;
    bool current(uint64_t f,uint64_t p,uint64_t m) const {return frame==f && pose_tick==p && material_tick==m && (passes || culled);}
#ifdef XI12_SCENE_DEBUG
    DirectX::XMFLOAT4X4 view{},projection{};
#endif
};
inline unsigned owned_actor_eye_mask(const OwnedActorView &left,const OwnedActorView &right,uint64_t frame,uint64_t pose,uint64_t material) {
    return unsigned(left.current(frame,pose,material)) | (unsigned(right.current(frame,pose,material))<<1);
}
struct OwnedActorBodyLedger {
    uint64_t candidates=0,main_uncovered=0,eyes_uncovered=0,pose_unavailable=0,suppressed=0,pose_failed=0,main_stale=0;
    uint64_t eyes_stale=0; // debug builds: eye-view draws whose parts differ from the model the game holds then
    bool require(bool main,bool eyes) {
        ++candidates;
        if(!main){++main_uncovered;return false;}
        if(!eyes){++eyes_uncovered;return false;}
        return true;
    }
    void result(unsigned result) {if(result){++suppressed;pose_failed+=result==2;}else ++pose_unavailable;}
};
// a body our main view drew this frame, as it drew it,
// for the ray-traced sun's casters: the positions it was drawn from (never skinned again for this, never a copy kept
// from another frame), its parts and their passes.
struct SunBodySource {
    uint64_t key = 0, generation = 0;               // its scene record
    DirectX::XMFLOAT3 position{};                   // where it stands (the record's placement)
    uint8_t alpha = 128;                            // the colour alpha its draw took, out of 128 (owned_actor_alpha)
    ID3D12Resource *buffer = nullptr;               // the buffer its positions were drawn from
    D3D12_RESOURCE_STATES *state = nullptr;         // that buffer's state (its skin output's); nullptr: an upload slice
    UINT64 offset = 0;                              // where its streams start in `buffer`
    UINT bytes = 0;                                 // all of them: positions and normals of every part and mirror
    D3D12_GPU_VIRTUAL_ADDRESS base = 0;             // `buffer` + `offset`, as the parts' streams name them
    std::shared_ptr<const OwnedActorDeformation> deformation;   // what they hold
    std::shared_ptr<const OwnedActorAssets> assets;
    const std::vector<ActorPartDraw> *parts = nullptr;
};
// One retained deformation/upload and late publication shared by every view.
class OwnedActorRenderer {
public:
    void init(Device &device, Renderer &renderer, uint32_t entity,bool suppress_body=false,bool all=false,
        std::shared_ptr<OwnedActorGpuSkin> gpu_skin={});
    void shutdown();
    bool render(const SceneRegistry &scene, const SceneryTarget &target,
        const DirectX::XMFLOAT4X4 &view, const DirectX::XMFLOAT4X4 &projection);
    bool render(const SceneRegistry &scene, Image &color, Image &depth,
        const DirectX::XMFLOAT4X4 &view, const DirectX::XMFLOAT4X4 &projection, unsigned view_id=0, const LookShift &shift={});
    // The main view draws our copy where the game draws this body (its model draw), so the main view shows exactly
    // the characters the game draws (its characters-shown limit, its culling, its hiding), in the game's order.
    // Scenery-time calls for the main view draw nothing; the eye views are drawn there as before.
    // A copy whose parts differ from the model the game is drawing now (a gear change or a weapon shown or hidden
    // since our capture) is not drawn; the game draws that frame and the ledger counts it as stale.
    bool render_eye_actor(const SceneRegistry &,uintptr_t,const SceneryTarget &,const DirectX::XMFLOAT4X4 &,const DirectX::XMFLOAT4X4 &,bool culled=false);
    bool render_main(const SceneRegistry &scene, uintptr_t actor, Image &color, Image &depth,
        const DirectX::XMFLOAT4X4 &view, const DirectX::XMFLOAT4X4 &projection, const LookShift &shift={});
    // L4b, at the cut: every body our main view drew this frame (at an alpha above 0) from the buffer it still holds,
    // into `out`. Returns how many the game drew itself this frame instead (their parts stale: a gear change, a weapon
    // drawn); `reposed`: how many were skinned again after their draw (left out: their buffer no longer holds the drawn
    // pose).
    unsigned sun_casters(const SceneRegistry &scene, std::vector<SunBodySource> &out, unsigned &reposed);
    bool covers_main(const SceneRegistry &scene, uintptr_t actor) const;
    unsigned covered_eyes(const SceneRegistry &scene,uintptr_t actor) const;
    bool covers_eyes(const SceneRegistry &scene, uintptr_t actor) const {return covered_eyes(scene,actor)==3;}
    bool body_coverage(const SceneRegistry &scene,uintptr_t actor,bool main_displayed,bool eyes);
    uint32_t body_triangles() const {return body_actor_?body_actor_->triangle_count_:triangle_count_;}
    uint32_t body_model() const {return body_actor_?body_actor_->main_model_:main_model_;}
    void body_result(unsigned result) {if(body_actor_)body_actor_->ledger_.result(result);else ledger_.result(result);}
#ifdef XI12_SCENE_DEBUG
    void dump_views(FILE *file) const;
    void request_gpu_audit(uint32_t entity) {if(gpu_skin_)gpu_skin_->audit_entity=entity;}
#endif
private:
    const SceneObject *prepare(const SceneRegistry &scene,bool main_view);   // false: an eye's view
    void record_motion(MotionSink &sink,const SceneRegistry &scene,unsigned bias);
    void sync(const SceneRegistry &scene);
    OwnedActorRenderer *find_actor(uintptr_t actor) const;
    struct Entry {uint64_t generation;std::unique_ptr<OwnedActorRenderer> renderer;};
    std::unordered_map<uint64_t,Entry> entries_;
    std::unordered_map<uintptr_t,OwnedActorRenderer *> actors_;
    OwnedActorRenderer *body_actor_=nullptr;
    uint64_t set_frame_=UINT64_MAX,source_key_=0;
    bool all_=false;
    Device *device_=nullptr;
    Renderer *r_=nullptr;
    std::shared_ptr<OwnedActorGpuSkin> gpu_skin_;
    OwnedActorGpuOutput gpu_output_;
    // Stage 2 motion: the other skinning buffer, and which buffer the main view showed in which frame. A new pose is
    // skinned into the buffer not shown last, so that one still holds the previous positions.
    OwnedActorGpuOutput gpu_spare_;
    const ID3D12Resource *shown_buffer_=nullptr;
    uint64_t shown_frame_=UINT64_MAX;
    uint32_t entity_=0;
    UploadAlloc streams_{};
    UINT size_class_=0;
    std::shared_ptr<OwnedActorDeformation> deformation_;
    std::shared_ptr<OwnedActorAssets> assets_;
    std::vector<ActorPartDraw> parts_;
    uint64_t material_tick_=UINT64_MAX, main_frame_=UINT64_MAX, main_stale_frame_=UINT64_MAX; // the last frame the main view left to the game for stale parts
#ifdef XI12_SCENE_DEBUG
    uint32_t logged_sky_=UINT32_MAX; // the last logged reflection-pass summary (debug)
#endif
    uintptr_t main_actor_=0, observed_actor_=0;
    uint64_t main_key_=0,main_generation_=0,main_pose_tick_=0,main_material_tick_=0,main_assets_owner_=0,main_assets_revision_=0;
    // the main view's draw this frame: its alpha, the positions' address it drew from and their deformation, and
    // the streams' size (every part and mirror).
    uint8_t main_alpha_=0;
    D3D12_GPU_VIRTUAL_ADDRESS main_streams_=0;
    const OwnedActorDeformation *main_deformation_=nullptr;
    UINT streams_bytes_=0;
    std::array<OwnedActorView,3> views_{};   // main, left, right
    bool suppress_body_=false, passes_ready_=false;
    uintptr_t in_place_actor_=0;
    uint32_t triangle_count_=0,main_model_=0;
    OwnedActorBodyLedger ledger_;
};
}
