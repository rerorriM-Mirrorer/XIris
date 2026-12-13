#include "vr_camera.hpp"
#include "vr_camera_math.hpp"
#include "client_discovery.hpp"
#include "game.hpp"
#include "guarded_read.hpp"
#include "xi.hpp"
#include <DirectXMath.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace xi12::native {
using namespace DirectX;
VrCamera *VrCamera::live_ = nullptr;
namespace {
XMMATRIX load(const D3DMATRIX &m) { XMFLOAT4X4 f; memcpy(&f, &m, sizeof f); return XMLoadFloat4x4(&f); }
void store(D3DMATRIX &m, FXMMATRIX v) { XMFLOAT4X4 f; XMStoreFloat4x4(&f, v); memcpy(&m, &f, sizeof m); }
XMMATRIX pose(const vr::Pose &p, float scale) {
    return XMMatrixRotationQuaternion(XMVectorSet(p.x, p.y, p.z, p.w)) * XMMatrixTranslation(p.px * scale, p.py * scale, p.pz * scale);
}
bool redirect(uintptr_t site, uintptr_t target) {
    const uint32_t relative = static_cast<uint32_t>(target - site - 5);
    return game::write_code(site + 1, &relative, sizeof relative);
}
}
bool VrCamera::resolve(uintptr_t base) {
    const auto text = ClientText::loaded(base);
    // Camera_ApplyViewProjection: clear rebuild flag, obtain controller, build
    // view, then hand that exact view to SetTransform(VIEW) and the game copy.
    const auto call = text.find("C6 80 ?? ?? ?? ?? 00 E8 ?? ?? ?? ?? 8B C8 E8 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? 8B F0 56 6A 02 E8 ?? ?? ?? ?? 83 EC 40 B9 10 00 00 00 8B FC F3 A5 E8");
    const auto get_controller = text.branch(call + 7);
    const auto build_view = text.branch(call + 14);
    const auto projection_call = call + 81;
    const auto get_projection = text.branch(projection_call);
    const bool valid = call && text.matches(get_controller, "A1 ?? ?? ?? ?? 8B 40 ?? C3") &&
        text.matches(build_view, "56 8B F1 E8 ?? ?? ?? ?? 8D 46 ?? 8D 4E ?? 50 51 E8") &&
        text.matches(call + 55, "A1 ?? ?? ?? ?? 85 C0 74 0C 8B 88 ?? ?? ?? ?? 89 88 ?? ?? ?? ?? E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? 50 6A 03 E8") &&
        text.matches(get_projection, "A1 ?? ?? ?? ?? 05 ?? ?? ?? ?? C3") &&
        text.data_operand(get_controller + 1) && text.data_operand(get_controller + 1) == text.data_operand(get_projection + 1) &&
        text.data_operand(get_projection + 1) == text.data_operand(call + 56) &&
        text.matches(call - 15, "8A 88 ?? ?? ?? ?? 84 C9 74 ?? E8 ?? ?? ?? ??") &&
        word(call - 13) == word(call + 2) && text.branch(call - 5) == get_controller &&
        text.branch(call + 30) == text.branch(call + 95) &&
        text.matches(build_view + 0x28, "89 4E 78 8D 46 04 5E C3");
    if (!valid) { log("native: VR camera contract unresolved; retaining game camera"); return false; }
    // The zoom: each frame the game copies its wanted focal length (call + 66) into the one its projection is built from
    // (call + 72). Page Down lowers it to the widest view (discover_widest_focal), which is no zoom in the eyes; Page Up
    // raises it to 900, both keys glide it to 350, and the game keeps it in its settings. Not found: no zoom in the eyes.
    // The eyes move toward the point the camera looks at, the middle of the flat picture: the view builder copies the
    // camera's place and that point (its two copies, by one function) after building the view from them.
    const auto applied = word(call + 72);
    if (text.matches(build_view + 0x15, "8D 56 ?? 8D 46 ?? 52 50 E8") && text.branch(build_view + 0x10) == text.branch(build_view + 0x1d) &&
        (widest_focal_ = discover_widest_focal(text, text.data_operand(get_controller + 1), applied)) > 0) {
        focal_offset_ = applied; eye_at_ = rd<uint8_t>(build_view + 10); target_at_ = rd<uint8_t>(build_view + 0x17);
    }
    sites_[0] = call + 14; sites_[1] = projection_call;
    originals_[0] = build_view; originals_[1] = get_projection;
    force_offset_ = word(call + 2);
    camera_ = reinterpret_cast<uintptr_t *>(text.data_operand(get_controller + 1));
    controller_ = reinterpret_cast<Controller>(get_controller);
    view_ = reinterpret_cast<BuildView>(build_view);
    projection_ = reinterpret_cast<Projection>(get_projection);
    return true;
}
bool VrCamera::init() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"));
    if (!resolve(base)) return false;
    level_ = cfg_int("native.vr_level", 0) != 0;
    follow_ = cfg_int("native.vr_follow", 0) != 0;
    live_ = this;
    if (!redirect(sites_[0], reinterpret_cast<uintptr_t>(&view_hook)) || !redirect(sites_[1], reinterpret_cast<uintptr_t>(&projection_hook))) {
        redirect(sites_[0], originals_[0]); redirect(sites_[1], originals_[1]);
        sites_[0] = sites_[1] = 0; live_ = nullptr; return false;
    }
    log("native: VR camera view/get-projection calls resolved at +0x%X/+0x%X, force field +0x%X", unsigned(sites_[0] - base), unsigned(sites_[1] - base), force_offset_);
    if (focal_offset_) log("native: VR zoom: the game's focal length at +0x%X, widest %.0f (Page Up/Page Down move the eyes)", focal_offset_, widest_focal_);
    else log("native: VR zoom: the game's widest focal length not found; Page Up/Page Down do not move the eyes");
    return true;
}
float VrCamera::zoom() const {
    if (!focal_offset_ || !camera_ || !*camera_) return 1.f;
    const float focal = rd<float>(*camera_ + focal_offset_);
    return std::isfinite(focal) && focal > 0 ? focal / widest_focal_ : 1.f;
}
VrCamera::~VrCamera() { shutdown(); }
void VrCamera::shutdown() {
    frame(nullptr);
    if (sites_[0]) {
        redirect(sites_[0], originals_[0]); redirect(sites_[1], originals_[1]);
        sites_[0] = sites_[1] = 0;
        live_ = nullptr;
        log("native: VR camera restored original view/projection calls");
    }
}
void VrCamera::frame(const vr::HostState *host) {
    if (followed_) ++frames_followed_;
    const bool was_enabled = enabled_;
    enabled_ = sites_[0] && follow_ && host && host->enabled;
    followed_ = false;
    if (enabled_) host_ = *host;
    // The controller may be replaced at a zone/cutscene boundary. Resolve its
    // current object through the game's getter, not a retained actor pointer.
    if (sites_[0] && (enabled_ || was_enabled) && *camera_) {
        if (const auto controller = controller_()) *reinterpret_cast<uint8_t *>(controller + force_offset_) = 1;
    }
}
void VrCamera::log_stats() const {
    if (sites_[0]) log("native: VR camera enabled=%u followed_frames=%llu view_calls=%llu projection_calls=%llu",
        enabled_, frames_followed_, view_calls_, projection_calls_);
}
D3DMATRIX *__fastcall VrCamera::view_hook(uintptr_t controller, void *) {
    auto *matrix = live_->view_(controller);
    live_->view_valid_ = true;
    if (live_->target_at_) {
        const auto eye = rd<XMFLOAT3>(controller + live_->eye_at_), target = rd<XMFLOAT3>(controller + live_->target_at_);
        live_->look_distance_ = XMVectorGetX(XMVector3Length(XMVectorSubtract(XMLoadFloat3(&target), XMLoadFloat3(&eye))));
    }
    if (live_->enabled_) live_->build_view(controller, *matrix);
    else live_->base_view_ = live_->reference_view_ = *matrix;
    return matrix;
}
D3DMATRIX *__cdecl VrCamera::projection_hook() {
    auto *matrix = live_->projection_();
    live_->projection_valid_ = true;
    if (live_->enabled_ && live_->followed_) live_->build_projection(*matrix);
    else live_->flat_projection_ = live_->reference_projection_ = *matrix;
    return matrix;
}
void VrCamera::build_view(uintptr_t controller, D3DMATRIX &view) {
    ++view_calls_;
    base_view_ = view;
    const auto &left = host_.eyes[0].pose, &right = host_.eyes[1].pose;
    auto ql = XMVectorSet(left.x, left.y, left.z, left.w), qr = XMVectorSet(right.x, right.y, right.z, right.w);
    if (XMVectorGetX(XMVector4Dot(ql, qr)) < 0) qr = XMVectorNegate(qr);
    auto rotation = XMMatrixRotationQuaternion(XMQuaternionNormalize(XMVectorAdd(ql, qr)));
    // Keep the reference view free of head roll so game-created billboards stay
    // level; the eye transforms still include the full tracked roll.
    const auto forward = XMVectorNegate(rotation.r[2]);
    auto side = XMVector3Cross(forward, XMVectorSet(0, 1, 0, 0));
    if (XMVectorGetX(XMVector3LengthSq(side)) > .0025f) {
        side = XMVector3Normalize(side);
        rotation = XMMATRIX(side, XMVector3Cross(side, forward), XMVectorNegate(forward), XMVectorSet(0, 0, 0, 1));
    }
    const float scale = host_.units_per_metre * .5f;
    auto center = rotation * XMMatrixTranslation((left.px + right.px) * scale, (left.py + right.py) * scale, (left.pz + right.pz) * scale);
    store(room_from_view_, center);
    const auto level = vr_level_from_camera(view._22, view._23, level_);
    store(view, load(base_view_) * level * XMMatrixInverse(nullptr, center));
    reference_view_ = view;
    *reinterpret_cast<uint8_t *>(controller + force_offset_) = 1;
    followed_ = true;
}
void VrCamera::build_projection(D3DMATRIX &projection) {
    ++projection_calls_;
    flat_projection_ = projection;
    const auto reference_from_room = XMMatrixInverse(nullptr, load(room_from_view_));
    const float near_z = host_.near_z * host_.units_per_metre;
    float horizontal = 0, vertical = 0, closest = near_z;
    for (const auto &eye : host_.eyes) {
        const auto eye_to_reference = pose(eye.pose, host_.units_per_metre) * reference_from_room;
        for (float x : {std::tan(eye.fov.left), std::tan(eye.fov.right)})
            for (float y : {std::tan(eye.fov.down), std::tan(eye.fov.up)}) {
                for (bool at_near : {true, false}) {
                    const auto ray = XMVectorSet(x, y, -1, 0);
                    const auto p = at_near ? XMVector3TransformCoord(XMVectorScale(ray, near_z), eye_to_reference) : XMVector3TransformNormal(ray, eye_to_reference);
                    const float z = -XMVectorGetZ(p);
                    if (z <= 0) continue;
                    horizontal = (std::max)(horizontal, std::abs(XMVectorGetX(p)) / z);
                    vertical = (std::max)(vertical, std::abs(XMVectorGetY(p)) / z);
                    if (at_near) closest = (std::min)(closest, z);
                }
            }
    }
    // A symmetric reference frustum contains both asymmetric eye frusta from
    // their near planes out. The actual eye projections remain unchanged.
    projection._11 = (std::min)(projection._11, 1.f / horizontal);
    projection._22 = (std::min)(projection._22, 1.f / vertical);
    projection._31 = projection._32 = 0;
    const float slope = projection._33 / projection._34;
    const float far_z = slope > 1 ? -projection._43 / (std::abs(projection._34) * (slope - 1)) : 0;
    const float near_reference = closest * .99f;
    const float depth = far_z > near_reference ? far_z / (far_z - near_reference) : 1;
    projection._33 = projection._34 * depth;
    projection._43 = -std::abs(projection._34) * near_reference * depth;
    reference_projection_ = projection;
}
bool VrCamera::room_from_view(D3DMATRIX &out) const {
    if (!followed_) return false;
    out = room_from_view_; return true;
}
}
