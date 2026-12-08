// Which casters go to the sun's helper (src/native/sun_casters.hpp), offline: every opaque caster kept, the nearest
// cut-outs in the room left, nothing reordered, the overflow counted.
#include "sun_casters.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <random>
using namespace xi12::native;
unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace {
struct Caster {
    float distance;
    bool cutout;
    uint32_t id;   // its place in the walk
};
// The kept ones are in their walk's order.
bool in_order(const std::vector<Caster> &v) {
    for (size_t i = 1; i < v.size(); ++i)
        if (v[i - 1].id >= v[i].id) return false;
    return true;
}
} // namespace

int main() {
    std::mt19937 random(20261117);
    std::vector<float> scratch;
    {   // A large case: 3 000 opaque and 5 000 cut-outs, at 4 096: every opaque kept, the 1 096 nearest cut-outs.
        std::vector<Caster> casters;
        std::vector<uint32_t> rank(5000);   // the cut-outs' distances 1..5000, shuffled, among the opaque ones
        for (uint32_t i = 0; i < rank.size(); ++i) rank[i] = i + 1;
        std::shuffle(rank.begin(), rank.end(), random);
        for (uint32_t i = 0, cut = 0; i < 8000; ++i) {
            const bool cutout = i % 8 >= 3;   // 3 of 8 opaque
            casters.push_back({cutout ? float(rank[cut++]) : float(random() % 10000), cutout, i});
        }
        CHECK(std::count_if(casters.begin(), casters.end(), [](const Caster &c) { return c.cutout; }) == 5000);
        const size_t left = keep_sun_casters(casters, 4096, scratch);
        CHECK(left == 3904 && casters.size() == 4096);
        size_t opaque = 0, cutouts = 0;
        float farthest = 0;
        for (const Caster &c : casters) {
            if (c.cutout) { ++cutouts; farthest = (std::max)(farthest, c.distance); }
            else ++opaque;
        }
        CHECK(opaque == 3000 && cutouts == 1096 && farthest == 1096);   // distinct distances 1..5000: exactly 1..1096
        CHECK(in_order(casters));
    }
    {   // Under the cap: every caster kept, nothing compared or moved (the scratch is not even touched).
        std::vector<Caster> casters;
        for (uint32_t i = 0; i < 4096; ++i) casters.push_back({float(random() % 1000), i % 3 == 0, i});
        const auto before = casters;
        scratch.assign(1, -1.f);
        CHECK(keep_sun_casters(casters, 4096, scratch) == 0 && casters.size() == 4096);
        CHECK(scratch.size() == 1 && scratch[0] == -1.f);
        bool same = true;
        for (size_t i = 0; i < casters.size(); ++i) same &= casters[i].id == before[i].id && casters[i].distance == before[i].distance;
        CHECK(same);
        std::vector<Caster> none;
        CHECK(keep_sun_casters(none, 4096, scratch) == 0 && none.empty());
    }
    {   // Ties at the boundary: exactly the room is kept, the first ones met at that distance.
        std::vector<Caster> casters;
        for (uint32_t i = 0; i < 10; ++i) casters.push_back({i < 2 ? 1.f : 5.f, true, i});   // two near, eight at 5
        casters.push_back({0.f, false, 10});
        CHECK(keep_sun_casters(casters, 6, scratch) == 5 && casters.size() == 6);
        CHECK(casters[0].id == 0 && casters[1].id == 1 && casters[2].id == 2 && casters[4].id == 4 && casters[5].id == 10);
    }
    {   // Only room for the opaque ones: no cut-out; more opaque than the cap (never seen): the nearest of them alone.
        std::vector<Caster> casters{{3, false, 0}, {1, true, 1}, {2, false, 2}};
        CHECK(keep_sun_casters(casters, 2, scratch) == 1 && casters.size() == 2 && !casters[0].cutout && !casters[1].cutout);
        casters = {{4, false, 0}, {1, true, 1}, {2, false, 2}, {9, false, 3}, {3, false, 4}};
        CHECK(keep_sun_casters(casters, 2, scratch) == 3 && casters.size() == 2 && casters[0].id == 2 && casters[1].id == 4);
        casters = {{4, false, 0}, {1, true, 1}};
        CHECK(keep_sun_casters(casters, 0, scratch) == 2 && casters.empty());
    }
    std::printf("sun casters: %u checks passed\n", checks);
    return 0;
}
