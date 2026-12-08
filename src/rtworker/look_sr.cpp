// DLSS Super Resolution in the look helper (look_sr.hpp).
#include "look_sr.hpp"
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <nvsdk_ngx_helpers_d3d.h>

namespace xi12::look {
namespace {
NVSDK_NGX_Parameter *P(void *p) { return static_cast<NVSDK_NGX_Parameter *>(p); }
NVSDK_NGX_PerfQuality_Value quality(unsigned mode) {
    return mode == SrQuality ? NVSDK_NGX_PerfQuality_Value_MaxQuality
         : mode == SrBalanced ? NVSDK_NGX_PerfQuality_Value_Balanced
         : mode == SrPerformance ? NVSDK_NGX_PerfQuality_Value_MaxPerf
                                 : NVSDK_NGX_PerfQuality_Value_DLAA;
}
}

bool Sr::fail(const char *what, unsigned result) {
    result_ = result;
    snprintf(why_text_, sizeof why_text_, "%s (0x%08X)", what, result);
    if (FILE *log = ngx_log()) {
        fprintf(log, "sr: %s\n", why_text_);
        fflush(log);
    }
    return false;
}

bool Sr::start(Ngx &ngx) {
    if (!ngx.started())
        return fail("NGX not started", ngx.result());
    ngx_ = &ngx;
    NVSDK_NGX_Parameter *caps = P(ngx.caps());
    int available = 0, needs_driver = 0, init_result = 0;
    NVSDK_NGX_Parameter_GetI(caps, NVSDK_NGX_Parameter_SuperSampling_Available, &available);
    NVSDK_NGX_Parameter_GetI(caps, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needs_driver);
    NVSDK_NGX_Parameter_GetI(caps, NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &init_result);
    if (FILE *log = ngx_log()) {
        fprintf(log, "sr: DLSS available %d, needs a newer driver %d, feature init result 0x%08X\n", available, needs_driver,
                unsigned(init_result));
        fflush(log);
    }
    if (!available)
        return fail("NGX says DLSS is not available", unsigned(init_result));
    NVSDK_NGX_Parameter *params = nullptr;
    const NVSDK_NGX_Result r = NVSDK_NGX_D3D12_AllocateParameters(&params);
    if (NVSDK_NGX_FAILED(r))
        return fail("NGX gave no parameter block", unsigned(r));
    params_ = params;
    return true;
}

bool Sr::create(ID3D12GraphicsCommandList *list, unsigned render_w, unsigned render_h, unsigned output_w, unsigned output_h,
                unsigned mode) {
    if (!params_)
        return fail("NGX not started", result_);
    NVSDK_NGX_Parameter *p = P(params_);
    // The preset for every mode, explicitly (an over-the-air update cannot change the look): K, the transformer, for
    // DLAA, Quality and Balanced; M for Performance (NVIDIA's defaults in SDK 310.9.16).
    NVSDK_NGX_Parameter_SetUI(p, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_DLSS_Hint_Render_Preset_K);
    NVSDK_NGX_Parameter_SetUI(p, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality, NVSDK_NGX_DLSS_Hint_Render_Preset_K);
    NVSDK_NGX_Parameter_SetUI(p, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, NVSDK_NGX_DLSS_Hint_Render_Preset_K);
    NVSDK_NGX_Parameter_SetUI(p, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance, NVSDK_NGX_DLSS_Hint_Render_Preset_M);
    NVSDK_NGX_Parameter_SetI(p, NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
    // NVIDIA's own sizes for this mode at this output, logged against ours (Stage 6 computes the render size itself).
    if (ngx_ && ngx_->caps()) {
        unsigned ow = 0, oh = 0, maxw = 0, maxh = 0, minw = 0, minh = 0;
        float sharp = 0;
        const NVSDK_NGX_Result q = NGX_DLSS_GET_OPTIMAL_SETTINGS(P(ngx_->caps()), output_w, output_h, quality(mode), &ow, &oh,
                                                                &maxw, &maxh, &minw, &minh, &sharp);
        if (FILE *log = ngx_log()) {
            fprintf(log, "sr: NVIDIA's sizes for mode %u at %ux%u (0x%08X): optimal %ux%u, %ux%u to %ux%u; ours %ux%u\n", mode,
                    output_w, output_h, unsigned(q), ow, oh, minw, minh, maxw, maxh, render_w, render_h);
            fflush(log);
        }
    }
    NVSDK_NGX_DLSS_Create_Params c{};
    c.Feature.InWidth = render_w;
    c.Feature.InHeight = render_h;
    c.Feature.InTargetWidth = output_w;
    c.Feature.InTargetHeight = output_h;
    c.Feature.InPerfQualityValue = quality(mode);
    // Our vectors are at render size (MVLowRes) and unshifted (no MVJittered); depth is near 0, far 1 (no
    // DepthInverted); the picture is 8-bit, gamma encoded (no IsHDR), with no exposure of its own (AutoExposure).
    c.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
    NVSDK_NGX_Handle *handle = nullptr;
    const NVSDK_NGX_Result r = NGX_D3D12_CREATE_DLSS_EXT(list, 1, 1, &handle, p, &c);
    if (NVSDK_NGX_FAILED(r) || !handle)
        return fail("NGX could not create DLSS", unsigned(r));
    handle_ = handle;
    mode_ = mode;
    render_w_ = render_w, render_h_ = render_h, output_w_ = output_w, output_h_ = output_h;
    preset_ = mode == SrPerformance ? NVSDK_NGX_DLSS_Hint_Render_Preset_M : NVSDK_NGX_DLSS_Hint_Render_Preset_K;
    result_ = unsigned(r);
    return true;
}

bool Sr::evaluate(ID3D12GraphicsCommandList *list, const Inputs &in) {
    if (!handle_)
        return false;
    NVSDK_NGX_D3D12_DLSS_Eval_Params e{};
    e.Feature.pInColor = in.colour;
    e.Feature.pInOutput = in.output;
    e.pInDepth = in.depth;
    e.pInMotionVectors = in.motion;
    e.pInBiasCurrentColorMask = in.bias;   // (null: none)
    e.InJitterOffsetX = in.jitter_x;
    e.InJitterOffsetY = in.jitter_y;
    e.InRenderSubrectDimensions = {in.render_w, in.render_h};
    e.InReset = in.reset ? 1 : 0;
    e.InMVScaleX = e.InMVScaleY = 1.f;   // our vectors are already in render pixels
    e.InPreExposure = 1.f;
    e.InExposureScale = 1.f;
    const NVSDK_NGX_Result r = NGX_D3D12_EVALUATE_DLSS_EXT(list, static_cast<NVSDK_NGX_Handle *>(handle_), P(params_), &e);
    result_ = unsigned(r);   // the caller logs a change (an evaluate runs every frame)
    return !NVSDK_NGX_FAILED(r);
}

unsigned long long Sr::memory() {
    if (!ngx_ || !ngx_->caps())
        return 0;
    unsigned long long bytes = 0;
    return NVSDK_NGX_FAILED(NGX_DLSS_GET_STATS(P(ngx_->caps()), &bytes)) ? 0 : bytes;
}

void Sr::release() {
    if (handle_)
        NVSDK_NGX_D3D12_ReleaseFeature(static_cast<NVSDK_NGX_Handle *>(handle_));
    handle_ = nullptr;
    mode_ = render_w_ = render_h_ = output_w_ = output_h_ = 0;
}

void Sr::shutdown() {
    release();
    if (params_)
        NVSDK_NGX_D3D12_DestroyParameters(P(params_));
    params_ = nullptr;
    ngx_ = nullptr;
}
}
