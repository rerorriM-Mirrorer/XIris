#pragma once
// AMD's FSR in the look helper: the upscaler (its native anti-aliasing at full size in DLAA's place, Quality, Balanced and
// Performance smaller) and frame generation. Our own calls through AMD's FidelityFX API (its headers, outside the
// repository); AMD's signed amd_fidelityfx_loader_dx12.dll beside the helper, which finds amd_fidelityfx_upscaler_dx12.dll
// and amd_fidelityfx_framegeneration_dx12.dll there.
#include "look_framegen.hpp"
#include "look_upscale.hpp"
#include <cstdio>
#include <windows.h>

namespace xi12::look {
class Fsr final : public Upscaler {
  public:
    // AMD's loader from `folder` (the helper's own), its functions found. False: the log says why.
    bool start(ID3D12Device *dev, const wchar_t *folder, FILE *log);
    bool create(ID3D12GraphicsCommandList *list, unsigned render_w, unsigned render_h, unsigned output_w, unsigned output_h,
                unsigned mode, bool hdr) override;   // (needs no list: nothing is recorded)
    bool evaluate(ID3D12GraphicsCommandList *list, const Inputs &in) override;
    void release() override;
    void shutdown();                 // the feature and the loader; start may follow
    bool started() const { return module_ != nullptr; }
    bool ready() const override { return context_ != nullptr; }
    unsigned long long memory() override;
    const char *name() const override { return "FSR"; }
    uint32_t kind() const override { return UpscalerFsr; }
    const char *version() const { return version_; }   // the provider AMD's loader chose ("" before one is made)

  private:
    bool fail(const char *what, unsigned result);
    HMODULE module_ = nullptr;
    ID3D12Device *dev_ = nullptr;
    FILE *log_ = nullptr;
    void *functions_ = nullptr;   // ffxFunctions
    void *context_ = nullptr;     // ffxContext
    const char *version_ = "";
    LARGE_INTEGER last_{};        // the last evaluate's time (FSR takes the time between frames)
    char why_text_[200]{};
};

// AMD's frame generation, run by us without AMD's swap chain (FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY): each
// evaluate configures, prepares (depth, motion, camera) and dispatches into `between` on our list, the three with one frame
// number of AMD's own. One frame between two (2x): AMD's frame generation 3.1 makes no more.
class FsrFg final : public Framegen {
  public:
    bool start(ID3D12Device *dev, const wchar_t *folder, FILE *log);   // as Fsr::start
    bool create(ID3D12GraphicsCommandList *list, unsigned width, unsigned height, unsigned format, unsigned render_w,
                unsigned render_h) override;   // (needs no list: nothing is recorded)
    bool evaluate(ID3D12GraphicsCommandList *list, ID3D12Resource *picture, ID3D12Resource *motion, ID3D12Resource *depth,
                  ID3D12Resource *between, const Camera &camera, float jitter_x, float jitter_y, bool reset, unsigned long long frame,
                  ID3D12Resource *disable = nullptr, unsigned count = 1, unsigned index = 1) override;
    void release() override;
    void shutdown();                 // the feature and the loader; start may follow
    bool started() const { return module_ != nullptr; }
    bool ready() const override { return context_ != nullptr; }
    const char *name() const override { return "AMD"; }
    const char *version() const { return version_; }   // the provider AMD's loader chose ("" before one is made)
    unsigned long long memory();

  private:
    bool fail(const char *what, unsigned result);
    HMODULE module_ = nullptr;
    ID3D12Device *dev_ = nullptr;
    FILE *log_ = nullptr;
    void *functions_ = nullptr;   // ffxFunctions
    void *context_ = nullptr;     // ffxContext
    unsigned long long frame_ = 0;   // AMD's frame number: one more each evaluate (AMD resets on any other step)
    const char *version_ = "";
    LARGE_INTEGER last_{};
    char why_text_[200]{};
};

#ifdef XI12_FFX_REGEN
// AMD's FSR Ray Regeneration: AMD's own grain remover for path tracing (machine learned; Radeon RX 9000 and newer, Windows
// 11), in our own grain remover's place where it is chosen and AMD's loader has a version of it for this card. Path
// tracing's light without each pixel's own colour goes in as one signal (AMD's "indirect diffuse": the light and how far
// its rays went); look_clean.hlsl's `prepare` writes AMD's pictures of the surfaces, its `finish` takes the result. The
// signed amd_fidelityfx_denoiser_dx12.dll beside the helper.
class FsrRegen {
  public:
    struct Inputs {
        ID3D12Resource *signal, *output;            // the light (a: how far), its result (both unordered access)
        ID3D12Resource *depth, *normals, *albedo;   // AMD's: view distance, octahedral normal (b roughness), colour
        ID3D12Resource *motion;                     // ours, in render pixels (AMD's are in UV: scaled)
        unsigned render_w, render_h;
        float jitter_x, jitter_y;
        const float *view, *projection;   // row vectors, as AMD's (the projection's jitter taken out)
        float camera_delta[3];            // last frame's camera place less this frame's, in the world
        bool reset;
    };
    bool start(ID3D12Device *dev, const wchar_t *folder, FILE *log);   // as Fsr::start
    bool available();   // AMD's loader has a version of it for this card (asked once a start)
    bool create(unsigned render_w, unsigned render_h);
    bool evaluate(ID3D12GraphicsCommandList *list, const Inputs &in);
    void release();
    void shutdown();
    bool started() const { return module_ != nullptr; }
    bool ready() const { return context_ != nullptr; }
    unsigned width() const { return width_; }
    unsigned height() const { return height_; }
    const char *why() const { return why_; }
    unsigned result() const { return result_; }
    unsigned long long memory();

  private:
    bool fail(const char *what, unsigned result);
    HMODULE module_ = nullptr;
    ID3D12Device *dev_ = nullptr;
    FILE *log_ = nullptr;
    void *functions_ = nullptr;   // ffxFunctions
    void *context_ = nullptr;     // ffxContext
    int available_ = -1;          // -1: not asked yet
    unsigned width_ = 0, height_ = 0, result_ = 0;
    unsigned long long frame_ = 0;   // AMD's frame number: one more each evaluate (any other step is a new start)
    const char *why_ = "not started";
    char why_text_[200]{};
};
#endif
}
