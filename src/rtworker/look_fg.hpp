#pragma once
// NVIDIA's DLSS Frame Generation in the look helper: from two results in a row (the world after light and DLSS, before the
// interface) and the second one's motion, depth and camera, the frame halfway between them. NGX's own feature, no
// Streamline: it neither presents nor paces (the renderer does). Our own D3D12 calls through NVIDIA's public SDK helpers
// (nvsdk_ngx_helpers_dlssg_d3d.h, outside the repository); NVIDIA's nvngx_dlssg.dll where its nvngx_dlss.dll is.
#include "look_framegen.hpp"
#include "look_ngx.hpp"

namespace xi12::look {
class Fg final : public Framegen {
  public:
    // On a started NGX: frame generation available, and its own parameter map. False: the log says why. Logs how many frames
    // between two NVIDIA allows (MultiFrameCountMax).
    bool start(Ngx &ngx);
    // The feature for pictures of `width` x `height` in `format` (the result's), with motion and depth at the render
    // size, recorded on `list` (an open direct list; execute and finish it before the first evaluate; on a failure,
    // release() without executing it).
    bool create(ID3D12GraphicsCommandList *list, unsigned width, unsigned height, unsigned format, unsigned render_w,
                unsigned render_h) override;
    // One evaluate: the frame between the last evaluate's `picture` and this one's, into `between`. Inputs in
    // NON_PIXEL_SHADER_RESOURCE, `between` (the picture's size and format) in UNORDERED_ACCESS. `picture`: our 8-bit UNORM
    // result; motion: previous minus current, render pixels, unshifted; depth near 0, far 1; the shift: render pixels, x
    // right, y down. `reset`: the two pictures are not neighbours (NVIDIA then copies this one). `frame`: rises by one each
    // hand-off. `disable` (optional, a buffer of 4 bytes or more in UNORDERED_ACCESS): NVIDIA writes true into its first
    // byte when the made frame should not be shown (it never writes false). `count` frames between two (1 at 2x, 3 at
    // 4x), this one the `index`th (1 to count), each with its own evaluate.
    bool evaluate(ID3D12GraphicsCommandList *list, ID3D12Resource *picture, ID3D12Resource *motion, ID3D12Resource *depth,
                  ID3D12Resource *between, const Camera &camera, float jitter_x, float jitter_y, bool reset, unsigned long long frame,
                  ID3D12Resource *disable = nullptr, unsigned count = 1, unsigned index = 1) override;
    void release() override;
    void shutdown();                 // the feature and the parameter map (before NGX's own shutdown); start may follow
    bool started() const { return params_ != nullptr; }
    bool ready() const override { return handle_ != nullptr; }
    const char *name() const override { return "NVIDIA"; }

  private:
    bool fail(const char *what, unsigned result);
    Ngx *ngx_ = nullptr;
    void *params_ = nullptr, *handle_ = nullptr;
    char why_text_[200]{};
    Camera camera_{};   // (NVIDIA's call takes the matrices by pointer)
};
}
