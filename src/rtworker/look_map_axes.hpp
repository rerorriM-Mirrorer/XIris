#pragma once
// The shadow maps' axes from the light (look_maps.cpp): across (the maps' x), up (y), `toward` the light (z), each of
// unit length. The game's sun and moon travel a circle through east and west (world +-x), whatever XIris tilts it by,
// so x x toward is that circle's own axis: as the light moves along its path the maps' columns stay where they are in
// the world and only the rows move, as fast as the light does. (Straight up as the guide turned the whole grid round
// the light, near noon on XIris's 15 degree tilt four times as fast as the light, and every shadow edge crawled.)
// Within about 8 degrees of east or west, where there is no sun to speak of, straight up is the guide instead.
#include <cmath>

namespace xi12::look {
inline void map_axes(const float toward[3], float across[3], float up[3]) {
    const bool low = std::fabs(toward[0]) >= 0.99f;
    const float guide[3] = {low ? 0.f : 1.f, low ? 1.f : 0.f, 0.f};
    across[0] = guide[1] * toward[2] - guide[2] * toward[1];
    across[1] = guide[2] * toward[0] - guide[0] * toward[2];
    across[2] = guide[0] * toward[1] - guide[1] * toward[0];
    const float length = std::sqrt(across[0] * across[0] + across[1] * across[1] + across[2] * across[2]);
    for (int i = 0; i < 3; ++i)
        across[i] /= length;
    up[0] = toward[1] * across[2] - toward[2] * across[1];
    up[1] = toward[2] * across[0] - toward[0] * across[2];
    up[2] = toward[0] * across[1] - toward[1] * across[0];
}
// The camera's place and the way it looks, in the world, from the view (row vectors, no scale: rotation rows, then the
// translation) and the projection: the view's +z with a left-handed projection (P._34 = 1), -z with FFXI's right-handed
// one (P._34 = -1). The maps are placed ahead of it.
inline void map_camera(const float view[16], const float projection[16], float eye[3], float ahead[3]) {
    const float facing = projection[11] < 0.f ? -1.f : 1.f;
    for (int i = 0; i < 3; ++i) {
        const float *row = view + i * 4;
        eye[i] = -(view[12] * row[0] + view[13] * row[1] + view[14] * row[2]);
        ahead[i] = facing * row[2];
    }
}
// A perspective projection's near and far distances (row vectors), for the upscaler and the frame makers: left-handed
// (P._34 = 1) or FFXI's right-handed one (P._34 = -1), where P._33 is below -1 and the left-handed formulas alone gave
// a near below zero. False, and nothing written: not a perspective projection.
inline bool projection_range(const float p[16], float &near_plane, float &far_plane) {
    const float a = p[11] * p[10];   // far / (far - near), either hand
    if ((p[11] != 1.f && p[11] != -1.f) || !(a > 1.f) || !(p[14] < 0.f))
        return false;
    near_plane = -p[14] / a;
    far_plane = p[14] / (1.f - a);
    return true;
}
}
