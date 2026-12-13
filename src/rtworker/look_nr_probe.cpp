// DLSS 5 on one saved picture, without the game (look_nr.hpp's nr_probe): a developer's tool, built into the helper only
// with -DXIRIS_NR_PROBE=ON (it reads and writes PNGs through Windows' codecs, which a shipped helper has no use for).
#include "look_nr.hpp"
#include <nvsdk_ngx.h>
#include <dxgi1_6.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>
using Microsoft::WRL::ComPtr;

namespace xi12::look {
namespace {
struct Gpu {
    ComPtr<ID3D12Device> dev;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    uint64_t value = 0;
    void run() {
        list->Close();
        ID3D12CommandList *lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        queue->Signal(fence.Get(), ++value);
        fence->SetEventOnCompletion(value, event);
        WaitForSingleObject(event, INFINITE);
        alloc->Reset();
        list->Reset(alloc.Get(), nullptr);
    }
};
ComPtr<ID3D12Resource> texture(ID3D12Device *dev, DXGI_FORMAT f, UINT w, UINT h, D3D12_RESOURCE_FLAGS flags) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w;
    d.Height = h;
    d.DepthOrArraySize = d.MipLevels = 1;
    d.Format = f;
    d.SampleDesc.Count = 1;
    d.Flags = flags;
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    ComPtr<ID3D12Resource> r;
    dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r));
    return r;
}
ComPtr<ID3D12Resource> buffer(ID3D12Device *dev, D3D12_HEAP_TYPE type, UINT64 size) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = d.DepthOrArraySize = d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    const D3D12_HEAP_PROPERTIES heap{type};
    ComPtr<ID3D12Resource> r;
    dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d,
                                 type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST,
                                 nullptr, IID_PPV_ARGS(&r));
    return r;
}
void barrier(ID3D12GraphicsCommandList *l, ID3D12Resource *r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    D3D12_RESOURCE_BARRIER x{};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
    l->ResourceBarrier(1, &x);
}
// A picture file through Windows' own codecs, as 8-bit BGRA.
bool load(const wchar_t *path, std::vector<uint8_t> &pixels, UINT &w, UINT &h) {
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> convert;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&convert)) ||
        FAILED(convert->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(convert->GetSize(&w, &h)))
        return false;
    pixels.resize(size_t(w) * h * 4);
    return SUCCEEDED(convert->CopyPixels(nullptr, w * 4, UINT(pixels.size()), pixels.data()));
}
bool save(const wchar_t *path, const std::vector<uint8_t> &bgra, UINT w, UINT h) {
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path, GENERIC_WRITE)) ||
        FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) || FAILED(encoder->CreateNewFrame(&frame, nullptr)) ||
        FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(w, h)))
        return false;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&format)) || format != GUID_WICPixelFormat32bppBGRA)
        return false;
    return SUCCEEDED(frame->WritePixels(h, w * 4, UINT(bgra.size()), const_cast<BYTE *>(bgra.data()))) && SUCCEEDED(frame->Commit()) &&
           SUCCEEDED(encoder->Commit());
}
}

