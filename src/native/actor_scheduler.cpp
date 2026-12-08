#include "actor_scheduler.hpp"
#include "game.hpp"
#include "xi.hpp"
#include "actor_handoff.hpp"

namespace xi12::native {
ActorScheduler *ActorScheduler::active_ = nullptr;
uintptr_t ActorScheduler::update_original_ = 0, ActorScheduler::reset_original_ = 0, ActorScheduler::scene_original_ = 0, ActorScheduler::ready_original_ = 0, ActorScheduler::retire_original_ = 0;
namespace {
void jump(uint8_t *bytes, uintptr_t site, uintptr_t target) {
    bytes[0] = 0xe9; const auto displacement = uint32_t(target - site - 5);
    memcpy(bytes + 1, &displacement, 4);
}
}
bool ActorScheduler::Hook::install(uintptr_t entry, unsigned bytes, uintptr_t callback) {
    if (!entry || bytes < 5 || bytes > saved.size()) return false;
    const auto memory = uintptr_t(VirtualAlloc(nullptr, bytes + 5, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!memory) return false;
    memcpy(saved.data(), reinterpret_cast<const void *>(entry), bytes);
    memcpy(reinterpret_cast<void *>(memory), saved.data(), bytes);
    jump(reinterpret_cast<uint8_t *>(memory + bytes), memory + bytes, entry + bytes);
    DWORD old = 0;
    VirtualProtect(reinterpret_cast<void *>(memory), bytes + 5, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void *>(memory), bytes + 5);
    auto patch = saved; patch.fill(0x90); jump(patch.data(), entry, callback);
    if (!game::write_code(entry, patch.data(), bytes)) {
        VirtualFree(reinterpret_cast<void *>(memory), 0, MEM_RELEASE); return false;
    }
    site = entry; trampoline = memory; target = callback; size = bytes;
    return true;
}
void ActorScheduler::Hook::remove() {
    if (!site) return;
    auto patch = saved; patch.fill(0x90); jump(patch.data(), site, target);
    if (!memcmp(reinterpret_cast<const void *>(site), patch.data(), size) && game::write_code(site, saved.data(), size))
        VirtualFree(reinterpret_cast<void *>(trampoline), 0, MEM_RELEASE);
    else log("native: scene actor observer ownership changed; retained stock pass-through");
    site = 0;
}
void ActorScheduler::init(SceneRegistry &registry, bool schedule) {
    if (registry_ || active_) return;
    const auto text = ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
    if (const auto *reason = registry.init_actors(text)) {
        log("native: scene actor membership unavailable: %s", reason); return;
    }
    // Reset's validated 9-byte prologue has no relative instruction. This also
    // observes same-address/same-id resets that an appearance hash cannot see.
    if (!reset_.install(registry.entity_layout.reset, 9, uintptr_t(&reset))) return;
    reset_original_ = reset_.trampoline;
    registry_ = &registry; active_ = this; scene_registry = &registry;
    retire_entry_ = schedule ? discover_scene_actor_destructor(text) : 0;
    if (retire_entry_ && ActorHandoff::scene_pose_ready(text) &&
        ready_.install(discover_scene_actor_ready(text), 7, uintptr_t(&ready))) {
        ready_original_ = ready_.trampoline;
    }
    if (ready_.site && update_.install(discover_scene_actor_update(text), 6, uintptr_t(&update))) {
        update_original_ = update_.trampoline;
        registry.schedule_actor_pose = true;
        if (discover_scene_actor_clock(text, clock_) && scene_.install(clock_.boundary, 6, uintptr_t(&scene))) {
            scene_original_ = scene_.trampoline;
            registry.actor_frame_steps = reinterpret_cast<float(__cdecl *)()>(clock_.delta);
        }
        else log("native: scene actorless visual clock unavailable; resident scheduling only");
    }
    log("native: scene actor scheduling=%u actorless_clock=%u (no CPU publication or body suppression)", registry.schedule_actor_pose, scene_.site != 0);
}
void ActorScheduler::finish_init() {
    if (!registry_ || !registry_->schedule_actor_pose) return;
    // Let the legacy handoff discover its original destructor/call sites first.
    // Both observers can then forward to the same native destructor safely.
    if (retire_.install(retire_entry_, 10, uintptr_t(&retire))) {
        retire_original_ = retire_.trampoline;
        log("native: scene actor lifetime observer enabled independently of handoff");
        actor_view_fade_init(*registry_);
    } else {
        scene_.remove(); update_.remove(); ready_.remove();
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
    scene_.remove(); update_.remove(); ready_.remove(); retire_.remove(); reset_.remove(); active_ = nullptr;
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
