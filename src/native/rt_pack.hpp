#pragma once
// One model packed for the scene ring (protocol.hpp), apart from D3D12 so it can be tested offline
// (tests/rt-pack-test.cpp); RtAssets::send uploads what this packs.
#include "../rtworker/protocol.hpp"
#include "scenery_assets.hpp"
#include <vector>

namespace xi12::native {
// A surface's texture as the packer sees it: image null when the surface has none; format 0 when it has one that is not
// sent (no alpha transport; an opaque shape's unless path tracing's mirror ray reads textures). width x height: its level 0. colour: its texels' average (rt_texture_colour), for bounce
// light.
struct RtTexture {
    const void *image = nullptr;
    uint32_t width = 0, height = 0, format = 0, mapping = 0;
    uint32_t colour = 0x808080;
};
struct RtShape {
    std::vector<uint8_t> bytes;              // the shape's shared buffer
    std::vector<rt::Geometry> geometry;
    std::vector<uint32_t> texture_surface;   // per shape texture (t<k>): the surface whose image it copies
    float bounds[4]{};                       // rt::AssetSlot::bounds: a sphere round every part in every pose sent
};
// Every surface but blended and empty ones: its vertices and indices once, then the positions of poses [first_pose,
// first_pose + pose_count) (none for a still surface). An alpha-tested shape starts with one rt::Record per geometry,
// sends its textures (each image once) and leaves out bump surfaces without a texture (they never pass the cut-out
// rule); a plain one without a texture samples none (alpha 1). textures[i] is surfaces[i]'s. Null: packed; else why the
// model cannot be sent. `limit`: the largest buffer (offsets are 32-bit).
// Each part's flags carry its colour for bounce light (rt::Geometry): its texture's average, or black for a part the
// raster draws without one.
const char *pack_rt_shape(const std::vector<ScenerySurface> &surfaces, const RtTexture *textures, uint32_t first_pose,
                          uint32_t pose_count, bool alpha, RtShape &out, uint64_t limit = UINT32_MAX);
// A texture level's average colour as 0xRRGGBB. `cut_out`: each texel weighed by its alpha, so a cut-out's see-through
// texels do not count (none that counts: every texel alike); otherwise the alpha is not read: the game's solid
// surfaces often carry an unused, empty one (weighed by it, most of Lower Jeuno came out black).
// `format`: the game's (D3DFORMAT): 32-bit and 16-bit colour and DXT1 to DXT5; any other, or too few bytes for the size,
// is mid grey. At most about a thousand texels or blocks are read, evenly spread.
uint32_t rt_texture_colour(uint32_t format, const uint8_t *pixels, size_t bytes, uint32_t width, uint32_t height, bool cut_out);
// A texture's average colour (rt_texture_colour of its CPU copy's smallest level of at least 16 texels a side, or its
// last), kept on the texture until its pixels are written (Image::colour); `unknown` where that level has no CPU copy.
struct Image;
uint32_t texture_colour(Image &image, bool cut_out, uint32_t unknown);
} // namespace xi12::native
