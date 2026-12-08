#include "world_casters.hpp"

namespace xi12::native {

namespace {
template <class T> T read(uintptr_t address) {
    T result;
    std::memcpy(&result, reinterpret_cast<const void *>(address), sizeof result);
    return result;
}
}

WorldCasterPools world_caster_pools(uintptr_t renderer, const WorldCasterLayout &layout) {
    WorldCasterPools result{};
    for (auto &pool : result) {
        const auto mode = read<uint32_t>(renderer + layout.pool_mode);
        // Mode 3 can render with a different parent transform (reflections).
        if (mode && mode != 3) {
            pool.placements = read<uintptr_t>(renderer + layout.pool_data);
            pool.count = read<uint32_t>(renderer + layout.pool_count);
        }
        renderer += layout.pool_step;
    }
    return result;
}

} // namespace xi12::native
