#pragma once
#include <DirectXMath.h>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace xi12::native {
struct ClientText;
struct SceneViewLayout {
    uint32_t collision_owner = 0, selected_list = 0;
    uint32_t grid = 0, width = 0, height = 0, origin_x = 0, origin_z = 0, radius_mode = 0;
    uint32_t object_list = 0, object_min_y = 0, object_max_y = 0, object_subarea = 0;
    uint32_t own_flag = 0, own_distance = 0, distance_scale = 0, general_distance = 0, camera_position = 0, placement_position = 0;
    uint32_t pool_data_field = 0, pool_list_count_field = 0;
};
// Discovers the producer and collision-grid operand relationships from the
// loaded instructions. It does not invoke the game's mutating probe.
const char *discover_scene_view_layout(ClientText text, SceneViewLayout &out);
// Candidate owned collision snapshot. The producer must preserve cell and
// triangle order; the original query uses strict nearest-hit comparisons.
struct SceneViewTriangle {
    DirectX::XMFLOAT3 a{}, b{}, c{}, normal{};
};
struct SceneViewObject {
    DirectX::XMFLOAT4X4 world{}, inverse{};
    float min_y = 0, max_y = 0;
    uint32_t subarea = 0;
    uint32_t list = 0; // 0 means no list
    uintptr_t source = 0;
};
struct SceneViewCollision { uint32_t object = 0, geometry = 0; };
struct SceneViewCellEntry { uint32_t collision = 0; bool no_list = false; };
struct SceneViewList {
    // One byte per placement, prepared once with the zone snapshot.
    std::vector<uint8_t> members;
    uintptr_t source = 0;
};
// A face of the zone's water, in the world (+y is down): a collision face of surface type 9 (bit 15 of a triangle's
// four words, as one number) with its object's water level (the object's flags word, bits 6 to 25, signed, in 256ths
// of a unit). The game wades and splashes by them; XIris draws its water by them (water_map.hpp).
struct SceneViewWater { DirectX::XMFLOAT3 a{}, b{}, c{}; float level = 0; };
inline float scene_view_water_level(uint32_t flags) { return float(int32_t(flags << 6) >> 12) / 256.f; }
struct SceneViewGrid {
    int width = 0, height = 0, radius = 1;
    float origin_x = 0, origin_z = 0;
    uint32_t excluded_subarea = 0;
    // Cell c (row by row, width x height) holds entries[cell_start[c]] up to entries[cell_start[c + 1]].
    std::vector<uint32_t> cell_start;
    std::vector<SceneViewCellEntry> entries;
    std::vector<SceneViewObject> objects;
    std::vector<std::vector<SceneViewTriangle>> geometries;
    std::vector<SceneViewCollision> collisions;
    // List IDs are one-based, so zero retains the native no-list meaning.
    std::vector<SceneViewList> lists;
    // The zone's water faces (empty where the object record is not laid out as the zone file's: water_known).
    std::vector<SceneViewWater> water;
    bool water_known = false;
    uintptr_t source = 0;
};
struct SceneViewResult { bool hit = false; uint32_t list = 0; };

// Candidate follows the saved-client probe; loaded-client qualification is pending.
bool scene_view_contains(const SceneViewTriangle &triangle, const DirectX::XMFLOAT3 &point);
SceneViewResult scene_view_query(const SceneViewGrid &grid, const DirectX::XMFLOAT3 &eye);
// Copies the loaded, relocated grid and lists; returns false without publishing
// a partial snapshot if the native memory or pool relationship is unresolved (`why`: which, for the log).
bool scene_view_snapshot(uintptr_t owner, const SceneViewLayout &layout, uintptr_t pool, uint32_t count, uint32_t stride, SceneViewGrid &out,
    const char **why=nullptr);
bool scene_view_refresh(uintptr_t owner, const SceneViewLayout &layout, SceneViewGrid &grid, const char **reason=nullptr);
bool scene_view_native_members(uintptr_t list, uintptr_t pool, uint32_t count, uint32_t stride, std::vector<uint8_t> &out);
bool scene_view_admits(const SceneViewGrid &grid, uint32_t list, uint32_t placement,
    bool own_distance, float distance_squared, float scale, float general_squared,
    const DirectX::XMFLOAT3 &eye, const DirectX::XMFLOAT3 &origin);
}
