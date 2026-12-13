#pragma once
#include <DirectXMath.h>
#include <cmath>

namespace xi12::native {
// Optional VR-C "level": cancel the orbit pitch, not the orbit translation.
// Default-off is essential: cancelling pitch makes an orbit look like a lift.
inline DirectX::XMMATRIX vr_level_from_camera(float up_y, float up_z, bool level) {
    const float sign = up_y < 0 ? -1.f : 1.f;
    return DirectX::XMMatrixRotationX(level ? std::atan2(-up_z * sign, std::abs(up_y)) : 0.f);
}
// Page Up/Page Down: the game zooms by narrowing its field of view (`zoom`: its focal length over its widest view's). The
// headset keeps its own field of view, so the eyes move instead, toward what lies `ahead` units in front of the camera,
// until it looks `zoom` times bigger, as on the flat screen. Zooming out stops at the game's camera: behind it may be a
// wall the game kept the camera off.
inline float vr_zoom_forward(float zoom, float ahead) {
    return zoom > 1.f && ahead > 0.f && std::isfinite(zoom * ahead) ? ahead * (1.f - 1.f / zoom) : 0.f;
}
}
