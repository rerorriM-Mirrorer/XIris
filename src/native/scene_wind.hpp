#pragma once

#include "world_casters.hpp"
#include "zone_environment.hpp"
#include <vector>

namespace xi12::native {

// The ordinary scene's wind: the game's own sway update for swaying scenery pieces, run once per frame for every
// loaded piece so a view that the game camera does not look at (the eyes) sees the same sway.
// The game's per-draw update is skipped for a piece already advanced this frame; pieces that were never drawn get a
// seed from their placement instead of the game's random number. Owned by the device with the scene.
//
// Flat-rule note (accepted limit): the original advances a piece only when it draws it; here every loaded swaying
// piece advances every frame, so a tree that was off screen returns at another point of its sway than in the original.
class SceneWind {
public:
    // Installs the draw-site hook and the seed hook for pieces never drawn yet (once).
    bool start(Renderer &renderer, const WorldCasterLayout &layout);
    void stop();
    bool active() const { return active_ == this; }
    bool initializes() const { return initialize_; }
    // The ordinary scene, once per frame: every loaded swaying piece of the current zone.
    void prepare_scene(const ZoneLight &light);
    void log_stats() const;
    // The true picture adds frames up: while it is held, no piece's sway advances (each keeps the pose it has).
    void hold(bool on) { hold_ = on; }

private:
    void prepare(uintptr_t renderer, const std::vector<uintptr_t> &placements);
    void build_groups();
    void advance_groups(uintptr_t renderer);
    static void __fastcall wind_at_draw(uintptr_t renderer, void *, uintptr_t placement);
    static int __cdecl wind_seed();
    static SceneWind *active_;
    static uintptr_t stock_wind_, stock_wind_seed_;
    static thread_local int seed_override_;

    Renderer *renderer_ = nullptr;
    WorldCasterLayout layout_{};
    WindCasterLayout wind_{};
    std::vector<uintptr_t> prepared_, members_, scene_placements_;
    std::vector<size_t> groups_;
    WorldCasterPools scene_pools_{};
    bool scene_listed_ = false, initialize_ = false, grouping_ = false, hold_ = false;
    uintptr_t renderer_object_ = 0;
    uint64_t frame_ = UINT64_MAX;
    uint64_t frames_ = 0, updates_ = 0, draw_skips_ = 0, initialized_ = 0, calls_ = 0;
};

} // namespace xi12::native
