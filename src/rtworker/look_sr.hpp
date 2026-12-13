#pragma once
// DLSS Super Resolution in the look helper: DLAA at full
// size; Stage 6 adds Quality, Balanced and Performance. Our own D3D12 calls through NVIDIA's public SDK helpers
// (nvsdk_ngx_helpers_d3d.h, outside the repository); NVIDIA's nvngx_dlss.dll in native.nvidia_dir or beside the helper.
#include "look_ngx.hpp"
#include "look_protocol.hpp"
#include "look_upscale.hpp"

namespace xi12::look {
class Sr final : public Upscaler {
  public:
    // On a started NGX: DLSS available, and its own parameter map. False: the log says why.
    bool start(Ngx &ngx);
    // (Upscaler::create) The preset is set explicitly: K for DLAA, Quality and Balanced, M for Performance.
    bool create(ID3D12GraphicsCommandList *list, unsigned render_w, unsigned render_h, unsigned output_w, unsigned output_h,
                unsigned mode, bool hdr) override;
    bool evaluate(ID3D12GraphicsCommandList *list, const Inputs &in) override;
    void release() override;
    void shutdown();                 // the feature and the parameter map (before NGX's own shutdown); start may follow
    bool started() const { return params_ != nullptr; }
    bool ready() const override { return handle_ != nullptr; }
    unsigned long long memory() override;   // from NVIDIA's stats
    const char *name() const override { return "DLSS"; }
    uint32_t kind() const override { return UpscalerDlss; }
    unsigned preset() const { return preset_; }

  private:
    bool fail(const char *what, unsigned result);
    Ngx *ngx_ = nullptr;
    void *params_ = nullptr, *handle_ = nullptr;
    unsigned preset_ = 0;
    char why_text_[200]{};
};
}
