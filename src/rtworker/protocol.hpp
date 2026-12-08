#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <windows.h>

// Fixed-width shared ABI. One writer per interlocked field.
namespace xi12::rt {
constexpr uint32_t magic = 0x34545258, version = 25;   // 25: each shape's bounds (the shadow maps' culling)
enum : LONG { Starting = 0, Ready = 1, Failed = 2, Stopped = 3 };
enum : LONG { SlotFree = 0, SlotWriting = 1, SlotReady = 2, SlotReading = 3, SlotResult = 4, SlotHeld = 5 };
constexpr uint32_t asset_slots = 16, max_geometry = 64, no_texture = UINT32_MAX;
// mask_placements: M4's mask draws no more (its descriptor tables).
constexpr uint32_t frame_slots = 3, max_placements = 32768, mask_placements = 4096;
// One part of a shape, in the shape's shared buffer: 48-byte vertices (position, normal, colour at +24, uv at +28,
// tangent) and 32-bit indices; pose k's positions (12 bytes each) at pose_offset + k x vertex_count x 12 (pose_offset 0:
// the vertices' own positions in every pose). texture: the shape's texture it samples (no_texture: none, texel alpha
// 1), whose view texture_format and texture_mapping give. flags: bit 0 two-sided (drawn from both sides); bits 8 to 31
// the part's colour for bounce light, as the raster's texel on average over its texture (red in the top byte; a part
// drawn without a texture is black there, as the raster draws it).
struct Geometry {
    uint32_t vertex_offset, vertex_count, vertex_stride, index_offset, index_count;
    uint32_t flags;
    uint32_t texture_format, texture_mapping;
    uint32_t pose_offset, texture;
};
// An alpha-tested shape's buffer starts with one per geometry: what a ray needs of a candidate, without positions.
// texel_density: texels per unit of the shape (its model space, as its positions are sent) in pose 0, 0 without a
// texture; the ray scales it by the placement through its ray's object-space direction, so it holds no placement scale.
struct Record {
    uint32_t vertex_offset, index_offset, vertex_stride, texture;
    float texel_density;
    uint32_t reserved[3];
};
// pose: the model's pose in pose block 0; pose_count: its pose blocks (1 for a still model); the textures are named
// t0 .. t<texture_count - 1>. bounds: a sphere round every part in every pose sent (its model space: centre x, y, z,
// radius), which the helper's shadow maps use to skip a placement outside a map.
struct alignas(8) AssetSlot {
    volatile LONG state;
    uint32_t serial, geometry_count, pose, alpha_test;
    uint16_t pose_count, texture_count;
    uint64_t epoch, source, revision;
    float bounds[4];
    Geometry geometry[max_geometry];
};
// pose: which of its shape's pose blocks. fade: an alpha-tested placement's shadow strength, 0 to 255 (full); an opaque
// one's is not read. fill: the game's own ambient light on the piece (its area's flat fill), red in the low byte, 0 to 2 as
// 0 to 255; fill_light: its directional lights as one, the way toward it (world, octahedral, x in the low byte, y in the
// next, 0 to 255 for -1 to 1) and its colour (5:6:5 from bit 16, red lowest, 0 to 2): bounce light's sources where the
// game invents light (rt_assets.cpp game_fill; look_bounce.hlsl).
struct alignas(8) Placement {
    uint64_t identity, generation, asset_generation, pose_generation, material_generation;
    uint32_t asset_serial, flags;
    float world[16];
    uint32_t pose, fade, fill, fill_light;
};
struct View {
    float world_to_clip[16];
    uint32_t width, height, valid, reserved;
};
struct alignas(8) FrameSlot {
    volatile LONG state;
    uint32_t count, missing, overflow;
    uint64_t epoch, frame;
    uint32_t lamp_key;
    float lamp_position[3], lamp_range;
    int32_t probe_visibility;
    uint32_t force_opaque;
    uint32_t sampler[13];
    View views[3];
    Placement placements[max_placements];
    uint32_t mask_serial, mask_status;
    uint64_t mask_fence;
};
// A previous-frame visibility image may only be reused for unchanged geometry and lamp.
inline bool same_shadow_inputs(const FrameSlot &a, const FrameSlot &b) {
    return a.epoch == b.epoch && a.lamp_key == b.lamp_key && a.count == b.count && a.count <= max_placements &&
           !a.missing && !a.overflow && !b.missing && !b.overflow && a.lamp_range == b.lamp_range && a.force_opaque == b.force_opaque && std::memcmp(a.sampler,b.sampler,sizeof a.sampler)==0 &&
           std::memcmp(a.lamp_position, b.lamp_position, sizeof a.lamp_position) == 0 &&
           std::memcmp(a.placements, b.placements, size_t(a.count) * sizeof(Placement)) == 0;
}
struct alignas(8) Control {
    uint32_t magic_value, version_value, owner_pid, adapter_low;
    int32_t adapter_high;
    uint32_t worker_pid;
    volatile LONG state, heartbeat, stop;
    int32_t error;
    volatile LONG assets_built, asset_failures, debug_errors;
    uint32_t debug;
    volatile LONG opaque_built, alpha_built, geometries_built;
    alignas(8) volatile LONG64 scene_epoch;
    AssetSlot assets[asset_slots];
    volatile LONG tlas_built, tlas_incomplete, tlas_instances, tlas_failures, view_mask;
    alignas(8) volatile LONG64 tlas_frame;
    volatile LONG epoch_resets, active_assets, tlas_live, debug_active, retired_assets, retired_tlas;
    alignas(8) volatile LONG64 worker_epoch;
    uint32_t probe_enabled;
    float probe_point[3];
    volatile LONG probe_visibility, probe_failures;
    alignas(8) volatile LONG64 probe_frame;
    uint32_t mask_test_enabled;
    volatile LONG mask_status, mask_serial,mask_force_opaque;
    alignas(8) volatile LONG64 mask_frame;
    FrameSlot frames[frame_slots];
    volatile LONG snapshot_sequence;
    FrameSlot snapshot;
    uint64_t mask_gpu_frequency;
    volatile LONG mask_gpu_count;
    alignas(8) volatile LONG64 mask_gpu_ticks[1024];
    volatile LONG alpha_textures_opened,alpha_tlas_instances,superseded_assets;
    volatile LONG blas_gpu_count, tlas_gpu_count;
    alignas(8) volatile LONG64 blas_gpu_ticks[1024],tlas_gpu_ticks[1024];
};
static_assert(sizeof(Geometry) == 40 && offsetof(Geometry, pose_offset) == 32 && sizeof(Record) == 32 &&
              offsetof(Record, texel_density) == 16);
static_assert(offsetof(AssetSlot, pose_count) == 20 && offsetof(AssetSlot, texture_count) == 22 &&
              offsetof(AssetSlot, epoch) == 24 && offsetof(AssetSlot, bounds) == 48 && offsetof(AssetSlot, geometry) == 64 &&
              sizeof(AssetSlot) == 2624);
static_assert(sizeof(Placement) == 128 && offsetof(Placement, pose) == 112 && offsetof(Placement, fade) == 116 && offsetof(Placement, fill) == 120 &&
              offsetof(Placement, fill_light) == 124 &&
              sizeof(View) == 80 && offsetof(FrameSlot, placements) == 352);
static_assert(offsetof(Control, scene_epoch) == 72 && offsetof(Control, assets) == 80);
inline void asset_name(wchar_t (&name)[128], uint32_t owner, uint32_t serial, wchar_t kind) {
    swprintf_s(name, L"Local\\XI12-RT-A-%u-%u-%lc", owner, serial, kind);
}
inline void asset_texture_name(wchar_t (&name)[128], uint32_t owner, uint32_t serial, uint32_t texture) {
    swprintf_s(name, L"Local\\XI12-RT-A-%u-%u-t%u", owner, serial, texture);
}
inline void mask_name(wchar_t (&name)[128], uint32_t worker, uint32_t serial, uint32_t view) {
    swprintf_s(name, L"Local\\XI12-RT-M-%u-%u-%u", worker, serial, view);
}
inline void mask_fence_name(wchar_t (&name)[128], uint32_t worker) {
    swprintf_s(name, L"Local\\XI12-RT-M-%u-fence", worker);
}
} // namespace xi12::rt