int nr_probe(int argc, wchar_t **argv) {
    if (argc < 4) {
        printf("xiris-helper.exe --nr-probe IN.png OUT.png [key=value ...]\n");
        return 2;
    }
    NrControls controls;
    unsigned preset = 0;
    int frames = 8;
    float amount = 1.f;
    std::wstring mask_path, folder;
    struct Extra { wchar_t kind; std::string name; double value; };
    std::vector<Extra> extras;   // any NGX parameter by its name: f:NAME=1.5, i:NAME=1, u:NAME=2 (set once; the map keeps them)
    wchar_t own[MAX_PATH];
    GetModuleFileNameW(nullptr, own, MAX_PATH);
    if (wchar_t *slash = wcsrchr(own, L'\\'))
        *slash = 0;
    folder = own;
    for (int i = 4; i < argc; ++i) {
        const std::wstring a = argv[i];
        const size_t eq = a.find(L'=');
        if (eq == std::wstring::npos)
            continue;
        const std::wstring key = a.substr(0, eq), value = a.substr(eq + 1);
        const float f = float(_wtof(value.c_str()));
        if (key.size() > 2 && key[1] == L':' && wcschr(L"fiu", key[0])) extras.push_back({key[0], std::string(key.begin() + 2, key.end()), _wtof(value.c_str())});
        else if (key == L"intensity") controls.intensity = f;
        else if (key == L"tone") controls.tone = f;
        else if (key == L"structure") controls.structure = f;
        else if (key == L"skin") controls.skin = f;
        else if (key == L"automask") controls.auto_mask = int(f);
        else if (key == L"blend") controls.blend = int(f);
        else if (key == L"style") controls.style = unsigned(f);
        else if (key == L"preset") preset = unsigned(f);
        else if (key == L"frames") frames = int(f);
        else if (key == L"amount") amount = f;
        else if (key == L"mask") mask_path = value;
        else if (key == L"dir") folder = value;
        else {
            printf("unknown key %ls\n", key.c_str());
            return 2;
        }
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::vector<uint8_t> pixels, mask_pixels;
    UINT w = 0, h = 0, mw = 0, mh = 0;
    if (!load(argv[2], pixels, w, h)) {
        printf("could not read %ls\n", argv[2]);
        return 2;
    }
    if (!mask_path.empty() && (!load(mask_path.c_str(), mask_pixels, mw, mh) || mw != w || mh != h)) {
        printf("could not read the mask %ls, or it is not the picture's size\n", mask_path.c_str());
        return 2;
    }
    Gpu g;
    ComPtr<IDXGIFactory4> factory;
    CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    ComPtr<IDXGIAdapter1> best;
    SIZE_T most = 0;
    for (UINT i = 0;; ++i) {   // the card with the most memory of its own
        ComPtr<IDXGIAdapter1> a;
        if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND)
            break;
        DXGI_ADAPTER_DESC1 d{};
        a->GetDesc1(&d);
        if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.DedicatedVideoMemory > most) {
            most = d.DedicatedVideoMemory;
            best = a;
        }
    }
    if (FAILED(D3D12CreateDevice(best.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&g.dev)))) {
        printf("no D3D12 device\n");
        return 2;
    }
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    g.dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&g.queue));
    g.dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g.fence));
    g.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g.alloc));
    g.dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g.alloc.Get(), nullptr, IID_PPV_ARGS(&g.list));

    Ngx ngx;
    Nr nr;
    const wchar_t *folders[] = {folder.c_str()};
    printf("nr probe: NVIDIA's DLLs searched in %ls\n", folder.c_str());
    const bool ngx_ok = ngx.init(g.dev.Get(), folders, 1, stdout, true);
    const bool started = ngx_ok && nr.start(ngx);
    printf("1. NGX start and DLSS 5 available: %s, %s\n", started ? "yes" : "no", ngx_ok ? nr.why() : ngx.why());
    if (!started) {
        ngx.shutdown(g.dev.Get());
        return 3;
    }
    {   // what NVIDIA's own map holds before we set anything (its defaults, where it has them), then the extras
        NVSDK_NGX_Parameter *p = static_cast<NVSDK_NGX_Parameter *>(nr.params());
        for (const char *name : {"DLSSNR.Intensity", "DLSSNR.LocalToneStrength", "DLSSNR.LocalStructureStrength", "DLSSNR.SkinStructureStrength",
                                 "DLSSNR.ScalingRatio"}) {
            float v = -999.f;
            const NVSDK_NGX_Result r = NVSDK_NGX_Parameter_GetF(p, name, &v);
            printf("   default %s: %g (0x%08X)\n", name, v, unsigned(r));
        }
        for (const char *name : {"DLSSNR.UseAutoMask", "DLSSNR.MaskBlendMode", "DLSSNR.Style", "DLSSNR.Hint.Render.Preset", "DLSSNR.Enabled"}) {
            int v = -999;
            const NVSDK_NGX_Result r = NVSDK_NGX_Parameter_GetI(p, name, &v);
            printf("   default %s: %d (0x%08X)\n", name, v, unsigned(r));
        }
        for (const Extra &e : extras) {
            if (e.kind == L'f') NVSDK_NGX_Parameter_SetF(p, e.name.c_str(), float(e.value));
            else if (e.kind == L'i') NVSDK_NGX_Parameter_SetI(p, e.name.c_str(), int(e.value));
            else NVSDK_NGX_Parameter_SetUI(p, e.name.c_str(), unsigned(e.value));
            printf("   set %s = %g\n", e.name.c_str(), e.value);
        }
    }
    const bool created = nr.create(g.list.Get(), w, h, preset);
    printf("2. DLSS 5 made at %ux%u, network %u: %s, %s\n", w, h, preset, created ? "yes" : "no", nr.why());
    if (!created) {   // (its list is never executed)
        nr.shutdown();
        ngx.shutdown(g.dev.Get());
        return 4;
    }
    g.run();   // the creation's own list, finished before the first evaluate
    auto colour = texture(g.dev.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, w, h, D3D12_RESOURCE_FLAG_NONE);
    auto mask = texture(g.dev.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, w, h, D3D12_RESOURCE_FLAG_NONE);
    auto motion = texture(g.dev.Get(), DXGI_FORMAT_R16G16_FLOAT, w, h, D3D12_RESOURCE_FLAG_NONE);
    auto depth = texture(g.dev.Get(), DXGI_FORMAT_R32_FLOAT, w, h, D3D12_RESOURCE_FLAG_NONE);
    auto out = texture(g.dev.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, w, h, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    const UINT pitch = (w * 4 + 255) & ~255u;
    auto up = buffer(g.dev.Get(), D3D12_HEAP_TYPE_UPLOAD, UINT64(pitch) * h * 4);   // colour, zero motion, depth 0.5, the mask
    auto down = buffer(g.dev.Get(), D3D12_HEAP_TYPE_READBACK, UINT64(pitch) * h);
    uint8_t *u = nullptr;
    up->Map(0, nullptr, reinterpret_cast<void **>(&u));
    for (UINT y = 0; y < h; ++y) {
        memcpy(u + size_t(y) * pitch, &pixels[size_t(y) * w * 4], size_t(w) * 4);
        memset(u + size_t(pitch) * h + size_t(y) * pitch, 0, size_t(w) * 4);
        float *d = reinterpret_cast<float *>(u + size_t(pitch) * h * 2 + size_t(y) * pitch);
        for (UINT x = 0; x < w; ++x)
            d[x] = 0.5f;
        if (!mask_pixels.empty())
            memcpy(u + size_t(pitch) * h * 3 + size_t(y) * pitch, &mask_pixels[size_t(y) * w * 4], size_t(w) * 4);
    }
    up->Unmap(0, nullptr);
    const auto upload = [&](ID3D12Resource *dst, DXGI_FORMAT f, UINT64 offset) {
        D3D12_TEXTURE_COPY_LOCATION s{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        s.PlacedFootprint.Offset = offset;
        s.PlacedFootprint.Footprint = {f, w, h, 1, pitch};
        D3D12_TEXTURE_COPY_LOCATION d{dst, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        barrier(g.list.Get(), dst, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        g.list->CopyTextureRegion(&d, 0, 0, 0, &s, nullptr);
        barrier(g.list.Get(), dst, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    };
    upload(colour.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, 0);
    upload(motion.Get(), DXGI_FORMAT_R16G16_FLOAT, UINT64(pitch) * h);   // 4 bytes a pixel, like the colour
    upload(depth.Get(), DXGI_FORMAT_R32_FLOAT, UINT64(pitch) * h * 2);
    upload(mask.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, UINT64(pitch) * h * 3);
    g.run();
    const auto reading = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    ID3D12Resource *const mask_in = mask_pixels.empty() ? nullptr : mask.Get();
    bool evaluated = true;
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    double ms = 0;
    for (int i = 0; i < frames && evaluated; ++i) {
        for (ID3D12Resource *r : {colour.Get(), motion.Get(), depth.Get(), mask.Get()})
            barrier(g.list.Get(), r, D3D12_RESOURCE_STATE_COMMON, reading);
        barrier(g.list.Get(), out.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        evaluated = nr.evaluate(g.list.Get(), colour.Get(), motion.Get(), depth.Get(), out.Get(), mask_in, w, h, i == 0, controls);
        for (ID3D12Resource *r : {colour.Get(), motion.Get(), depth.Get(), mask.Get()})
            barrier(g.list.Get(), r, reading, D3D12_RESOURCE_STATE_COMMON);
        barrier(g.list.Get(), out.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
        QueryPerformanceCounter(&t0);
        g.run();
        QueryPerformanceCounter(&t1);
        if (i)
            ms += double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart);
    }
    printf("3. %d evaluates: %s, %s; about %.2f ms each after the first (one at a time, waited for)\n", frames,
           evaluated ? "yes" : "no", nr.why(), frames > 1 ? ms / (frames - 1) : 0.0);
    if (!evaluated) {
        nr.shutdown();
        ngx.shutdown(g.dev.Get());
        return 5;
    }
    D3D12_TEXTURE_COPY_LOCATION s{out.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION d{down.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    d.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, w, h, 1, pitch};
    barrier(g.list.Get(), out.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    g.list->CopyTextureRegion(&d, 0, 0, 0, &s, nullptr);
    barrier(g.list.Get(), out.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    g.run();
    const uint8_t *r = nullptr;
    down->Map(0, nullptr, reinterpret_cast<void **>(const_cast<uint8_t **>(&r)));
    std::vector<uint8_t> written(size_t(w) * h * 4);
    double diff = 0;
    size_t changed = 0;
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) {
            const uint8_t *a = &pixels[(size_t(y) * w + x) * 4];   // BGRA in
            const uint8_t *b = r + size_t(y) * pitch + x * 4;        // RGBA out
            uint8_t *o = &written[(size_t(y) * w + x) * 4];          // BGRA written: in + amount x (out - in)
            int e = 0;
            for (int k = 0; k < 3; ++k) {
                const int in = a[k], nr_value = b[2 - k];
                e += abs(in - nr_value);
                const float v = float(in) + amount * float(nr_value - in);
                o[k] = uint8_t(v < 0 ? 0 : v > 255 ? 255 : v + 0.5f);
            }
            o[3] = 255;
            diff += e;
            changed += e > 6;
        }
    down->Unmap(0, nullptr);
    printf("4. the picture after DLSS 5: mean change %.2f of 765 a pixel, %.1f %% of pixels changed by more than 2 steps a channel\n",
           diff / (double(w) * h), 100.0 * double(changed) / (double(w) * h));
    printf("   written to %ls: %s\n", argv[3], save(argv[3], written, w, h) ? "yes" : "no");
    nr.shutdown();
    ngx.shutdown(g.dev.Get());
    return changed ? 0 : 6;
}
}
