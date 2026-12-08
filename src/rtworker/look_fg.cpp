// DLSS Frame Generation in the look helper (look_fg.hpp).
#include "look_fg.hpp"
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers_dlssg_d3d.h>
#include <cfloat>
#include <cstring>

namespace xi12::look {
namespace {
NVSDK_NGX_Parameter *P(void *p) { return static_cast<NVSDK_NGX_Parameter *>(p); }
}

bool Fg::fail(const char *what, unsigned result) {
    result_ = result;
    snprintf(why_text_, sizeof why_text_, "%s (0x%08X)", what, result);
    if (FILE *log = ngx_log()) {
        fprintf(log, "fg: %s\n", why_text_);
        fflush(log);
    }
    return false;
}

bool Fg::start(Ngx &ngx) {
    if (!ngx.started())
        return fail("NGX not started", ngx.result());
    ngx_ = &ngx;
    NVSDK_NGX_Parameter *caps = P(ngx.caps());
    int available = 0, needs_driver = 0, init_result = 0;
    unsigned most = 0;
    NVSDK_NGX_Parameter_GetI(caps, NVSDK_NGX_Parameter_FrameGeneration_Available, &available);
    NVSDK_NGX_Parameter_GetI(caps, NVSDK_NGX_Parameter_FrameGeneration_NeedsUpdatedDriver, &needs_driver);
    NVSDK_NGX_Parameter_GetI(caps, NVSDK_NGX_Parameter_FrameGeneration_FeatureInitResult, &init_result);
    NVSDK_NGX_Parameter_GetUI(caps, NVSDK_NGX_DLSSG_Parameter_MultiFrameCountMax, &most);
    most_ = most ? most : 1;
    if (FILE *log = ngx_log()) {
        fprintf(log, "fg: frame generation available %d, needs a newer driver %d, feature init result 0x%08X, up to %u frames between two\n",
                available, needs_driver, unsigned(init_result), most_);
        fflush(log);
    }
    if (!available)
        return fail("NGX says frame generation is not available (is nvngx_dlssg.dll beside nvngx_dlss.dll?)", unsigned(init_result));
    NVSDK_NGX_Parameter *params = nullptr;
    const NVSDK_NGX_Result r = NVSDK_NGX_D3D12_AllocateParameters(&params);
    if (NVSDK_NGX_FAILED(r))
        return fail("NGX gave no parameter block", unsigned(r));
    params_ = params;
    return true;
}

bool Fg::create(ID3D12GraphicsCommandList *list, unsigned width, unsigned height, unsigned format, unsigned render_w, unsigned render_h) {
    if (!params_)
        return fail("NGX not started", result_);
    NVSDK_NGX_Parameter *p = P(params_);
    NVSDK_NGX_Parameter_SetI(p, NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
    // We lay the interface on ourselves: NVIDIA gets the world alone, never the interface textures (less video memory).
    NVSDK_NGX_Parameter_SetUI(p, NVSDK_NGX_DLSSG_Parameter_ResourceNeverProvided_Flags,
                              NVSDK_NGX_DLSSG_ResourceFlags_HUDLess | NVSDK_NGX_DLSSG_ResourceFlags_UI | NVSDK_NGX_DLSSG_ResourceFlags_UIAlpha |
                                  NVSDK_NGX_DLSSG_ResourceFlags_BidirectionalDistortionField | NVSDK_NGX_DLSSG_ResourceFlags_OutputReal);
    NVSDK_NGX_Parameter_SetUI(p, NVSDK_NGX_DLSSG_Parameter_UserInterfaceRecompositionEnabled, 0);
    NVSDK_NGX_DLSSG_Create_Params c{};
    c.Width = width;
    c.Height = height;
    c.NativeBackbufferFormat = format;
    c.RenderWidth = render_w;
    c.RenderHeight = render_h;
    c.DynamicResolutionScaling = false;
    NVSDK_NGX_Handle *handle = nullptr;
    const NVSDK_NGX_Result r = NGX_D3D12_CREATE_DLSSG(list, 1, 1, &handle, p, &c);
    if (NVSDK_NGX_FAILED(r) || !handle)
        return fail(r == NVSDK_NGX_Result_FAIL_Denied ? "NVIDIA does not allow frame generation for this program" :
                    "NGX could not create frame generation", unsigned(r));
    handle_ = handle;
    width_ = width, height_ = height, render_w_ = render_w, render_h_ = render_h;
    result_ = unsigned(r);
    return true;
}

bool Fg::evaluate(ID3D12GraphicsCommandList *list, ID3D12Resource *picture, ID3D12Resource *motion, ID3D12Resource *depth,
                  ID3D12Resource *between, const Camera &camera, float jitter_x, float jitter_y, bool reset, unsigned long long frame,
                  ID3D12Resource *disable, unsigned count, unsigned index) {
    if (!handle_)
        return false;
    camera_ = camera;
    NVSDK_NGX_D3D12_DLSSG_Eval_Params e{};
    e.pBackbuffer = picture;
    e.pDepth = depth;
    e.pMVecs = motion;
    e.pOutputInterpFrame = between;
    e.pOutputDisableInterpolation = disable;
    NVSDK_NGX_DLSSG_Opt_Eval_Params o{};
    o.multiFrameCount = count;
    o.multiFrameIndex = index;
    std::memcpy(o.cameraViewToClip, camera_.view_to_clip, 64);
    std::memcpy(o.clipToCameraView, camera_.clip_to_view, 64);
    std::memcpy(o.clipToPrevClip, camera_.clip_to_prev_clip, 64);
    std::memcpy(o.prevClipToClip, camera_.prev_clip_to_clip, 64);
    for (unsigned i = 0; i < 4; ++i)   // no lens distortion
        o.clipToLensClip[i][i] = 1.f;
    o.jitterOffset[0] = jitter_x, o.jitterOffset[1] = jitter_y;
    // Our vectors are in render pixels already: scale 1, as NVIDIA's programming guide has it ("in pixels"). The header's
    // "normalize to [-1, 1]" (1 / size, VanaCore's) gave a motion NVIDIA read as nothing: its development DLL's camera-vector
    // test drew no motion of ours under a camera turn, and marked the whole picture as moving on its own.
    o.mvecScale[0] = o.mvecScale[1] = 1.f;
    std::memcpy(o.cameraPos, camera_.position, 12);
    std::memcpy(o.cameraUp, camera_.up, 12);
    std::memcpy(o.cameraRight, camera_.right, 12);
    std::memcpy(o.cameraFwd, camera_.forward, 12);
    o.cameraNear = camera_.near_plane, o.cameraFar = camera_.far_plane;
    o.cameraFOV = camera_.fov, o.cameraAspectRatio = camera_.aspect;
    o.depthInverted = false;
    o.cameraMotionIncluded = true;   // our motion has the camera's in it
    o.reset = reset;
    o.motionVectorsInvalidValue = FLT_MAX;   // (Streamline's own "no value": a half-float motion picture never holds it)
    NVSDK_NGX_Parameter *p = P(params_);
    NVSDK_NGX_Parameter_SetULL(p, NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, frame);
    const NVSDK_NGX_Result r = NGX_D3D12_EVALUATE_DLSSG(list, static_cast<NVSDK_NGX_Handle *>(handle_), p, &e, &o);
    result_ = unsigned(r);   // the caller logs a change (an evaluate runs every frame)
    return !NVSDK_NGX_FAILED(r);
}

void Fg::release() {
    if (handle_)
        NVSDK_NGX_D3D12_ReleaseFeature(static_cast<NVSDK_NGX_Handle *>(handle_));
    handle_ = nullptr;
    width_ = height_ = render_w_ = render_h_ = 0;
}

void Fg::shutdown() {
    release();
    if (params_)
        NVSDK_NGX_D3D12_DestroyParameters(P(params_));
    params_ = nullptr;
    ngx_ = nullptr;
}
}
