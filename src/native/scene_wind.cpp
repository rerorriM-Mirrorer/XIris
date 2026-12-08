#include "scene_wind.hpp"
#include "game.hpp"
#include "pipeline.hpp"
#include "xi.hpp"
#include <algorithm>
#include <cstring>

namespace xi12::native {
namespace {
template <class T> T member(uintptr_t object, uint32_t offset) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void *>(object + offset), sizeof value);
    return value;
}
using WindUpdate = void(__thiscall *)(uintptr_t, uintptr_t);
struct WindState { uint32_t timer, phase, curve; };
static_assert(sizeof(WindState) == 12);
}

SceneWind *SceneWind::active_ = nullptr;
uintptr_t SceneWind::stock_wind_ = 0;
uintptr_t SceneWind::stock_wind_seed_ = 0;
thread_local int SceneWind::seed_override_ = -1;

bool SceneWind::start(Renderer &renderer, const WorldCasterLayout &layout) {
    if (active_ && active_ != this) return false;
    if (!active_) {
        renderer_ = &renderer; layout_ = layout;
        const auto text = ClientText::loaded(reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll")));
        if (!discover_wind_caster_layout(text, layout_.cutout, wind_)) {
            log("native: scene wind unavailable (unverified wind placement update)");
            return false;
        }
        stock_wind_ = wind_.update;
        active_ = this;
        for (const auto call : wind_.calls) {
            const uint32_t relative = uint32_t(reinterpret_cast<uintptr_t>(&wind_at_draw) - call - 5);
            if (!game::write_code(call + 1, &relative, sizeof relative)) {
                stop();
                log("native: scene wind unavailable (draw hook)");
                return false;
            }
        }
    }
    if (!initialize_) {
        stock_wind_seed_ = wind_.seed;
        const uint32_t relative = uint32_t(reinterpret_cast<uintptr_t>(&wind_seed) - wind_.seed_call - 5);
        initialize_ = wind_.seed && game::write_code(wind_.seed_call + 1, &relative, sizeof relative);
        if (!initialize_)
            log("native: scene wind initialization of undrawn pieces unavailable (seed hook)");
    }
    grouping_ = initialize_; // the wind group (the fix behind the former switch native.scene_wind_group)
    log("native: scene wind enabled for %s pieces (ordinary scene)", initialize_ ? "loaded" : "initialized");
    return true;
}

void SceneWind::stop() {
    if (active_ != this)
        return;
    for (const auto call : wind_.calls) {
        const uint32_t hooked = uint32_t(reinterpret_cast<uintptr_t>(&wind_at_draw) - call - 5);
        if (member<uint32_t>(call, 1) != hooked)
            continue;
        const uint32_t relative = uint32_t(wind_.update - call - 5);
        game::write_code(call + 1, &relative, sizeof relative);
    }
    if (initialize_) {
        const uint32_t hooked = uint32_t(reinterpret_cast<uintptr_t>(&wind_seed) - wind_.seed_call - 5);
        if (member<uint32_t>(wind_.seed_call, 1) == hooked) {
            const uint32_t relative = uint32_t(wind_.seed - wind_.seed_call - 5);
            game::write_code(wind_.seed_call + 1, &relative, sizeof relative);
        }
    }
    log_stats();
    active_ = nullptr;
}

int __cdecl SceneWind::wind_seed() {
    return seed_override_ >= 0 ? seed_override_ : reinterpret_cast<int(__cdecl *)()>(stock_wind_seed_)();
}

void __fastcall SceneWind::wind_at_draw(uintptr_t renderer, void *, uintptr_t placement) {
    auto *s = active_;
    if (s && s->frame_ == s->renderer_->frame && renderer == s->renderer_object_ &&
        std::binary_search(s->prepared_.begin(), s->prepared_.end(), placement)) {
        ++s->draw_skips_;
        return;
    }
    reinterpret_cast<WindUpdate>(stock_wind_)(renderer, placement);
}

void SceneWind::prepare_scene(const ZoneLight &light) {
    if (active_ != this || !light.player) return;
    const auto pools = world_caster_pools(light.renderer, layout_);
    if (!scene_listed_ || scene_pools_ != pools) {
        scene_listed_ = true; scene_pools_ = pools; scene_placements_.clear();
        prepared_.clear(); members_.clear(); groups_.clear(); frame_ = UINT64_MAX;
        for (const auto &pool : pools) for (unsigned i = 0; i < pool.count; ++i) {
            const auto p = pool.placements + uintptr_t(i) * layout_.placement_step;
            if (member<int16_t>(p, layout_.placement_alpha_mode) == 1) scene_placements_.push_back(p);
        }
    }
    prepare(light.renderer, scene_placements_);
}

void SceneWind::prepare(uintptr_t renderer, const std::vector<uintptr_t> &placements) {
    if (frame_ == renderer_->frame && renderer_object_ == renderer)
        return;   // once per frame, whoever asks first
    if (hold_ && !prepared_.empty() && frame_ + 1 == renderer_->frame && renderer_object_ == renderer) {
        frame_ = renderer_->frame;   // held (the true picture): the pieces stay prepared, none advances
        return;
    }
    const bool reuse = grouping_ && !groups_.empty() && frame_ + 1 == renderer_->frame && renderer_object_ == renderer;
    frame_ = renderer_->frame;
    renderer_object_ = renderer;
    if (reuse) {
        advance_groups(renderer);
    } else {
        prepared_.clear();
        groups_.clear();
        const auto update = reinterpret_cast<WindUpdate>(wind_.update);
        for (const auto placement : placements) {
            const bool initialized = member<uint16_t>(placement, wind_.initialized) != 0;
            if (member<uint8_t>(placement, layout_.placement_active) <= 1 || (!initialized && !initialize_))
                continue;
            const auto asset = member<uintptr_t>(placement, layout_.placement_lod);
            if (!asset || member<uint32_t>(asset, layout_.cutout.asset_kind) != 2 || !member<uint32_t>(asset, wind_.asset_wind))
                continue;
            if (!initialized) {
                // The added off-camera initializations never call rand().
                const auto world = member<D3DMATRIX>(placement, layout_.placement_world);
                seed_override_ = int(fnv1a(&world, sizeof world) & 0x7fff);
                update(renderer, placement);
                seed_override_ = -1;
                ++initialized_;
            } else {
                update(renderer, placement);
            }
            prepared_.push_back(placement);
        }
        std::sort(prepared_.begin(), prepared_.end());
        calls_ += prepared_.size();
        if (grouping_)
            build_groups();
    }
    ++frames_;
    updates_ += prepared_.size();
}

void SceneWind::build_groups() {
    members_ = prepared_;
    const auto key = [&](uintptr_t placement) {
        const auto state = member<WindState>(placement, wind_.state);
        return std::pair{state.timer, state.curve};
    };
    std::sort(members_.begin(), members_.end(), [&](auto a, auto b) { return key(a) < key(b); });
    for (size_t i = 0; i < members_.size(); ++i)
        if (!i || key(members_[i]) != key(members_[i - 1]))
            groups_.push_back(i);
    groups_.push_back(members_.size());
}

void SceneWind::advance_groups(uintptr_t renderer) {
    const auto update = reinterpret_cast<WindUpdate>(wind_.update);
    for (size_t group = 1; group < groups_.size(); ++group) {
        const auto first = groups_[group - 1];
        const auto leader = members_[first];
        update(renderer, leader);
        ++calls_;
        const auto state = member<WindState>(leader, wind_.state);
        for (auto i = first + 1; i < groups_[group]; ++i) {
            const auto placement = members_[i];
            std::memcpy(reinterpret_cast<void *>(placement + wind_.state), &state, sizeof state);
        }
    }
}

void SceneWind::log_stats() const {
    if (!wind_.update) return;
    log("native: scene wind frames=%llu updates=%llu draw_updates_skipped=%llu initialized=%llu stock_calls=%llu",
        frames_, updates_, draw_skips_, initialized_, calls_);
}

} // namespace xi12::native
