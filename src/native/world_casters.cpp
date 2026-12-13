#include "world_casters.hpp"
#include "guarded_read.hpp"

namespace xi12::native {

WorldCasterPools world_caster_pools(uintptr_t renderer, const WorldCasterLayout &layout) {
    WorldCasterPools result{};
    for (auto &pool : result) {
        const auto mode = rd<uint32_t>(renderer + layout.pool_mode);
        // Mode 3 can render with a different parent transform (reflections).
        if (mode && mode != 3) {
            pool.placements = rd<uintptr_t>(renderer + layout.pool_data);
            pool.count = rd<uint32_t>(renderer + layout.pool_count);
        }
        renderer += layout.pool_step;
    }
    return result;
}

} // namespace xi12::native
