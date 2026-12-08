#pragma once
#include "native.hpp"
#include "../scene/protocol.hpp"
#include <array>
#include <cstdint>
#include <wrl/client.h>

namespace xi12::native {
// The late native stage runs against this visual state once per game tick.
// CPU/gameplay state is restored before the original path resumes.
struct OwnedActorMaterials {
    uintptr_t actor = 0, model = 0;
    uint64_t attempted_tick = UINT64_MAX, tick = UINT64_MAX, publications = 0;
    std::array<scene::Light, 5> filtered{};
    uint32_t flags = 0, selection = 0, pulse = 0;
    float flash = 0;   // the target flash's strength (0 to 1) as of this publication

    std::array<uint8_t, 16> groups{};
    scene::Material material{};
    // Per material light: the key of the lamp it came from (0: not a lamp, or unknown). Filled only while the lamp
    // registry observes bodies (identity on request); never used to draw.
    std::array<uint32_t, 4> light_keys{};
    uint32_t ambient = 0;
    // Reflective (environment-mapped) gear: the game's environment map for this body and the stage-1 texture
    // transform it draws reflective passes with, as of this publication. Null for every other body.
    Microsoft::WRL::ComPtr<IDirect3DBaseTexture8> environment;
    D3DMATRIX environment_transform{};
    // The sky reflection (the game's second environment pass, on recipes whose authored word 10 is non-zero): the
    // actor's sky map (+0x868) as of this publication, and the matrix the game's body draw last computed for this
    // actor (captured at its model draw every frame; camera-independent, so every view uses it).
    Microsoft::WRL::ComPtr<IDirect3DBaseTexture8> sky;
    D3DMATRIX sky_transform{};
    bool sky_transform_ready = false;
#ifdef XI12_SCENE_DEBUG
    uint64_t native_checks = 0, native_failures = 0;
#endif
    bool begin(uintptr_t source_actor, uintptr_t source_model, uint64_t game_tick) {
        if (actor != source_actor || model != source_model) {
            // Keep the last publication for views that show the retained copy
            // until this source publishes; it is not current for the new source.
            actor = source_actor; model = source_model; attempted_tick = tick = UINT64_MAX;
            sky_transform_ready = false;
        }
        if (!actor || !model || attempted_tick == game_tick) return false;
        attempted_tick = game_tick;
        return true;
    }
    // The game released the source; the last publication stays for retained views only.
    void release() { actor = model = 0; attempted_tick = tick = UINT64_MAX; }
    bool current(uintptr_t source_actor, uintptr_t source_model, uint64_t game_tick) const {
        return publications && actor == source_actor && model == source_model && tick == game_tick;
    }
};
}
