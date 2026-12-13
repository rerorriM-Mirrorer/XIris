// AMD's FSR upscaler and frame generation in the look helper (look_fsr.hpp).
#include "look_fsr.hpp"
#include "look_map_axes.hpp"
#include <algorithm>
#include <cmath>
#include <string>
#include <ffx_api.h>
#include <ffx_api_loader.h>
#include <dx12/ffx_api_dx12.h>
#include <ffx_upscale.h>
#include <ffx_framegeneration.h>
#ifdef XI12_FFX_REGEN
#include <ffx_denoiser.h>
#endif
#include <cstring>

namespace xi12::look {
namespace {
FILE *g_log = nullptr;   // AMD's own messages go to the helper's log (its callback carries no context of ours)
void message(uint32_t type, const wchar_t *text) {
    if (g_log) {
        fprintf(g_log, "fsr: AMD %s: %ls\n", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", text);
        fflush(g_log);
    }
}
ffxFunctions &F(void *p) { return *static_cast<ffxFunctions *>(p); }
// AMD's loader by its full path, so no other folder's copy is taken (it loads the effects from its own folder), and its
// functions. False: GetLastError's code in `error`, or 0 when the loader lacks the API.
bool load_loader(const wchar_t *folder, HMODULE &module, void *&functions, unsigned &error) {
    const std::wstring path = std::wstring(folder) + L"\\amd_fidelityfx_loader_dx12.dll";
    module = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module)
        return error = unsigned(GetLastError()), false;
    auto *f = new ffxFunctions{};
    ffxLoadFunctions(f, module);
    functions = f;
    error = 0;
    return f->CreateContext && f->DestroyContext && f->Configure && f->Query && f->Dispatch;
}
void unload_loader(HMODULE &module, void *&functions) {
    delete static_cast<ffxFunctions *>(functions);
    functions = nullptr;
    if (module)
        FreeLibrary(module);
    module = nullptr;
}
// The time since `last` in milliseconds (16.7 the first time, or after a pause of a second or more), and `last` moved on.
float since(LARGE_INTEGER &last) {
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    const float ms = last.QuadPart ? float(double(now.QuadPart - last.QuadPart) * 1000.0 / double(frequency.QuadPart)) : 16.7f;
    last = now;
    return ms > 0.f && ms < 1000.f ? ms : 16.7f;
}
}

bool Fsr::fail(const char *what, unsigned result) {
    result_ = result;
    snprintf(why_text_, sizeof why_text_, "%s (%u)", what, result);
    if (log_) {
        fprintf(log_, "fsr: %s\n", why_text_);
        fflush(log_);
    }
    return false;
}

bool Fsr::start(ID3D12Device *dev, const wchar_t *folder, FILE *log) {
    log_ = g_log = log;
    dev_ = dev;
    unsigned error = 0;
    if (!load_loader(folder, module_, functions_, error)) {
        shutdown();
        return fail(error ? "AMD's amd_fidelityfx_loader_dx12.dll is not beside the helper" : "AMD's loader lacks the FidelityFX API", error);
    }
    return true;
}

bool Fsr::create(ID3D12GraphicsCommandList *, unsigned render_w, unsigned render_h, unsigned output_w, unsigned output_h,
                 unsigned mode, bool hdr) {
    if (!functions_)
        return fail("not started", result_);
    ffxCreateContextDescUpscaleVersion version{};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
    version.version = FFX_UPSCALER_VERSION;
    ffxCreateBackendDX12Desc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.header.pNext = &version.header;
    backend.device = dev_;
    ffxCreateContextDescUpscale c{};
    c.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    c.header.pNext = &backend.header;
    // The picture is gamma encoded (non-linear), 8-bit or (an HDR world) float past 1, with no exposure of its own; depth
    // near 0, far 1.
    c.flags = FFX_UPSCALE_ENABLE_AUTO_EXPOSURE | FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE | (hdr ? FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE : 0);
    c.maxRenderSize = {render_w, render_h};
    c.maxUpscaleSize = {output_w, output_h};
    c.fpMessage = message;
    ffxContext context = nullptr;
    const ffxReturnCode_t r = F(functions_).CreateContext(&context, &c.header, nullptr);
    if (r != FFX_API_RETURN_OK || !context)
        return fail("AMD's loader could not make FSR", r);
    context_ = context;
    // AMD's advice: effects at most 0.9 reactive (the mask goes to 1 where an effect changed the picture fully).
    float reactive = 0.9f;
    ffxConfigureDescUpscaleKeyValue key{};
    key.header.type = FFX_API_CONFIGURE_DESC_TYPE_UPSCALE_KEYVALUE;
    key.key = FFX_API_CONFIGURE_UPSCALE_KEY_FREACTIVENESSSCALE;
    key.ptr = &reactive;
    F(functions_).Configure(&context_, &key.header);
    ffxQueryGetProviderVersion provider{};
    provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    version_ = F(functions_).Query(&context_, &provider.header) == FFX_API_RETURN_OK && provider.versionName ? provider.versionName : "?";
    mode_ = mode;
    hdr_ = hdr;
    render_w_ = render_w, render_h_ = render_h, output_w_ = output_w, output_h_ = output_h;
    result_ = r;
    last_.QuadPart = 0;
    return true;
}

bool Fsr::evaluate(ID3D12GraphicsCommandList *list, const Inputs &in) {
    if (!context_)
        return false;
    const float ms = since(last_);
    ffxDispatchDescUpscale d{};
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    d.commandList = list;
    d.color = ffxApiGetResourceDX12(in.colour, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.depth = ffxApiGetResourceDX12(in.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.motionVectors = ffxApiGetResourceDX12(in.motion, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.reactive = ffxApiGetResourceDX12(in.bias, FFX_API_RESOURCE_STATE_COMPUTE_READ);   // (null: none)
    d.output = ffxApiGetResourceDX12(in.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    d.jitterOffset = {in.jitter_x, in.jitter_y};
    d.motionVectorScale = {1.f, 1.f};   // our vectors are already in render pixels
    d.renderSize = {in.render_w, in.render_h};
    d.upscaleSize = {output_w_, output_h_};
    d.enableSharpening = false;   // (the renderer sharpens after, native.sharpen)
    d.frameTimeDelta = ms;
    d.preExposure = 1.f;
    d.reset = in.reset;
    // The camera from the slot's projection (row vectors: _22 the height of view's cotangent, _33 and _43 the depth
    // range's), or plain values where it is not a perspective one.
    d.cameraNear = 0.1f, d.cameraFar = 1000.f, d.cameraFovAngleVertical = 1.f;
    if (const float *p = in.projection; p && p[5] > 0.f && projection_range(p, d.cameraNear, d.cameraFar))
        d.cameraFovAngleVertical = 2.f * std::atan(1.f / p[5]);
    d.viewSpaceToMetersFactor = 1.f;
    d.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
    const ffxReturnCode_t r = F(functions_).Dispatch(&context_, &d.header);
    result_ = r;   // the caller logs a change (an evaluate runs every frame)
    return r == FFX_API_RETURN_OK;
}

unsigned long long Fsr::memory() {
    if (!context_)
        return 0;
    FfxApiEffectMemoryUsage usage{};
    ffxQueryDescUpscaleGetGPUMemoryUsage q{};
    q.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GPU_MEMORY_USAGE;
    q.gpuMemoryUsageUpscaler = &usage;
    return F(functions_).Query(&context_, &q.header) == FFX_API_RETURN_OK ? usage.totalUsageInBytes : 0;
}

void Fsr::release() {
    if (context_)
        F(functions_).DestroyContext(&context_, nullptr);
    context_ = nullptr;
    version_ = "";
    mode_ = render_w_ = render_h_ = output_w_ = output_h_ = 0;
}

void Fsr::shutdown() {
    release();
    unload_loader(module_, functions_);
}

bool FsrFg::fail(const char *what, unsigned result) {
    result_ = result;
    snprintf(why_text_, sizeof why_text_, "%s (%u)", what, result);
    if (log_) {
        fprintf(log_, "fg: AMD's %s\n", why_text_);
        fflush(log_);
    }
    return false;
}

bool FsrFg::start(ID3D12Device *dev, const wchar_t *folder, FILE *log) {
    log_ = g_log = log;
    dev_ = dev;
    unsigned error = 0;
    if (!load_loader(folder, module_, functions_, error)) {
        shutdown();
        return fail(error ? "amd_fidelityfx_loader_dx12.dll is not beside the helper" : "loader lacks the FidelityFX API", error);
    }
    most_ = 1;
    return true;
}

bool FsrFg::create(ID3D12GraphicsCommandList *, unsigned width, unsigned height, unsigned format, unsigned render_w,
                   unsigned render_h) {
    if (!functions_)
        return fail("not started", result_);
    ffxCreateContextDescFrameGenerationVersion version{};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
    version.version = FFX_FRAMEGENERATION_VERSION;
    ffxCreateBackendDX12Desc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.header.pNext = &version.header;
    backend.device = dev_;
    ffxCreateContextDescFrameGeneration c{};
    c.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    c.header.pNext = &backend.header;
    // Motion at the render size, unshifted; depth near 0, far 1; HDR with an HDR world's floats (gamma encoded, past 1); on
    // our own list (no async queue of AMD's).
    format_ = format;
    hdr_ = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    c.flags = hdr_ ? FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE : 0;
    c.displaySize = {width, height};
    c.maxRenderSize = {render_w, render_h};
    c.backBufferFormat = ffxApiGetSurfaceFormatDX12(DXGI_FORMAT(format));
    // native.fsr_framegen (XI12_FSR_FG at the helper's start, e.g. "3.1"): the newest of the loader's versions for this card
    // whose name starts so, in place of its own pick (on a Radeon RX 9000 its machine-learned one). None: its own pick.
    ffxOverrideVersion pick{};
    pick.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    char wanted[16] = "";
    const DWORD wanted_length = GetEnvironmentVariableA("XI12_FSR_FG", wanted, sizeof wanted);
    if (wanted_length > 0 && wanted_length < sizeof wanted) {
        uint64_t ids[16]{}, count = 16;
        const char *names[16]{};
        ffxQueryDescGetVersions q{};
        q.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
        q.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
        q.device = dev_;
        q.outputCount = &count;
        q.versionIds = ids;
        q.versionNames = names;
        const bool listed = F(functions_).Query(nullptr, &q.header) == FFX_API_RETURN_OK;
        unsigned best[3] = {};
        const char *chosen = nullptr;
        std::string all;
        for (uint64_t k = 0; listed && k < count && k < 16; ++k) {
            if (!names[k])
                continue;
            all += all.empty() ? names[k] : std::string(", ") + names[k];
            unsigned v[3] = {};
            sscanf_s(names[k], "%u.%u.%u", &v[0], &v[1], &v[2]);
            if (strncmp(names[k], wanted, wanted_length) == 0 && (!chosen || std::lexicographical_compare(best, best + 3, v, v + 3)))
                pick.versionId = ids[k], best[0] = v[0], best[1] = v[1], best[2] = v[2], chosen = names[k];
        }
        if (chosen)
            version.header.pNext = &pick.header;
        if (log_) {
            fprintf(log_, "fsr: frame generation versions for this card: %s; native.fsr_framegen %s: %s%s\n",
                    all.empty() ? "none listed" : all.c_str(), wanted, chosen ? "taking " : "none matches, AMD's loader picks",
                    chosen ? chosen : "");
            fflush(log_);
        }
    }
    ffxContext context = nullptr;
    const ffxReturnCode_t r = F(functions_).CreateContext(&context, &c.header, nullptr);
    if (r != FFX_API_RETURN_OK || !context)
        return fail("loader could not make frame generation (is amd_fidelityfx_framegeneration_dx12.dll beside it?)", r);
    context_ = context;
    ffxQueryGetProviderVersion provider{};
    provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    version_ = F(functions_).Query(&context_, &provider.header) == FFX_API_RETURN_OK && provider.versionName ? provider.versionName : "?";
    width_ = width, height_ = height, render_w_ = render_w, render_h_ = render_h;
    frame_ = 0;
    last_.QuadPart = 0;
    result_ = r;
    return true;
}

bool FsrFg::evaluate(ID3D12GraphicsCommandList *list, ID3D12Resource *picture, ID3D12Resource *motion, ID3D12Resource *depth,
                     ID3D12Resource *between, const Camera &camera, float jitter_x, float jitter_y, bool reset, unsigned long long,
                     ID3D12Resource *, unsigned, unsigned) {
    if (!context_)
        return false;
    const unsigned long long id = ++frame_;   // (configure, prepare and dispatch share it, or AMD resets)
    ffxConfigureDescFrameGeneration config{};
    config.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    config.frameGenerationEnabled = true;
    config.flags = FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY;   // no swap chain of AMD's: we dispatch and present
    config.frameID = id;
    ffxReturnCode_t r = F(functions_).Configure(&context_, &config.header);
    if (r == FFX_API_RETURN_OK) {
        ffxDispatchDescFrameGenerationPrepareV2 p{};
        p.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
        p.frameID = id;
        p.commandList = list;
        p.renderSize = {render_w_, render_h_};
        p.jitterOffset = {jitter_x, jitter_y};
        p.motionVectorScale = {1.f, 1.f};   // our vectors are already in render pixels
        p.frameTimeDelta = since(last_);
        p.reset = reset;
        p.cameraNear = camera.near_plane > 0.f ? camera.near_plane : 0.1f;
        p.cameraFar = camera.far_plane > p.cameraNear ? camera.far_plane : 1000.f;
        p.cameraFovAngleVertical = camera.fov > 0.f ? camera.fov : 1.f;
        p.viewSpaceToMetersFactor = 1.f;
        p.depth = ffxApiGetResourceDX12(depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        p.motionVectors = ffxApiGetResourceDX12(motion, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        for (unsigned k = 0; k < 3; ++k)
            p.cameraPosition[k] = camera.position[k], p.cameraUp[k] = camera.up[k], p.cameraRight[k] = camera.right[k],
            p.cameraForward[k] = camera.forward[k];
        r = F(functions_).Dispatch(&context_, &p.header);
    }
    if (r == FFX_API_RETURN_OK) {
        ffxDispatchDescFrameGeneration d{};
        d.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION;
        d.commandList = list;
        d.presentColor = ffxApiGetResourceDX12(picture, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        d.outputs[0] = ffxApiGetResourceDX12(between, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        d.numGeneratedFrames = 1;
        d.reset = reset;
        d.backbufferTransferFunction = FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;   // (our picture is gamma encoded)
        d.frameID = id;   // (generationRect left empty: the whole picture)
        r = F(functions_).Dispatch(&context_, &d.header);
    }
    result_ = r;   // the caller logs a change (an evaluate runs every frame)
    return r == FFX_API_RETURN_OK;
}

unsigned long long FsrFg::memory() {
    if (!context_)
        return 0;
    FfxApiEffectMemoryUsage usage{};
    ffxQueryDescFrameGenerationGetGPUMemoryUsage q{};
    q.header.type = FFX_API_QUERY_DESC_TYPE_FRAMEGENERATION_GPU_MEMORY_USAGE;
    q.gpuMemoryUsageFrameGeneration = &usage;
    return F(functions_).Query(&context_, &q.header) == FFX_API_RETURN_OK ? usage.totalUsageInBytes : 0;
}

void FsrFg::release() {
    if (context_)
        F(functions_).DestroyContext(&context_, nullptr);
    context_ = nullptr;
    version_ = "";
    width_ = height_ = render_w_ = render_h_ = 0;
}

void FsrFg::shutdown() {
    release();
    unload_loader(module_, functions_);
}

#ifdef XI12_FFX_REGEN
bool FsrRegen::fail(const char *what, unsigned result) {
    result_ = result;
    snprintf(why_text_, sizeof why_text_, "%s (%u)", what, result);
    why_ = why_text_;
    if (log_)
        fprintf(log_, "regen: %s\n", why_text_), fflush(log_);
    return false;
}

bool FsrRegen::start(ID3D12Device *dev, const wchar_t *folder, FILE *log) {
    log_ = g_log = log;
    dev_ = dev;
    unsigned error = 0;
    if (!load_loader(folder, module_, functions_, error)) {
        shutdown();
        return fail(error ? "AMD's amd_fidelityfx_loader_dx12.dll is not beside the helper" : "AMD's loader lacks the FidelityFX API", error);
    }
    why_ = "started";
    return true;
}

bool FsrRegen::available() {
    if (available_ < 0 && functions_) {
        uint64_t count = 0;
        ffxQueryDescGetVersions q{};
        q.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
        q.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_DENOISER;
        q.device = dev_;
        q.outputCount = &count;
        const ffxReturnCode_t r = F(functions_).Query(nullptr, &q.header);
        available_ = r == FFX_API_RETURN_OK && count > 0;
        if (!available_)
            fail("AMD's loader has no Ray Regeneration for this card (it needs a Radeon RX 9000 or newer, Windows 11 and "
                 "amd_fidelityfx_denoiser_dx12.dll beside the helper)", r);
    }
    return available_ > 0;
}

bool FsrRegen::create(unsigned render_w, unsigned render_h) {
    if (!functions_)
        return fail("not started", result_);
    if (!available())
        return false;
    ffxCreateBackendDX12Desc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = dev_;
    ffxCreateContextDescDenoiser c{};
    c.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_DENOISER;
    c.header.pNext = &backend.header;
    c.version = FFX_DENOISER_VERSION;
    c.maxRenderSize = {render_w, render_h};
    c.signalFlags = FFX_DENOISER_SIGNAL_INDIRECT_DIFFUSE;
    ffxContext context = nullptr;
    const ffxReturnCode_t r = F(functions_).CreateContext(&context, &c.header, nullptr);
    if (r != FFX_API_RETURN_OK || !context)
        return fail("AMD's loader could not make Ray Regeneration", r);
    context_ = context;
    width_ = render_w, height_ = render_h;
    frame_ = 0;
    result_ = r;
    why_ = "in use";
    return true;
}

bool FsrRegen::evaluate(ID3D12GraphicsCommandList *list, const Inputs &in) {
    if (!context_)
        return false;
    ffxDispatchDescDenoiserIndirectDiffuse signal{};
    signal.header.type = FFX_API_DISPATCH_DESC_TYPE_DENOISER_INDIRECT_DIFFUSE;
    signal.signal.input = ffxApiGetResourceDX12(in.signal, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    signal.signal.output = ffxApiGetResourceDX12(in.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    ffxDispatchDescDenoiser d{};
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_DENOISER;
    d.header.pNext = &signal.header;
    d.commandList = list;
    d.linearDepth = ffxApiGetResourceDX12(in.depth, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    d.motionVectors = ffxApiGetResourceDX12(in.motion, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.normals = ffxApiGetResourceDX12(in.normals, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    d.diffuseAlbedo = ffxApiGetResourceDX12(in.albedo, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    // Ours are previous less current in render pixels (AMD's: in UV), with no depth change of their own (b: none).
    d.motionVectorScale = {1.f / float(in.render_w), 1.f / float(in.render_h), 0.f};
    d.jitterOffsets = {in.jitter_x, in.jitter_y};
    d.cameraPositionDelta = {in.camera_delta[0], in.camera_delta[1], in.camera_delta[2]};
    std::memcpy(&d.view, in.view, sizeof d.view);   // (both row vectors, rows stored in order: as AMD's)
    std::memcpy(&d.projection, in.projection, sizeof d.projection);
    d.linearDepthBounds = {0.f, 1e6f};   // (a pixel not ours is written far beyond: passed through)
    d.renderSize = {in.render_w, in.render_h};
    if (in.reset)
        frame_ += 2;   // (any step but one is a new start to AMD; the flag says so too)
    d.frameIndex = uint32_t(++frame_);
    d.flags = FFX_DENOISER_DISPATCH_NON_ENCODED_ALBEDO | (in.reset ? FFX_DENOISER_DISPATCH_RESET : 0u);
    const ffxReturnCode_t r = F(functions_).Dispatch(&context_, &d.header);
    result_ = r;
    return r == FFX_API_RETURN_OK;
}

unsigned long long FsrRegen::memory() {
    if (!context_)
        return 0;
    FfxApiEffectMemoryUsage usage{};
    ffxQueryDescDenoiserGetGPUMemoryUsage q{};
    q.header.type = FFX_API_QUERY_DESC_TYPE_DENOISER_GPU_MEMORY_USAGE;
    q.gpuMemoryUsage = &usage;
    return F(functions_).Query(&context_, &q.header) == FFX_API_RETURN_OK ? usage.totalUsageInBytes : 0;
}

void FsrRegen::release() {
    if (context_)
        F(functions_).DestroyContext(&context_, nullptr);
    context_ = nullptr;
    width_ = height_ = 0;
}

void FsrRegen::shutdown() {
    release();
    unload_loader(module_, functions_);
    available_ = -1;
    why_ = "not started";
}
#endif
}
