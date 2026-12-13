// DLSS Ray Reconstruction in the look helper (look_rr.hpp).
#include "look_rr.hpp"
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <nvsdk_ngx_helpers_dlssd_d3d.h>
#include <cstring>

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

bool Rr::fail(const char *what, unsigned result) {
    result_ = result;
    why_ = why_text_;
    return ngx_failed("rr", what, result, why_text_);
}

bool Rr::start(Ngx &ngx) {
    if (!ngx.started())
        return fail("NGX not started", ngx.result());
    ngx_ = &ngx;
    NVSDK_NGX_Parameter *caps = P(ngx.caps());
    int available = 0, needs_driver = 0, init_result = 0;
    NVSDK_NGX_Parameter_GetI(caps, NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &available);
    NVSDK_NGX_Parameter_GetI(caps, NVSDK_NGX_Parameter_SuperSamplingDenoising_NeedsUpdatedDriver, &needs_driver);
    NVSDK_NGX_Parameter_GetI(caps, NVSDK_NGX_Parameter_SuperSamplingDenoising_FeatureInitResult, &init_result);
    if (FILE *log = ngx_log()) {
        fprintf(log, "rr: Ray Reconstruction available %d, needs a newer driver %d, feature init result 0x%08X\n", available,
                needs_driver, unsigned(init_result));
        fflush(log);
    }
    wchar_t no_rr[4];   // XI12_NO_RR=1 at our start: as a PC without its DLL (tests; NVIDIA's driver may keep a copy of its own)
    if (GetEnvironmentVariableW(L"XI12_NO_RR", no_rr, 4) == 1 && no_rr[0] == L'1')
        available = 0;
    if (!available)
        return fail("NGX says Ray Reconstruction is not available (is nvngx_dlssd.dll beside nvngx_dlss.dll?)", unsigned(init_result));
    unsigned r = 0;
    if (!ngx_params(params_, r))
        return fail("NGX gave no parameter block", r);
    why_ = "started";
    return true;
}

bool Rr::create(ID3D12GraphicsCommandList *list, unsigned render_w, unsigned render_h, unsigned output_w, unsigned output_h,
                unsigned mode, unsigned preset) {
    if (!params_)
        return fail("NGX not started", result_);
    NVSDK_NGX_Parameter *p = P(params_);
    NVSDK_NGX_Parameter_SetI(p, NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
    // Its model, for every mode alike: NVIDIA's default (its guide's advice), or D, E or F by choice.
    const unsigned model = preset == 1 ? NVSDK_NGX_RayReconstruction_Hint_Render_Preset_D
                         : preset == 2 ? NVSDK_NGX_RayReconstruction_Hint_Render_Preset_E
                         : preset == 3 ? NVSDK_NGX_RayReconstruction_Hint_Render_Preset_F
                                       : NVSDK_NGX_RayReconstruction_Hint_Render_Preset_Default;
    const char *const names[] = {NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_DLAA,
                                 NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality,
                                 NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Balanced,
                                 NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Performance};
    for (const char *name : names)
        NVSDK_NGX_Parameter_SetUI(p, name, model);
    NVSDK_NGX_DLSSD_Create_Params c{};
    c.InDenoiseMode = NVSDK_NGX_DLSS_Denoise_Mode_DLUnified;
    c.InRoughnessMode = NVSDK_NGX_DLSS_Roughness_Mode_Packed;   // in the normals' alpha
    c.InUseHWDepth = NVSDK_NGX_DLSS_Depth_Type_HW;              // the depth buffer's own values, near 0, far 1
    c.InWidth = render_w;
    c.InHeight = render_h;
    c.InTargetWidth = output_w;
    c.InTargetHeight = output_h;
    c.InPerfQualityValue = quality(mode);
    // Our vectors are at render size (MVLowRes) and unshifted (no MVJittered); depth is near 0, far 1 (no DepthInverted).
    // The traced picture is float and may pass 1 (IsHDR): its values are the game's own colour units, averaged as they are.
    c.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_IsHDR;
    NVSDK_NGX_Handle *handle = nullptr;
    const NVSDK_NGX_Result r = NGX_D3D12_CREATE_DLSSD_EXT(list, 1, 1, &handle, p, &c);
    if (NVSDK_NGX_FAILED(r) || !handle)
        return fail("NGX could not create Ray Reconstruction", unsigned(r));
    handle_ = handle;
    mode_ = mode;
    preset_ = preset;
    render_w_ = render_w, render_h_ = render_h, output_w_ = output_w, output_h_ = output_h;
    result_ = unsigned(r);
    why_ = "in use";
    return true;
}

bool Rr::evaluate(ID3D12GraphicsCommandList *list, const Inputs &in) {
    if (!handle_)
        return false;
    std::memcpy(view_, in.view, sizeof view_);
    std::memcpy(projection_, in.projection, sizeof projection_);
    NVSDK_NGX_D3D12_DLSSD_Eval_Params e{};
    e.pInColor = in.colour;
    e.pInOutput = in.output;
    e.pInDiffuseAlbedo = in.albedo;
    e.pInSpecularAlbedo = in.specular;
    e.pInNormals = in.normals;
    e.pInRoughness = in.normals;   // (packed: the normals' alpha)
    e.pInDepth = in.depth;
    e.pInMotionVectors = in.motion;
    e.InJitterOffsetX = in.jitter_x;
    e.InJitterOffsetY = in.jitter_y;
    e.InRenderSubrectDimensions = {in.render_w, in.render_h};
    e.InReset = in.reset ? 1 : 0;
    e.InMVScaleX = e.InMVScaleY = 1.f;   // our vectors are already in render pixels
    e.pInSpecularHitDistance = in.reach;   // (with the two matrices: it works out how reflections move)
    e.pInColorBeforeTransparency = in.under;   // (NVIDIA's guide, 3.4.11)
    e.pInWorldToViewMatrix = view_;
    e.pInViewToClipMatrix = projection_;
    e.InPreExposure = 1.f;
    e.InExposureScale = 1.f;
    const NVSDK_NGX_Result r = NGX_D3D12_EVALUATE_DLSSD_EXT(list, static_cast<NVSDK_NGX_Handle *>(handle_), P(params_), &e);
    result_ = unsigned(r);
    return !NVSDK_NGX_FAILED(r);
}

unsigned long long Rr::memory() {
    if (!ngx_ || !ngx_->caps())
        return 0;
    unsigned long long bytes = 0;
    return NVSDK_NGX_FAILED(NGX_DLSSD_GET_STATS(P(ngx_->caps()), &bytes)) ? 0 : bytes;
}

void Rr::release() {
    if (handle_)
        NVSDK_NGX_D3D12_ReleaseFeature(static_cast<NVSDK_NGX_Handle *>(handle_));
    handle_ = nullptr;
    mode_ = render_w_ = render_h_ = output_w_ = output_h_ = preset_ = 0;
}

void Rr::shutdown() {
    release();
    ngx_params_free(params_);
    ngx_ = nullptr;
    why_ = "not started";
}
}
