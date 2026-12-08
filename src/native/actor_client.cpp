#include "actor_handoff.hpp"
#include "scene_registry.hpp"
#include "client_discovery.hpp"
#include "game.hpp"
#include "xi.hpp"
#include <array>

namespace xi12::native {

namespace {
using Model = void(__thiscall *)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
    uint32_t, uint32_t, uint32_t);
using Destructor = void(__thiscall *)(uint32_t);
using ModelHook = void(__fastcall *)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
    uint32_t, uint32_t, uint32_t, uint32_t);

ActorHooks hooks;
bool installed;
Model stock_model;
ModelHook model_hook;
Destructor stock_destructor;

void __fastcall model(uint32_t self, uint32_t, uint32_t actor, uint32_t body,
    uint32_t scale, uint32_t position, uint32_t angle, uint32_t look, uint32_t color) {
#ifdef XI12_SCENE_DEBUG
    if (scene_registry) scene_registry->model_visit(actor);
#endif
    // The draw's position and angle arguments are the actor's GetPos and GetDir (vtable +0x1BC and +0x1C0 at both
    // call sites): where the game puts this body now.
    struct BodyScope {
        BodyScope(uint32_t actor, uint32_t position, uint32_t angle, uint32_t body, uint32_t look, uint32_t color) {
            scene_actor_body_scope(actor_device(),actor,reinterpret_cast<const float *>(position),reinterpret_cast<const float *>(angle),body,look,color);
        }
        ~BodyScope() { scene_actor_body_scope(actor_device(),0); }
    } scope(actor, position, angle, body, look, color);
    if (scene_actor_replace_body(actor_device(),self,actor,body,look)) return;
    stock_model(self, actor, body, scale, position, angle, look, color);
    if (scene_registry) scene_registry->actor_native_pose(actor, self);
}

// Also observed at its entry by the scene scheduler (actor_scheduler.cpp) when scheduling is on; these call-site
// redirects stay because they are the registry's only lifetime signal when it is off or unavailable.
void __fastcall destroy(uint32_t actor, uint32_t) {
    if (scene_registry) scene_registry->resource_retired(actor);
    stock_destructor(actor);
}

struct Branch {
    uintptr_t site, target;
    uint8_t opcode;
    const void *hook;
};

std::array<Branch, 5> branches() {
    return {{
        {hooks.draw[0], hooks.model, 0xe8, reinterpret_cast<const void *>(model_hook)},
        {hooks.draw[1], hooks.model, 0xe8, reinterpret_cast<const void *>(model_hook)},
        // Destructor redirects kept: the only actor-lifetime signal when scheduling is off or unavailable.
        {hooks.destroy[0], hooks.destructor, 0xe8, reinterpret_cast<const void *>(&destroy)},
        {hooks.destroy[1], hooks.destructor, 0xe9, reinterpret_cast<const void *>(&destroy)},
        {hooks.destroy[2], hooks.destructor, 0xe9, reinterpret_cast<const void *>(&destroy)},
    }};
}

uint32_t relative(uintptr_t site, uintptr_t target) {
    return uint32_t(target - (site + 5));
}

bool branches_to(uintptr_t site, uint8_t opcode, uintptr_t target) {
    const auto *code = reinterpret_cast<const uint8_t *>(site);
    uint32_t displacement;
    std::memcpy(&displacement, code + 1, sizeof displacement);
    return *code == opcode && displacement == relative(site, target);
}

bool redirect(uintptr_t site, uintptr_t target) {
    const auto displacement = relative(site, target);
    return game::write_code(site + 1, &displacement, sizeof displacement);
}
}

bool install_actor_client() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"));
    if (sizeof(void *) != 4 || !base || installed)
        return false;
    const auto text = ClientText::loaded(base);
    if (const auto *reason = discover_actor_hooks(text, hooks)) {
        log("actor handoff discovery: %s unresolved", reason);
        return false;
    }

    stock_model = reinterpret_cast<Model>(hooks.model);
    model_hook = &model;
    stock_destructor = reinterpret_cast<Destructor>(hooks.destructor);
    installed = true;
    for (const auto &branch : branches()) {
        if (!redirect(branch.site, reinterpret_cast<uintptr_t>(branch.hook))) {
            remove_actor_client();
            return false;
        }
    }
    return true;
}

void remove_actor_client() {
    if (!installed)
        return;
    bool restored = true;
    for (const auto &branch : branches()) {
        const auto site = branch.site;
        if (branches_to(site, branch.opcode, reinterpret_cast<uintptr_t>(branch.hook)))
            restored &= redirect(site, branch.target);
    }
    if (restored)
        installed = false;
}
}
