// This frame's light from the game's effects (effect_lights.inl), kept as a list: each counted draw joins a light or
// starts one. Apart from the game, so the rules are checked offline (tests/effect-lights-test.cpp).
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace xi12::native {

// `source`: 0 for a spell's (an action's) light; for a glow's, the game's script that runs it (one a character).
// `actors`: its script's caster and target (the first draw's), whose body nearest the light lets it through.
struct EffectLight { float at[3]{}, colour[3]{}, weight = 0; uint32_t kind = 0; uintptr_t source = 0; uintptr_t actors[2]{}; };

inline float effect_light_distance2(const EffectLight &l, const float eye[3]) {
    float d = 0;
    for (int i = 0; i < 3; ++i) d += (l.at[i] - eye[i]) * (l.at[i] - eye[i]);
    return d;
}

// One draw at `at`, its colour times `amount`. A spell's draw joins a spell's light within 1.5 units of it (one effect's
// pieces as one light, where they were drawn); a glow's joins only its own glow's light, wherever it is, so two
// characters side by side keep a light each, and a glow and a spell never become one. A new light past `most` takes the
// place of the light farthest from the eye when it is nearer than that one, else it is left out: what is near the
// camera keeps its light, whatever was drawn first.
inline void effect_light_add(std::vector<EffectLight> &lights, const float at[3], const float colour[3], float amount,
                             uint32_t kind, uintptr_t source, const float eye[3], size_t most, const uintptr_t *actors = nullptr) {
    for (auto &l : lights) {
        if (l.source != source) continue;
        const float dx = l.at[0] - at[0], dy = l.at[1] - at[1], dz = l.at[2] - at[2];
        if (!source && dx * dx + dy * dy + dz * dz > 1.5f * 1.5f) continue;
        const float w = l.weight + amount;
        for (int i = 0; i < 3; ++i) {
            l.at[i] = (l.at[i] * l.weight + at[i] * amount) / w;
            l.colour[i] += colour[i] * amount;
        }
        l.weight = w;
        return;
    }
    EffectLight added;
    for (int i = 0; i < 3; ++i) added.at[i] = at[i], added.colour[i] = colour[i] * amount;
    added.weight = amount, added.kind = kind, added.source = source;
    if (actors) added.actors[0] = actors[0], added.actors[1] = actors[1];
    if (lights.size() < most) { lights.push_back(added); return; }
    if (lights.empty()) return;
    size_t farthest = 0;
    for (size_t i = 1; i < lights.size(); ++i)
        if (effect_light_distance2(lights[i], eye) > effect_light_distance2(lights[farthest], eye)) farthest = i;
    if (effect_light_distance2(added, eye) < effect_light_distance2(lights[farthest], eye)) lights[farthest] = added;
}

}  // namespace xi12::native
