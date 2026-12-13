#include "actor_scheduler.hpp"
#include "game.hpp"
#include "xi.hpp"
#include "actor_handoff.hpp"

namespace xi12::native {
ActorScheduler *ActorScheduler::active_ = nullptr;
uintptr_t ActorScheduler::update_original_ = 0, ActorScheduler::reset_original_ = 0, ActorScheduler::scene_original_ = 0, ActorScheduler::ready_original_ = 0, ActorScheduler::retire_original_ = 0;
namespace {
// Unlike other detours, a trampoline is freed once the game's bytes are back: the scheduler is stopped from the device's
// own calls on the game thread, the thread that runs the hooked functions, so no call is inside one then.
void unhook(game::Detour &h) {
    if (!h.installed) return;
    if (game::remove(h)) VirtualFree(h.trampoline, 0, MEM_RELEASE);
    else log("native: scene actor observer ownership changed; retained stock pass-through");
}
}
void ActorScheduler::init(SceneRegistry &registry, bool schedule) {
    if (registry_ || active_) return;
    const auto text = ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
    if (const auto *reason = registry.init_actors(text)) {
        log("native: scene actor membership unavailable: %s", reason); return;
    }
    // Reset's validated 9-byte prologue has no relative instruction. This also
    // observes same-address/same-id resets that an appearance hash cannot see.
    if (!game::install(reset_, registry.entity_layout.reset, reinterpret_cast<void *>(&reset), 9)) return;
    reset_original_ = uintptr_t(reset_.trampoline);
    registry_ = &registry; active_ = this; scene_registry = &registry;
    retire_entry_ = schedule ? discover_scene_actor_destructor(text) : 0;
    if (retire_entry_ && ActorHandoff::scene_pose_ready(text) &&
        game::install(ready_, discover_scene_actor_ready(text), reinterpret_cast<void *>(&ready), 7)) {
        ready_original_ = uintptr_t(ready_.trampoline);
    }
    if (ready_.installed && game::install(update_, discover_scene_actor_update(text), reinterpret_cast<void *>(&update), 6)) {
        update_original_ = uintptr_t(update_.trampoline);
        registry.schedule_actor_pose = true;
        if (discover_scene_actor_clock(text, clock_) && game::install(scene_, clock_.boundary, reinterpret_cast<void *>(&scene), 6)) {
            scene_original_ = uintptr_t(scene_.trampoline);
            registry.actor_frame_steps = reinterpret_cast<float(__cdecl *)()>(clock_.delta);
        }
        else log("native: scene actorless visual clock unavailable; resident scheduling only");
    }
    log("native: scene actor scheduling=%u actorless_clock=%u (no CPU publication or body suppression)", registry.schedule_actor_pose, scene_.installed);
}
void ActorScheduler::finish_init() {
    if (!registry_ || !registry_->schedule_actor_pose) return;
    // Let the legacy handoff discover its original destructor/call sites first.
    // Both observers can then forward to the same native destructor safely.
    if (game::install(retire_, retire_entry_, reinterpret_cast<void *>(&retire), 10)) {
        retire_original_ = uintptr_t(retire_.trampoline);
        log("native: scene actor lifetime observer enabled independently of handoff");
        actor_view_fade_init(*registry_);
    } else {
        unhook(scene_); unhook(update_); unhook(ready_);
        registry_->schedule_actor_pose = false;
        log("native: scene actor scheduling unavailable (lifetime observer failed)");
    }
}
void ActorScheduler::shutdown() {
    if (!registry_) return;
    if (registry_->schedule_actor_pose) {
        log("native: scene actor scheduler stop native_updates=%llu successful_snapshots=%llu", registry_->actor_update_ticks, registry_->actor_pose_evaluations);
    }
    actor_view_fade_shutdown();
    unhook(scene_); unhook(update_); unhook(ready_); unhook(retire_); unhook(reset_); active_ = nullptr;
    registry_->schedule_actor_pose = false;
    if (scene_registry == registry_) scene_registry = nullptr;
    registry_ = nullptr;
}
uint32_t __fastcall ActorScheduler::scene(uintptr_t state, void *) {
    auto *self = active_;
    const bool admitted = self && self->registry_ && state == *reinterpret_cast<const uintptr_t *>(self->clock_.state);
    if (admitted) self->registry_->actor_scene_begin(reinterpret_cast<float(__cdecl *)()>(self->clock_.delta)());
    const auto result = reinterpret_cast<uint32_t(__thiscall *)(uintptr_t)>(scene_original_)(state);
    if (admitted) self->registry_->actor_scene_end();
    return result;
}
void __fastcall ActorScheduler::retire(uintptr_t actor, void *) {
    if (active_ && active_->registry_) active_->registry_->resource_retired(actor);
    reinterpret_cast<void(__thiscall *)(uintptr_t)>(retire_original_)(actor);
}
uint32_t __fastcall ActorScheduler::ready(uintptr_t actor, void *) {
    const auto result = reinterpret_cast<uint32_t(__thiscall *)(uintptr_t)>(ready_original_)(actor);
    if (active_ && active_->registry_)
        active_->registry_->actor_readiness(actor, (result & 255) != 0);
    return result;
}
uint32_t __fastcall ActorScheduler::update(uintptr_t actor, void *) {
    const auto result = reinterpret_cast<uint32_t(__thiscall *)(uintptr_t)>(update_original_)(actor);
    actor_view_fade_after_update(actor);
    if (active_ && active_->registry_ && active_->registry_->schedule_actor_pose)
        ActorHandoff::scene_pose_tick(*active_->registry_, uint32_t(actor));
    return result;
}
void __fastcall ActorScheduler::reset(uintptr_t entity, void *, uint32_t kind) {
    if (active_ && active_->registry_) active_->registry_->reset_entity(entity);
    reinterpret_cast<void(__thiscall *)(uintptr_t,uint32_t)>(reset_original_)(entity,kind);
}
}
