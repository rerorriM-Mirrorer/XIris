#pragma once
#include <string>
#include "scene_registry.hpp"
#include "actor_scheduler.hpp"
#include "scenery_renderer.hpp"
#include <wrl/client.h>

namespace xi12::native {
// Debug-only GPU consumer of SceneRegistry. Never changes game transforms/input.
class OwnedActorRenderer;
class CharacterEyeVisibility;
struct SceneDebugView {
    explicit SceneDebugView(SceneRegistry &source, SceneryRenderer &color) : registry(source), scenery_color_(color) {}
    SceneRegistry &registry;
    bool init(Device &device, Renderer &renderer, const WorldCasterLayout &layout, const TransportCasterLayout &transport);
    void shutdown();
    void begin(const ZoneLight &light, uint64_t frame, const D3DMATRIX &view, const D3DMATRIX &projection, IDirect3DDevice8 &api) {
        if (enabled_) {
            memcpy(&reference_view_,&view,64); memcpy(&reference_projection_,&projection,64);
            api.GetMaterial(&reference_material_);
            api.GetRenderState(D3DRS_DIFFUSEMATERIALSOURCE,&diffuse_source_); api.GetRenderState(D3DRS_AMBIENTMATERIALSOURCE,&ambient_source_);
            registry.begin(&light, frame);
        }
    }
    bool present(Image &backbuffer, const ZoneLight *light);
    bool shows_owned_main() const {return !original_color && !camera_ && !reject_owned_frame;}
    class StereoViews *stereo = nullptr;
    CharacterEyeVisibility *eye_visibility = nullptr;
    bool sky_cards = true;
    int flare_consumer = 1; // 0 original mirrors, 1 GPU, 2 stable-camera native-alpha/CPU-glare oracle.
    int glow_consumer = 1; // 0 native mirrors, 1 GPU eye alpha, 2 debug native-color reference on private copies.
    int effect_billboards = -1; // Debug A/B of effect billboards in the eyes: -1 as configured, 0 plain re-projection, 1 ours.
    int effect_drawer = -1; // Debug A/B of effect meshes: -1 as configured, 0 game's drawer, 1 ours.
    uint32_t env_audit_entity = 0; // Debug: log the environment-pass state of this entity's body, game draw and ours, on pair frames
    int effect_generators = -1; // Debug-only fixed-eye comparison; flat always uses the original gate.
    int effect_depth = -1, effect_distortion = -1, effect_texcoords = -1, effect_batches = -1, effect_full_distortion = -1, effect_history = -1, effect_viewspace = -1;
    int invisible_body = -1;
    int effect_crossfade = -1;
    int name_pass = -1;
    float name_scale = -1, cursor_scale = -1;
    bool original_color = false; // Main-view A/B only; never changes scene ownership.
    bool owned_color_ready = false;
    uint32_t dump_geometry_id_=0; // Explicit inspection request; no per-frame export.
    bool capture_pair = false;
    bool game_only = false; // Show only what the game still draws itself; ours stays hidden, covered draws stay suppressed.
    bool reject_owned_frame = false; // Exercise original-path fallback after a failed main render.
    uint64_t suppressed_scenery_draws = 0;
    // Census of the game's own scenery-instance calls in the current frame (debug evidence only).
    struct OriginalInstance { uintptr_t placement = 0; const char *reason = "", *detail = ""; uint32_t passed = 0, suppressed = 0; bool parent = false, fixed = false; uintptr_t site = 0; };
    std::vector<OriginalInstance> original_instances;
    uint64_t original_frame = UINT64_MAX;
    size_t original_current = SIZE_MAX;
    unsigned original_depth = 0; // How many hooked scenery calls are running (draw dumps print it).
    // Last detached-camera frame: owned surfaces drawn, and scenery pieces in view that had to be shown as markers.
    unsigned detached_surfaces = 0, detached_uncovered = 0;
    std::string detached_uncovered_list;   // the first uncovered pieces in view: key, family, why not drawn by us
    OwnedActorRenderer *owned_actor_renderer = nullptr;
private:
    SceneryRenderer &scenery_color_;
    ActorScheduler inspection_actors_;
    Device *device_ = nullptr;
    Renderer *r_ = nullptr;
    bool enabled_ = false, camera_ = false, camera_ready_ = false, dump_ = false, reference_ = false;
    bool status_diagnostics_ = false;
    DirectX::XMFLOAT3 eye_{}, target_{}, last_anchor_{};
    bool follow_ = true, anchor_ready_ = false, inspect_ = false;
    unsigned filter_ = 0;
    uint64_t inspected_ = 0, inspected_generation_ = 0, presented_frame_ = UINT64_MAX;
    void command(const char *line);
    void status();
    DirectX::XMFLOAT4X4 reference_view_{}, reference_projection_{};
    D3DMATERIAL8 reference_material_{};
    DWORD diffuse_source_ = 0, ambient_source_ = 0;
    Image depth_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_;
    struct CachedMesh {
        std::weak_ptr<SceneGeometry> owner;
        Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
        D3D12_VERTEX_BUFFER_VIEW vb{};
        D3D12_INDEX_BUFFER_VIEW ib{};
        unsigned count = 0;
    };
    std::unordered_map<const SceneGeometry *, CachedMesh> meshes_;
    std::shared_ptr<SceneGeometry> marker_;
    std::wstring command_;
    bool pipeline(Image &backbuffer);
    bool commands();
    void draw(const std::shared_ptr<SceneGeometry> &mesh, const DirectX::XMFLOAT4X4 &matrix, const float *color);
    void text(const std::string &message, unsigned line, unsigned width, unsigned height);
};
}
