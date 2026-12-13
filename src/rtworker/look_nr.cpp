// DLSS 5 in the look helper (look_nr.hpp).
#include "look_nr.hpp"
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_params.h>
#include <cstring>
#include <string>

namespace xi12::look {
namespace {
NVSDK_NGX_Parameter *P(void *p) { return static_cast<NVSDK_NGX_Parameter *>(p); }
constexpr NVSDK_NGX_Feature kFeature = NVSDK_NGX_Feature_Reserved18;   // NGX's number for it (the public SDK has no name yet)
}

bool Nr::fail(const char *what, unsigned result) {
    result_ = result;
    why_ = why_text_;
    return ngx_failed("nr", what, result, why_text_);
}

bool Nr::start(Ngx &ngx) {
    if (!ngx.started())
        return fail("NGX not started", ngx.result());
    ngx_ = &ngx;
    NVSDK_NGX_Parameter *caps = P(ngx.caps());
    int available = 0, needs_driver = 0, init_result = 0;
    NVSDK_NGX_Parameter_GetI(caps, "DLSSNR.Available", &available);
    NVSDK_NGX_Parameter_GetI(caps, "DLSSNR.NeedsUpdatedDriver", &needs_driver);
    NVSDK_NGX_Parameter_GetI(caps, "DLSSNR.FeatureInitResult", &init_result);
    if (FILE *log = ngx_log()) {
        fprintf(log, "nr: DLSS 5 available %d, needs a newer driver %d, feature init result 0x%08X\n", available, needs_driver,
                unsigned(init_result));
        fflush(log);
    }
    if (!available)
        return fail("NGX says DLSS 5 is not available (is nvngx_dlssnr.dll beside nvngx_dlss.dll, on an RTX 50 card?)", unsigned(init_result));
    unsigned r = 0;
    if (!ngx_params(params_, r))
        return fail("NGX gave no parameter block", r);
    why_ = "started";
    return true;
}

bool Nr::create(ID3D12GraphicsCommandList *list, unsigned width, unsigned height, unsigned preset, unsigned passes) {
    if (!params_)
        return fail("NGX not started", result_);
    NVSDK_NGX_Parameter *p = P(params_);
    NVSDK_NGX_Parameter_SetUI(p, NVSDK_NGX_Parameter_CreationNodeMask, 1);
    NVSDK_NGX_Parameter_SetUI(p, NVSDK_NGX_Parameter_VisibilityNodeMask, 1);
    NVSDK_NGX_Parameter_SetUI(p, "DLSSNR.Width", width);
    NVSDK_NGX_Parameter_SetUI(p, "DLSSNR.Height", height);
    NVSDK_NGX_Parameter_SetI(p, "DLSSNR.Hint.Render.Preset", int(preset));
    passes = passes < 1 ? 1 : passes > kPasses ? kPasses : passes;
    for (unsigned i = 0; i < passes; ++i) {
        NVSDK_NGX_Handle *handle = nullptr;
        const NVSDK_NGX_Result r = NVSDK_NGX_D3D12_CreateFeature(list, kFeature, p, &handle);
        if (NVSDK_NGX_FAILED(r) || !handle)
            return fail("NGX could not create DLSS 5", unsigned(r));   // (the caller releases what was made)
        handles_[i] = handle;
        passes_ = i + 1;
        result_ = unsigned(r);
    }
    width_ = width, height_ = height, preset_ = preset;
    why_ = "in use";
    return true;
}

bool Nr::evaluate(ID3D12GraphicsCommandList *list, ID3D12Resource *colour, ID3D12Resource *motion, ID3D12Resource *depth,
                  ID3D12Resource *output, ID3D12Resource *mask, unsigned motion_w, unsigned motion_h, bool reset,
                  const NrControls &c, unsigned pass) {
    if (pass >= passes_)
        return false;
    NVSDK_NGX_Parameter *p = P(params_);
    // Every value on every evaluate (nothing left to a zeroed default; a motion scale of 0 would zero the motion).
    const auto picture = [&](const char *name, ID3D12Resource *r, unsigned w, unsigned h) {
        const std::string n = std::string("DLSSNR.") + name;
        NVSDK_NGX_Parameter_SetD3d12Resource(p, n.c_str(), r);
        NVSDK_NGX_Parameter_SetUI(p, (n + "SubrectBaseX").c_str(), 0);
        NVSDK_NGX_Parameter_SetUI(p, (n + "SubrectBaseY").c_str(), 0);
        NVSDK_NGX_Parameter_SetUI(p, (n + "SubrectWidth").c_str(), r ? w : 0);
        NVSDK_NGX_Parameter_SetUI(p, (n + "SubrectHeight").c_str(), r ? h : 0);
    };
    picture("Color", colour, width_, height_);
    picture("Output", output, width_, height_);
    picture("MVec", motion, motion_w, motion_h);
    picture("Depth", depth, motion_w, motion_h);
    picture("ControlMask", mask, width_, height_);
    for (const char *unused : {"Backbuffer", "BidirectionalDistortionField", "UI", "UIAlpha"})
        picture(unused, nullptr, 0, 0);
    // The motion in the picture's pixels (1 unless the picture was upscaled from the motion's size).
    NVSDK_NGX_Parameter_SetF(p, "DLSSNR.MVecScaleX", motion_w ? float(width_) / float(motion_w) : 1.f);
    NVSDK_NGX_Parameter_SetF(p, "DLSSNR.MVecScaleY", motion_h ? float(height_) / float(motion_h) : 1.f);
    NVSDK_NGX_Parameter_SetI(p, "DLSSNR.Reset", reset ? 1 : 0);
    NVSDK_NGX_Parameter_SetI(p, "DLSSNR.DepthInverted", 0);
    NVSDK_NGX_Parameter_SetI(p, "DLSSNR.Enabled", 1);
    NVSDK_NGX_Parameter_SetI(p, "DLSSNR.UICorrection", 0);
    NVSDK_NGX_Parameter_SetF(p, "DLSSNR.Intensity", c.intensity);
    NVSDK_NGX_Parameter_SetF(p, "DLSSNR.LocalToneStrength", c.tone);
    NVSDK_NGX_Parameter_SetF(p, "DLSSNR.LocalStructureStrength", c.structure);
    NVSDK_NGX_Parameter_SetF(p, "DLSSNR.SkinStructureStrength", c.skin);
    NVSDK_NGX_Parameter_SetI(p, "DLSSNR.UseAutoMask", c.auto_mask);
    NVSDK_NGX_Parameter_SetI(p, "DLSSNR.MaskBlendMode", c.blend);
    NVSDK_NGX_Parameter_SetUI(p, "DLSSNR.Style", c.style);
    const NVSDK_NGX_Result r = NVSDK_NGX_D3D12_EvaluateFeature_C(list, static_cast<NVSDK_NGX_Handle *>(handles_[pass]), p, nullptr);
    result_ = unsigned(r);   // the caller logs a change (an evaluate runs every frame)
    return !NVSDK_NGX_FAILED(r);
}

void Nr::release() {
    for (void *&handle : handles_) {
        if (handle)
            NVSDK_NGX_D3D12_ReleaseFeature(static_cast<NVSDK_NGX_Handle *>(handle));
        handle = nullptr;
    }
    width_ = height_ = preset_ = passes_ = 0;
}

void Nr::shutdown() {
    release();
    ngx_params_free(params_);
    ngx_ = nullptr;
    why_ = "not started";
}
}
