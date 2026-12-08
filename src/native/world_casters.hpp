#pragma once

#include "client_discovery.hpp"
#include "native.hpp"
#include <DirectXMath.h>
#include <array>

namespace xi12::native {

struct CasterBounds {
    DirectX::XMFLOAT3 min{}, max{};
};

struct WorldCasterPool {
    uintptr_t placements = 0;
    uint32_t count = 0;
    bool operator==(const WorldCasterPool &other) const {
        return placements == other.placements && count == other.count;
    }
};

// The game's two scenery pools as its renderer holds them now (where the pieces' placements start, and how many).
using WorldCasterPools = std::array<WorldCasterPool, 2>;
WorldCasterPools world_caster_pools(uintptr_t renderer, const WorldCasterLayout &layout);

} // namespace xi12::native
