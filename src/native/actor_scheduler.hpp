#pragma once
#include "game.hpp"
#include "scene_registry.hpp"

namespace xi12::native {
// Observe native game/update boundaries; advance copied visual clocks only.
// Native motion/event callbacks, movement and CPU publications remain untouched.
class ActorScheduler {
public:
    void init(SceneRegistry &registry, bool schedule);
    void shutdown();
    void finish_init();
private:
    game::Detour update_, reset_, scene_, ready_, retire_;
    SceneActorClock clock_{};
    uintptr_t retire_entry_ = 0;
    SceneRegistry *registry_ = nullptr;
    static ActorScheduler *active_;
    static uintptr_t update_original_, reset_original_, scene_original_, ready_original_, retire_original_;
    static void __fastcall retire(uintptr_t actor, void *);
    static uint32_t __fastcall ready(uintptr_t actor, void *);
    static uint32_t __fastcall scene(uintptr_t state, void *);
    static uint32_t __fastcall update(uintptr_t actor, void *);
    static void __fastcall reset(uintptr_t entity, void *, uint32_t kind);
};
}
