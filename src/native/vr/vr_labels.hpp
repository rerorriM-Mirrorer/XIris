#pragma once
#include "d3d8.hpp"
#include <cstdint>

namespace xi12::native {
class VrLabels {
public:
    ~VrLabels() { shutdown(); }
    bool init();
    void names_pass(bool begin) { in_names_ = begin; active_ = false; }
    void shutdown();
    void frame(bool enabled) { enabled_ = enabled; active_ = false; }
    bool active() const { return active_; }
    bool damage() const { return active_ && damage_; }
    // A name or damage number was projected.
    static void projected(const float *world, const int *screen, bool visible);
    // Affine screen-pixel -> reference clip transform. The stereo VS can
    // multiply by eye_clip afterwards, sharing the original glyph geometry.
    bool screen_to_clip(const D3DVIEWPORT8 &, const D3DMATRIX &reference_view,
        const D3DMATRIX &reference_projection, const D3DMATRIX &base_view,
        const D3DMATRIX &flat_projection, D3DMATRIX &result) const;
    float scale = 1;
    uint64_t anchors = 0, scopes = 0, damage_scopes = 0;
private:
    bool resolve(uintptr_t);
    static VrLabels *live_;
    using Project = uint8_t (__stdcall *)(const float *, int *);
    using Element = void (__fastcall *)(uintptr_t);
    static uint8_t __stdcall project_hook(const float *, int *);
    static void __fastcall damage_hook(uintptr_t);
    // A name's (or damage number's) own draws are those after its projection, inside the name pass (or its element's
    // draw). Only a data slot of each (the pass's is VrNames') and the call to the projection are changed: the calls of the
    // game's text routines and the routines themselves stay as they are, because Overhead checks and hooks those.
    uintptr_t project_site_ = 0, damage_slot_ = 0;
    Project project_ = nullptr;
    Element damage_element_ = nullptr;
    bool in_names_ = false, in_damage_ = false;
    float world_[3]{};
    int projected_[3]{};
    bool enabled_ = false, active_ = false, damage_ = false;
};
}
