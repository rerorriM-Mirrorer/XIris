#include "vr_labels.hpp"
#include "client_discovery.hpp"
#include "game.hpp"
#include "xi.hpp"
#include <DirectXMath.h>
#include <algorithm>
#include <cmath>

namespace xi12::native {
using namespace DirectX;
VrLabels *VrLabels::live_ = nullptr;
namespace {
XMMATRIX label_load(const D3DMATRIX &m) { XMFLOAT4X4 f; memcpy(&f, &m, 64); return XMLoadFloat4x4(&f); }
void label_store(D3DMATRIX &m, FXMMATRIX v) { XMFLOAT4X4 f; XMStoreFloat4x4(&f, v); memcpy(&m, &f, 64); }
bool label_redirect(uintptr_t site, uintptr_t target) {
    const uint32_t relative = static_cast<uint32_t>(target - site - 5);
    return game::write_code(site + 1, &relative, sizeof relative);
}
}
// The one data slot that holds `target` (a dispatch or method table's entry), 0 for none or several.
static uintptr_t data_slot(const ClientText &code, uintptr_t target) {
    uintptr_t slot = 0;
    for (auto p = code.rdata_start; p + 4 <= code.rdata_start + code.rdata_size; p += 4)
        if (*reinterpret_cast<const uintptr_t *>(p) == target) { if (slot) return 0; slot = p; }
    return slot;
}
bool VrLabels::resolve(uintptr_t base) {
    const auto code = ClientText::loaded(base);
    const auto project = code.find("53 50 8B F9 C7 06 00 00 80 3F E8 ?? ?? ?? ?? 84 C0 75");
    const auto name_calc = project - 0x13;   // the routine that holds the projection's call
    const auto target = project ? code.branch(project + 10) : 0;
    if (!target || !code.matches(target, "83 EC 50 56 8D 4C 24 14 E8 ?? ?? ?? ?? 8B 74 24 58") ||
        !code.matches(target + 0x106, "C2 08 00")) {
        log("native: VR name draw contract unresolved; keeping reference labels"); return false;
    }
    project_site_ = project + 10; project_ = reinterpret_cast<Project>(target);
    // Damage numbers: the effect system's damage-number element takes its place from the same routine as a name (its
    // projection), then draws one screen-space glyph quad per character into the scene picture. One method table entry;
    // on no match the numbers stay flat-only and names are unaffected.
    if (cfg_int("native.vr_damage_numbers", 1)) {
        const auto text = code.find("68 CD CC CC 3D 50 81 C7 ?? ?? ?? ?? 56 8D 4C 24 20 57 51 E8");
        const auto element = text ? text - 0x107 : 0;
        const auto slot = element && project && code.branch(element + 0x67) == name_calc &&
            code.matches(element, "83 EC 40 56 57 8B F9 8B 87 ?? ?? ?? ?? 85 C0 74 04 8B 00 EB 02 33 C0") &&
            code.matches(text + 0x18, "83 C4 14 5F 5E 83 C4 40 C3") ? data_slot(code, element) : 0;
        if (slot) { damage_slot_ = slot; damage_element_ = reinterpret_cast<Element>(element); }
        else log("native: VR damage-number element not found; damage numbers stay in the flat picture only");
    }
    return true;
}
bool VrLabels::init() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"));
    if (!resolve(base)) return false;
    live_ = this;
    const auto damage = reinterpret_cast<uintptr_t>(&damage_hook);
    if ((project_site_ && !label_redirect(project_site_, reinterpret_cast<uintptr_t>(&project_hook))) ||
        (damage_slot_ && !game::write_code(damage_slot_, &damage, sizeof damage))) { shutdown(); return false; }
    if (project_site_) log("native: VR names: project call +0x%X", unsigned(project_site_ - base));
    if (damage_slot_) log("native: VR damage numbers: element +0x%X", unsigned(uintptr_t(damage_element_) - base));
    return true;
}
void VrLabels::shutdown() {
    if (project_site_) label_redirect(project_site_, reinterpret_cast<uintptr_t>(project_));
    const auto element = reinterpret_cast<uintptr_t>(damage_element_);
    if (damage_slot_ && *reinterpret_cast<uintptr_t *>(damage_slot_) == reinterpret_cast<uintptr_t>(&damage_hook))
        game::write_code(damage_slot_, &element, sizeof element);
    project_site_ = damage_slot_ = 0;
    enabled_ = active_ = damage_ = in_names_ = in_damage_ = false;
    if (live_ == this) live_ = nullptr;
}
void VrLabels::projected(const float *world, const int *screen, bool visible) {
    if (!live_ || !live_->enabled_) return;
    auto &self = *live_;
    self.active_ = visible && (self.in_names_ || self.in_damage_);
    self.damage_ = self.in_damage_;
    if (!visible) return;
    memcpy(self.world_, world, sizeof self.world_); memcpy(self.projected_, screen, sizeof self.projected_); ++self.anchors;
    if (self.active_) { ++self.scopes; if (self.damage_) ++self.damage_scopes; }
}
uint8_t __stdcall VrLabels::project_hook(const float *world, int *screen) {
    const uint8_t result = live_->project_(world, screen);
    projected(world, screen, result != 0);
    return result;
}
void __fastcall VrLabels::damage_hook(uintptr_t element) {
    // The number's own anchor: its glyphs keep their on-screen size at that distance in each eye.
    auto &self = *live_;
    self.in_damage_ = true;
    self.damage_element_(element);
    self.in_damage_ = self.active_ = self.damage_ = false;
}
bool VrLabels::screen_to_clip(const D3DVIEWPORT8 &viewport, const D3DMATRIX &reference_view,
    const D3DMATRIX &reference_projection, const D3DMATRIX &base_view, const D3DMATRIX &flat_projection, D3DMATRIX &result) const {
    if (!active_) return false;
    const auto point = XMVectorSet(world_[0], world_[1], world_[2], 1);
    const auto base = label_load(base_view), reference = label_load(reference_view), projection = label_load(reference_projection);
    const auto anchor = XMVector3TransformCoord(point, base);
    const float distance = XMVectorGetX(XMVector3Length(anchor));
    const auto screen = XMVector4Transform(point, reference * projection);
    const float w = XMVectorGetW(screen);
    if (w <= 0 || distance <= .001f) return false;
    const float ax = viewport.X + (XMVectorGetX(screen) / w + 1) * .5f * viewport.Width;
    const float ay = viewport.Y + (1 - XMVectorGetY(screen) / w) * .5f * viewport.Height;
    const auto factor = [](float depth) { return depth <= 4020 ? 1.f : (std::max)(0.f, (4100 - depth) / 80); };
    // Names shrink in integer depth steps (factor); damage numbers keep their size, so only the distance scales them.
    const float original_factor = damage_ ? 1.f : factor(float(projected_[2]));
    if (original_factor <= .001f) return false;
    // Use distance for head-independent sizing, including anchors behind the
    // ordinary camera. Remove the game's integer-depth size steps first.
    const float flat_w = -distance * flat_projection._34 + flat_projection._44;
    const float flat_z = -distance * flat_projection._33 + flat_projection._43;
    const float scale = distance / (.5f * viewport.Height * flat_projection._22) * (damage_ ? 1.f : factor(flat_z / flat_w * 4096)) / original_factor * this->scale;
    const auto forward = XMVectorScale(anchor, 1 / distance);
    const float sign = base_view._22 < 0 ? -1.f : 1.f;
    const auto up = XMVectorScale(base.r[1], sign);
    auto right = XMVector3Cross(forward, up);
    if (XMVectorGetX(XMVector3LengthSq(right)) < .0025f) return false;
    right = XMVectorScale(XMVector3Normalize(right), scale);
    const auto down = XMVectorScale(XMVector3Cross(right, forward), -1);
    auto origin = XMVectorSubtract(anchor, XMVectorAdd(XMVectorScale(right, ax), XMVectorScale(down, ay)));
    origin = XMVectorSetW(origin, 1);
    const XMMATRIX card(right, down, XMVectorZero(), origin);
    label_store(result, card * XMMatrixInverse(nullptr, base) * reference * projection);
    XMStoreFloat4(reinterpret_cast<XMFLOAT4 *>(&result._31), screen);   // the anchor itself: the label's depth
    return true;
}
}
