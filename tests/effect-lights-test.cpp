// Light from the game's effects, offline (src/native/effect_light_list.hpp): a spell's pieces become one light, two
// characters' weapon glows side by side stay two, and past the most the lights nearest the camera are kept.
#include "effect_light_list.hpp"
#include <cmath>
#include <cstdio>

using xi12::native::EffectLight;
using xi12::native::effect_light_add;
int main() {
    unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL %d: %s\n", __LINE__, #x); return 1; } } while (0)
    const float eye[3]{0, 0, 0}, white[3]{1, 1, 1}, gold[3]{1, 0.8f, 0.3f}, teal[3]{0.2f, 0.8f, 0.9f};
    // A spell's pieces within 1.5 units: one light, at their weighted middle.
    {
        std::vector<EffectLight> l;
        const float a[3]{10, 0, 0}, b[3]{11, 0, 0}, away[3]{20, 0, 0};
        effect_light_add(l, a, white, 1, 4, 0, eye, 64);
        effect_light_add(l, b, white, 3, 4, 0, eye, 64);
        CHECK(l.size() == 1 && std::fabs(l[0].at[0] - 10.75f) < 1e-5f && l[0].weight == 4);
        effect_light_add(l, away, white, 1, 4, 0, eye, 64);
        CHECK(l.size() == 2);
    }
    // Two characters' glows 0.5 units apart stay two lights, each its own colour; a glow's own pieces join it wherever they
    // are; a spell beside a glow stays apart from it.
    {
        std::vector<EffectLight> l;
        const float one[3]{5, 0, 0}, two[3]{5.5f, 0, 0}, one_far[3]{7, 0, 0};
        effect_light_add(l, one, gold, 1, 100, 0x1000, eye, 64);
        effect_light_add(l, two, teal, 1, 100, 0x2000, eye, 64);
        CHECK(l.size() == 2 && l[0].colour[2] == gold[2] && l[1].colour[2] == teal[2]);
        effect_light_add(l, one_far, gold, 1, 100, 0x1000, eye, 64);
        CHECK(l.size() == 2 && l[0].weight == 2 && std::fabs(l[0].at[0] - 6) < 1e-5f);
        effect_light_add(l, one, white, 1, 4, 0, eye, 64);
        CHECK(l.size() == 3 && l[2].source == 0);
    }
    // Full: a nearer light takes the farthest one's place; a farther one is left out.
    {
        std::vector<EffectLight> l;
        for (int i = 0; i < 4; ++i) {
            const float at[3]{float(10 + 10 * i), 0, 0};
            effect_light_add(l, at, white, 1, 4, 0, eye, 4);
        }
        const float near_at[3]{2, 0, 0}, beyond[3]{90, 0, 0};
        effect_light_add(l, beyond, white, 1, 4, 0, eye, 4);
        CHECK(l.size() == 4 && l[3].at[0] == 40);
        effect_light_add(l, near_at, white, 1, 4, 0, eye, 4);
        CHECK(l.size() == 4 && l[3].at[0] == 2);
        bool kept = false;
        for (const auto &x : l) kept = kept || x.at[0] == 10;
        CHECK(kept);
    }
    std::printf("effect lights: %u checks passed\n", checks);
    return 0;
}
