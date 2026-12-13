// Offline: the real look helper driven by the renderer's own link code (src/native/look_link.cpp) on
// this process's own D3D12 device, no game. Proves the round trip (exact pixels, the marked corner, new generations)
// and that no failure can hang the queue: the helper killed with a wait queued, a helper that stops answering, a
// helper that only idles, a stand-in helper that never opens the fences (so only the link's own release can free the
// queue), a missing file, a wrong version, the owner ending without a goodbye while its helper is frozen.
// With --nvidia <folder of nvngx_dlss.dll>, also DLSS (DLAA and Performance): made before its pictures
// are acknowledged, then frames through it, and the sun check view kept free of it. --gbv: the debug
// layer with GPU-based validation in the helper. --golden-write <folder>: the reference pictures written there (tests
// 12 to 16's sun frames drawn as the picture, without our own sun light; test 27's whole look); --golden <folder>:
// compared byte for byte with an earlier build's (a change that must leave the picture alone). --whole-look: test 27
// alone (with --golden, the quick check of the whole look).
// Usage: look-helper-tests <xiris-helper.exe> [--debug | --gbv] [--nvidia <folder>] [--golden[-write] <folder>]
//        [--whole-look] [--light N (with --owner-child: the light's parts opened at its start, look::Early*)]
#include "look_link.hpp"
#include "../src/rtworker/look_open.hpp"
#include "../src/rtworker/mirror.hpp"
#include <DirectXPackedVector.h>
#include <dxgi1_6.h>
#include <share.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
using Microsoft::WRL::ComPtr;
using xi12::native::LookLink;
namespace look = xi12::look;

namespace xi12 {
static int g_stopped_lines = 0, g_log_lines = 0, g_debug_lines = 0;
static bool g_quiet = false;   // the owner child's stdout carries only its helper's process id
void log(const char *fmt, ...) {
    char line[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    ++g_log_lines;
    if (std::strstr(line, "look helper stopped:"))
        ++g_stopped_lines;
    const char *errors = std::strstr(line, "debug errors ");
    if (std::strstr(line, "look helper debug layer:") || (errors && std::atoi(errors + 13) != 0))
        ++g_debug_lines;
    if (!g_quiet)
        printf("  log: %s\n", line);
}
}

namespace {
int g_checks = 0, g_failures = 0;
void check(bool ok, const char *what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        printf("FAIL: %s\n", what);
    }
}
double now_ms() {
    static LARGE_INTEGER f{};
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return double(t.QuadPart) * 1000.0 / double(f.QuadPart);
}

constexpr unsigned kRing = 4;
struct Gpu {
    ComPtr<ID3D12Device> dev;
    ComPtr<ID3D12InfoQueue> info;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    HANDLE event = nullptr;
    uint64_t value = 0;
    ComPtr<ID3D12CommandAllocator> alloc[kRing];
    ComPtr<ID3D12GraphicsCommandList> list[kRing];
    uint64_t alloc_value[kRing]{};
    unsigned next = 0;
    LookLink *link = nullptr;

    bool init(bool debug) {
        if (debug) {
            ComPtr<ID3D12Debug> d;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&d))))
                d->EnableDebugLayer();
        }
        ComPtr<IDXGIFactory4> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
            return false;
        ComPtr<IDXGIAdapter1> best;
        SIZE_T most = 0;
        for (UINT i = 0;; ++i) {   // the renderer's choice: the hardware adapter with the most video memory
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
        if (FAILED(D3D12CreateDevice(best.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev))))
            return false;
        if (debug && SUCCEEDED(dev.As(&info)))
            info->SetMessageCountLimit(4096);
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
        dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        for (unsigned i = 0; i < kRing; ++i) {
            dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc[i]));
            dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc[i].Get(), nullptr, IID_PPV_ARGS(&list[i]));
            list[i]->Close();
        }
        return queue && fence && event;
    }
    void wait(uint64_t v) { LookLink::wait(link, fence.Get(), event, v); }
    ID3D12GraphicsCommandList *open() {
        const unsigned i = next++ % kRing;
        wait(alloc_value[i]);
        alloc[i]->Reset();
        list[i]->Reset(alloc[i].Get(), nullptr);
        cur = i;
        return list[i].Get();
    }
    uint64_t submit() {
        list[cur]->Close();
        ID3D12CommandList *lists[] = {list[cur].Get()};
        queue->ExecuteCommandLists(1, lists);
        queue->Signal(fence.Get(), ++value);
        alloc_value[cur] = value;
        return value;
    }
    UINT64 errors() const {
        if (!info)
            return 0;
        UINT64 n = 0;
        for (UINT64 i = 0, count = info->GetNumStoredMessages(); i < count; ++i) {
            SIZE_T size = 0;
            info->GetMessage(i, nullptr, &size);
            std::vector<char> bytes(size);
            auto *m = reinterpret_cast<D3D12_MESSAGE *>(bytes.data());
            if (SUCCEEDED(info->GetMessage(i, m, &size)) && m->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
                ++n;
                printf("  debug: %.*s\n", int(m->DescriptionByteLength), m->pDescription);
            }
        }
        return n;
    }
    unsigned cur = 0;
};

void barrier(ID3D12GraphicsCommandList *list, ID3D12Resource *r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    list->ResourceBarrier(1, &b);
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

// Round trips of a known pattern through the helper, `depth` frames in flight, each result read back and compared.
struct Trips {
    Gpu &gpu;
    LookLink &link;
    LookLink::Textures tex;
    uint32_t width = 0, height = 0, rwidth = 0, rheight = 0;   // the picture's size, and the result's (Stage 6: bigger)
    UINT pitch = 0, rpitch = 0;
    ComPtr<ID3D12Resource> up[kRing], down[kRing];
    uint64_t frame_value[kRing]{};
    uint32_t frame_seed[kRing]{}, frame_mode[kRing]{};
    bool frame_handed[kRing]{};

    Trips(Gpu &g, LookLink &l) : gpu(g), link(l) {}
    bool generation(uint32_t w, uint32_t h, uint32_t dlss = 0, uint32_t rw = 0, uint32_t rh = 0, uint32_t before = 0) {
        rw = rw ? rw : w, rh = rh ? rh : h;
        look::Generation g{};
        g.colour_format = wide ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
        g.render_width = w, g.result_width = rw;
        g.render_height = h, g.result_height = rh;
        g.result_format = wide ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
        g.dlss = dlss;
        g.sun = sun;
        g.before = before | (upscaler == look::UpscalerFsr ? look::GenerationFsr : 0u) | (wide ? look::GenerationHdr : 0u);
        LookLink::Textures t;
        if (!link.publish(g, t))
            return false;
        // The old generation's textures go only once our queue is past every frame that used them.
        gpu.wait(gpu.value);
        tex = t;
        width = w;
        height = h;
        rwidth = rw;
        rheight = rh;
        pitch = (w * px() + 255) & ~255u;
        rpitch = (rw * px() + 255) & ~255u;
        for (unsigned i = 0; i < kRing; ++i) {
            up[i] = buffer(gpu.dev.Get(), D3D12_HEAP_TYPE_UPLOAD, UINT64(pitch) * h);
            down[i] = buffer(gpu.dev.Get(), D3D12_HEAP_TYPE_READBACK, UINT64(rpitch) * rh);
            frame_value[i] = 0;
        }
        const char *why = nullptr;
        const double t0 = now_ms();
        while (!link.usable(tex.generation, why) && now_ms() - t0 < 15000) {
            link.poll();
            Sleep(1);
        }
        return link.usable(tex.generation, why);
    }
    static void pixel(uint32_t x, uint32_t y, uint32_t seed, uint8_t bgra[4]) {
        bgra[0] = uint8_t(x + seed);
        bgra[1] = uint8_t(y * 3 + seed);
        bgra[2] = uint8_t(x ^ y ^ seed);
        bgra[3] = uint8_t(x * 7 + seed * 5);
    }
    // HDR pictures (`wide`): half floats, red green blue, the pattern's values 0 to 4 (a quarter up to white, the rest above).
    bool wide = false;
    unsigned px() const { return wide ? 8u : 4u; }
    static float bright(uint8_t v) { return v * (4.f / 255.f); }
    // Motion for every pixel of the picture (half floats, in its pixels; zeros as made), written once.
    void motion(uint16_t mx, uint16_t my) {
        const uint16_t v[2] = {mx, my};
        fill(tex.motion.Get(), DXGI_FORMAT_R16G16_FLOAT, v, 4);
    }
    // One value for every pixel of a picture of the drawn size (its pixels `size` bytes each), written once.
    void fill(ID3D12Resource *into, DXGI_FORMAT format, const void *value, unsigned size) {
        const UINT mp = (width * size + 255) & ~255u;
        ComPtr<ID3D12Resource> u = buffer(gpu.dev.Get(), D3D12_HEAP_TYPE_UPLOAD, UINT64(mp) * height);
        uint8_t *p = nullptr;
        u->Map(0, nullptr, reinterpret_cast<void **>(&p));
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x)
                std::memcpy(p + y * mp + x * size, value, size);
        u->Unmap(0, nullptr);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        fp.Footprint = {format, width, height, 1, mp};
        ID3D12GraphicsCommandList *a = gpu.open();
        barrier(a, into, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION src{u.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        src.PlacedFootprint = fp;
        D3D12_TEXTURE_COPY_LOCATION dst{into, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        a->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        barrier(a, into, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        gpu.wait(gpu.submit());
    }
    // One frame: list A (the pattern into colour in), the hand-off, list B (the result to a readback buffer).
    bool frame(uint32_t seed, uint32_t mode, bool expect_handed = true) {
        const unsigned i = seed % kRing;
        if (frame_value[i] && !compare(i))
            return false;
        uint8_t *p = nullptr;
        up[i]->Map(0, nullptr, reinterpret_cast<void **>(&p));
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x)
                if (wide) {
                    uint8_t bgra[4];
                    pixel(x, y, seed, bgra);
                    uint16_t *h = reinterpret_cast<uint16_t *>(p + y * pitch + x * 8);
                    for (unsigned k = 0; k < 4; ++k)
                        h[k] = DirectX::PackedVector::XMConvertFloatToHalf(k < 3 ? bright(bgra[2 - k]) : bgra[3] / 255.f);
                } else
                    pixel(x, y, seed, p + y * pitch + x * 4);
        up[i]->Unmap(0, nullptr);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        fp.Footprint = {wide ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM, width, height, 1, pitch};
        ID3D12GraphicsCommandList *a = gpu.open();
        barrier(a, tex.colour.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION src{up[i].Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        src.PlacedFootprint = fp;
        D3D12_TEXTURE_COPY_LOCATION dst{tex.colour.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        a->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        barrier(a, tex.colour.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        gpu.submit();
        look::Slot slot{};
        slot.mode = mode;
        if (sr) {   // DLSS this frame, with a Halton (2, 3) shift as the renderer gives it
            const auto halton = [](uint32_t i, uint32_t b) { float f = 1, r = 0; for (; i; i /= b) { f /= float(b); r += f * float(i % b); } return r; };
            slot.sr = 1;
            slot.jitter[0] = halton(seed % 32 + 1, 2) - 0.5f;
            slot.jitter[1] = halton(seed % 32 + 1, 3) - 0.5f;
        }
        slot.generation = tex.generation;
        if (nr)   // DLSS 5 this frame, at NVIDIA's own starts with skin detail at 0
            slot.nr = 1, slot.nr_amount = nr_amount, slot.nr_tone = 0.3f, slot.nr_detail = 0.7f, slot.nr_skin = 0.f, slot.nr_look = 0,
            slot.nr_colours = nr_colours, slot.nr_brighten = slot.nr_darken = nr_limit, slot.nr_keep = nr_keep, slot.nr_characters = 1.f,
            slot.nr_effects = nr_effects, slot.nr_sky = nr_sky, slot.nr_flags = nr_flags;
        slot.render_width = width;
        slot.render_height = height;
        if (between) {   // frame generation this frame, with a still camera: no view turn, a perspective of 60 degrees
            slot.between = between;   // (the made frames a job)
            const float y = 1.f / std::tan(3.14159265f / 6), n = 0.1f, f = 1000.f;
            const float p[16] = {y * height / width, 0, 0, 0, 0, y, 0, 0, 0, 0, f / (f - n), 1, 0, 0, -n * f / (f - n), 0};
            for (unsigned k = 0; k < 16; ++k)
                slot.view[k] = slot.previous_view[k] = k % 5 ? 0.f : 1.f;
            std::memcpy(slot.projection, p, sizeof p);
            std::memcpy(slot.previous_projection, p, sizeof p);
            slot.motion_valid = 1;
        }
        const char *why = nullptr;
        link.poll();   // as the renderer does once a frame (it also reports the helper's debug-layer count)
        const bool handed = link.usable(tex.generation, why) && link.hand_off(gpu.queue.Get(), slot, gpu.value + 1);
        ID3D12GraphicsCommandList *b = gpu.open();
        barrier(b, tex.result.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        fp.Footprint = {wide ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM, rwidth, rheight, 1, rpitch};
        D3D12_TEXTURE_COPY_LOCATION rsrc{tex.result.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        D3D12_TEXTURE_COPY_LOCATION rdst{down[i].Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        rdst.PlacedFootprint = fp;
        b->CopyTextureRegion(&rdst, 0, 0, 0, &rsrc, nullptr);
        barrier(b, tex.result.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        frame_value[i] = gpu.submit();
        frame_seed[i] = seed;
        frame_mode[i] = mode;
        frame_sr[i] = sr || nr;   // (either changes the picture: compared as a changed picture still the input's)
        frame_handed[i] = handed;
        return handed == expect_handed;
    }
    bool compare(unsigned i) {
        gpu.wait(frame_value[i]);
        frame_value[i] = 0;
        if (!frame_handed[i])
            return true;
        const uint8_t *p = nullptr;
        // DLSS changes the picture: the picture still the input's (a mean change per pixel well under a picture of noise;
        // the first frame of a generation would be black if DLSS wrote nothing), and the changes counted. Without DLSS
        // (or ngx_expected false: no NVIDIA DLL) the frames are the exact copy.
        const bool ngx = ngx_expected && frame_sr[i];
        size_t changed = 0;
        double change = 0;
        const D3D12_RANGE range{0, SIZE_T(rpitch) * rheight};
        down[i]->Map(0, &range, reinterpret_cast<void **>(const_cast<uint8_t **>(&p)));
        bool ok = true;
        // HDR: the result read as the picture's values (its change on the same 0 to 765 scale as the pattern's bytes), and
        // the pixels above white counted, in and still out.
        for (uint32_t y = 0; y < rheight && wide && ok; ++y)
            for (uint32_t x = 0; x < rwidth && ok; ++x) {
                uint8_t bgra[4];
                pixel(x * width / rwidth, y * height / rheight, frame_seed[i], bgra);
                const uint16_t *h = reinterpret_cast<const uint16_t *>(p + y * rpitch + x * 8);
                float e = 0, in = 0, out = 0;
                for (unsigned k = 0; k < 3; ++k) {
                    const float want = bright(bgra[2 - k]), got = DirectX::PackedVector::XMConvertHalfToFloat(h[k]);
                    e += std::fabs(got - want) * (255.f / 4.f);
                    in = (std::max)(in, want), out = (std::max)(out, got);
                }
                if (!ngx && e > 1.5f) {
                    printf("  pixel (%u, %u) of frame %u: off by %.1f of 765\n", x, y, frame_seed[i], e);
                    ok = false;
                }
                changed += e > 6;
                change += e;
                bright_in += in > 1.05f;
                bright_out += in > 1.05f && out > 1.02f;
            }
        // A result bigger than the picture (DLSS upscaling) is compared with the picture enlarged (nearest).
        for (uint32_t y = 0; y < rheight && ok && !wide; ++y)
            for (uint32_t x = 0; x < rwidth && ok; ++x) {
                uint8_t bgra[4], want[4];
                pixel(x * width / rwidth, y * height / rheight, frame_seed[i], bgra);
                want[0] = bgra[2], want[1] = bgra[1], want[2] = bgra[0], want[3] = bgra[3];
                if (frame_mode[i] == look::ModeMark && x < 64 && y < 64)
                    want[0] = 255, want[1] = 0, want[2] = 255, want[3] = 255;
                const uint8_t *got = p + y * rpitch + x * 4;
                if (ngx) {
                    const int e = std::abs(int(got[0]) - want[0]) + std::abs(int(got[1]) - want[1]) + std::abs(int(got[2]) - want[2]);
                    changed += e > 6;
                    ngx_left += e > 6 && x * 2 < rwidth;
                    change += e;
                } else if (std::memcmp(got, want, 4)) {
                    printf("  pixel (%u, %u) of frame %u: got %u %u %u %u, want %u %u %u %u\n", x, y, frame_seed[i], got[0],
                           got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
                    ok = false;
                }
            }
        const D3D12_RANGE none{0, 0};
        down[i]->Unmap(0, &none);
        if (ngx || wide) {
            const double pixels = double(rwidth) * rheight, mean = change / pixels;
            ngx_changed += changed;
            ngx_mean_max = mean > ngx_mean_max ? mean : ngx_mean_max;
            if (mean > 60) {
                printf("  DLSS frame %u: mean change %.1f of 765\n", frame_seed[i], mean);
                ok = false;
            }
        }
        return ok;
    }
    uint32_t upscaler = look::UpscalerDlss;   // the next generation's upscaler (DLSS or FSR)
    uint32_t sun = 0;                         // ... with the sun pass's inputs (Generation::sun)
    size_t ngx_changed = 0;  // pixels DLSS changed, over the compared frames
    double ngx_mean_max = 0;  // the largest mean change of a DLSS frame
    bool ngx_expected = true;
    uint32_t sr = 0, frame_sr[kRing]{};   // DLSS for the next frames
    uint32_t between = 0;                 // frame generation's made frames a job for the next frames (the generation has them)
    uint32_t nr = 0;                      // DLSS 5 for the next frames (the generation was made for it)
    uint32_t nr_flags = 1;                // ... its mix: near-white lights kept (1), the compare view (2)
    float nr_limit = 1e6f, nr_colours = 1.f;   // ... no limit on brighter or darker, its colours whole (the renderer's starts)
    float nr_effects = 0.5f, nr_sky = 0.5f;    // ... the share of its change the game's effects and the sky take
    float nr_amount = 1.f;                     // ... how far toward its picture (past 1: past it)
    float nr_keep = 0.5f;                      // ... how much of our own broad light is kept
    size_t ngx_left = 0;                  // of ngx_changed, those in the left half of the picture
    size_t bright_in = 0, bright_out = 0; // (wide) pixels above white in the picture, and of them those still above it after
    // Frame generation's `index`th made frame as it is now (all frames done): its mean colour, 0 to 765 a pixel.
    bool read_between(double &mean, unsigned index = 0) {
        ID3D12Resource *made = tex.made(index);
        if (!made)
            return false;
        gpu.wait(gpu.value);
        ComPtr<ID3D12Resource> d = buffer(gpu.dev.Get(), D3D12_HEAP_TYPE_READBACK, UINT64(rpitch) * rheight);
        ID3D12GraphicsCommandList *b = gpu.open();
        barrier(b, made, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        fp.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, rwidth, rheight, 1, rpitch};
        D3D12_TEXTURE_COPY_LOCATION src{made, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        D3D12_TEXTURE_COPY_LOCATION dst{d.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        dst.PlacedFootprint = fp;
        b->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        barrier(b, made, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        gpu.wait(gpu.submit());
        const uint8_t *p = nullptr;
        const D3D12_RANGE range{0, SIZE_T(rpitch) * rheight}, none{0, 0};
        if (FAILED(d->Map(0, &range, reinterpret_cast<void **>(const_cast<uint8_t **>(&p)))))
            return false;
        double sum = 0;
        for (uint32_t y = 0; y < rheight; ++y)
            for (uint32_t x = 0; x < rwidth; ++x)
                sum += double(p[y * rpitch + x * 4]) + p[y * rpitch + x * 4 + 1] + p[y * rpitch + x * 4 + 2];
        d->Unmap(0, &none);
        mean = sum / (double(rwidth) * rheight);
        return true;
    }
    // The skip buffer's two words as they are now (all frames done): NVIDIA's "do not show" and "no evaluate this job".
    bool read_skip(uint32_t (&words)[2]) {
        ID3D12Resource *skip = link.fg_skip();
        if (!skip)
            return false;
        gpu.wait(gpu.value);
        ComPtr<ID3D12Resource> d = buffer(gpu.dev.Get(), D3D12_HEAP_TYPE_READBACK, 256);
        ID3D12GraphicsCommandList *b = gpu.open();
        b->CopyBufferRegion(d.Get(), 0, skip, 0, 8);
        gpu.wait(gpu.submit());
        const uint32_t *p = nullptr;
        const D3D12_RANGE range{0, 8}, none{0, 0};
        if (FAILED(d->Map(0, &range, reinterpret_cast<void **>(const_cast<uint32_t **>(&p)))))
            return false;
        words[0] = p[0], words[1] = p[1];
        d->Unmap(0, &none);
        return true;
    }
    bool drain() {
        bool ok = true;
        for (unsigned i = 0; i < kRing; ++i)
            if (frame_value[i])
                ok = compare(i) && ok;
        return ok;
    }
};

bool wait_ready(LookLink &link, double limit_ms) {
    const double t0 = now_ms();
    while (link.state() == LookLink::Starting && now_ms() - t0 < limit_ms) {
        link.poll();
        Sleep(1);
    }
    return link.state() == LookLink::Ready;
}

std::wstring g_exe;
unsigned g_debug = 0;
std::wstring g_nvidia_dir;
uint32_t g_light_early = look::EarlyAll;   // --light N: the parts of the light an --owner-child helper opens at its start
// AMD's DLLs beside the helper under test (scripts\Build.ps1 copies them there from AMD's SDK): the FSR test runs.
bool fsr_beside_helper() {
    const size_t slash = g_exe.find_last_of(L"\\/");
    const std::wstring dir = slash == std::wstring::npos ? L"." : g_exe.substr(0, slash);
    for (const wchar_t *file : {L"\\amd_fidelityfx_loader_dx12.dll", L"\\amd_fidelityfx_upscaler_dx12.dll"})
        if (GetFileAttributesW((dir + file).c_str()) == INVALID_FILE_ATTRIBUTES)
            return false;
    return true;
}
// --golden-write <folder> / --golden <folder>: each picture of the reference set (tests 12 to 16's sun frames drawn as
// the picture, test 27's whole look) written there by name, or compared byte for byte with what an earlier build wrote
// there (a change that must leave the picture alone). The pictures written or compared, those that differ and their
// bytes, those missing (no file, or another size), and the names reached (the reference's others are reported).
std::wstring g_golden;
bool g_golden_write = false;
bool g_whole_look = false;   // --whole-look: test 27 alone (and only its part of the reference)
unsigned g_golden_frames = 0, g_golden_differ = 0, g_golden_missing = 0;
uint64_t g_golden_bytes = 0;
std::vector<std::wstring> g_golden_names;
// One picture of the reference, `name`, in parts in order (so a big one need not be in memory at once).
class Golden {
  public:
    // `texel`, `width`: its texels' size in bytes and its width (0: not a picture), for the first difference's place.
    explicit Golden(const std::wstring &name, uint32_t texel = 0, uint32_t width = 0) : name_(name), texel_(texel), width_(width) {
        if (!g_golden.empty())
            file_ = _wfopen((g_golden + L"\\" + name).c_str(), g_golden_write ? L"wb" : L"rb");
        ok_ = file_ != nullptr;
    }
    Golden(const Golden &) = delete;
    void add(const void *data, size_t size) {
        if (!ok_)
            return;
        const uint8_t *p = static_cast<const uint8_t *>(data);
        if (g_golden_write) {
            ok_ = std::fwrite(p, 1, size, file_) == size;
            return;
        }
        want_.resize(size);
        ok_ = std::fread(want_.data(), 1, size, file_) == size;
        if (ok_ && std::memcmp(p, want_.data(), size))
            for (size_t i = 0; i < size; ++i)
                if (p[i] != want_[i] && !differ_++)
                    first_ = at_ + i;
        at_ += size;
    }
    ~Golden() {
        if (g_golden.empty())
            return;
        if (ok_ && !g_golden_write && std::fgetc(file_) != EOF)
            ok_ = false;   // the reference's is larger
        if (file_)
            std::fclose(file_);
        ++g_golden_frames;
        g_golden_names.push_back(name_);
        if (!ok_) {
            ++g_golden_missing;
            printf("  golden: %ls %s\n", name_.c_str(), file_ ? "is another size" : "could not be opened");
        } else if (differ_) {
            g_golden_bytes += differ_;
            if (g_golden_differ++ < 8)
                printf("  golden: %ls: %llu bytes differ from the reference's, the first at byte %llu (texel %u, %u)\n",
                       name_.c_str(), static_cast<unsigned long long>(differ_), static_cast<unsigned long long>(first_),
                       width_ ? unsigned(first_ / texel_ % width_) : 0u, width_ ? unsigned(first_ / texel_ / width_) : 0u);
        }
    }

  private:
    std::wstring name_;
    uint32_t texel_, width_;
    FILE *file_ = nullptr;
    bool ok_ = false;
    std::vector<uint8_t> want_;
    uint64_t at_ = 0, differ_ = 0, first_ = 0;
};

// A stand-in helper (this program, started by the link in place of the real one): Ready, acknowledges every generation,
// never opens the fences and never answers. When the link ends it, nothing but the link's own CPU signal can release the
// renderer's queue (Windows releases a shared fence only for a process that had it open).
int stand_in(const wchar_t *name) {
    HANDLE mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
    auto *c = mapping ? static_cast<look::Control *>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(look::Control))) : nullptr;
    if (!c)
        return 2;
    HANDLE owner = OpenProcess(SYNCHRONIZE, FALSE, c->owner_pid);
    InterlockedExchange(&c->state, look::Ready);
    while (!InterlockedCompareExchange(&c->stop, 0, 0) && WaitForSingleObject(owner, 10) == WAIT_TIMEOUT)
        look::write64(c->acknowledged, look::read64(c->published));
    return 0;
}

// A child process that owns a helper, then is ended by the parent without a goodbye.
int owner_child() {
    xi12::g_quiet = true;
    Gpu gpu;
    if (!gpu.init(false))
        return 10;
    LookLink link;
    gpu.link = &link;
    link.light_early(g_light_early);
    if (!link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, 0) || !wait_ready(link, 15000))
        return 11;
    printf("helper %lu\n", link.pid());
    fflush(stdout);
    Sleep(INFINITE);
    return 0;
}

void owner_test(const wchar_t *self) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE read = nullptr, write = nullptr;
    CreatePipe(&read, &write, &sa, 0);
    SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
    std::wstring command = L"\"" + std::wstring(self) + L"\" \"" + g_exe + L"\" --owner-child";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    const BOOL started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi);
    CloseHandle(write);
    check(started != FALSE, "owner child starts");
    if (!started)
        return;
    std::string text;
    char buf[64];
    DWORD got = 0;
    while (text.find('\n') == std::string::npos && ReadFile(read, buf, sizeof buf, &got, nullptr) && got)
        text.append(buf, got);
    DWORD helper_pid = 0;
    sscanf_s(text.c_str(), "helper %lu", &helper_pid);
    check(helper_pid != 0, "owner child reports its helper");
    HANDLE helper = helper_pid ? OpenProcess(SYNCHRONIZE | PROCESS_SUSPEND_RESUME, FALSE, helper_pid) : nullptr;
    check(helper != nullptr, "the helper is running under the child");
    // Frozen, the helper cannot notice its owner's end itself: only the job's kill-on-close can end it.
    using Suspend = LONG(NTAPI *)(HANDLE);
    const auto suspend = reinterpret_cast<Suspend>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSuspendProcess"));
    check(helper && suspend && suspend(helper) == 0, "the helper frozen before its owner ends");
    TerminateProcess(pi.hProcess, 9);   // no goodbye
    WaitForSingleObject(pi.hProcess, 5000);
    const double t0 = now_ms();
    const bool ended = helper && WaitForSingleObject(helper, 3000) == WAIT_OBJECT_0;
    check(ended, "the owner's end ends its frozen helper (the job closes)");
    printf("owner ended: helper gone after %.0f ms\n", now_ms() - t0);
    if (helper)
        CloseHandle(helper);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(read);
}
}

// 12. The ray-traced sun (lighting): one square, sent as the renderer's
// RtAssets sends scenery (a shared buffer and fence, an asset slot, a frame of placements), between a wall the camera
// looks at and the light behind the camera. The pass takes the sun term off exactly the wall's pixels whose ray toward
// the light meets the square, leaves the pixels whose scenery depth does not match the final depth, and a frame
// without the sun is the exact copy. 13: a shape with two poses, each pose
// its own shadow; 30 frames alternating, exact, with the top-level ring steady; an alpha-tested shape built with its
// texture's view. 14 (the same design, the ray): cut-outs cast by the game's rule on their texels and vertex alpha, at
// the level of the receiving pixel's footprint, by their fade; a cut-out's own pixel is traced whichever way it faces;
// the pass's counts of rays and candidates; the fade's dither following the shift; a two-part, two-pose cut-out with a
// texture per part; the level to within a twentieth, at scale 2, with the frame's bias and on marked pixels. 15:
// bodies cast from the pool the renderer fills at the cut:
// exactly, with no scenery; moved, with no ghost; nothing for no bodies, no pool, fade 0 or a pool the helper cannot open
// (which the helper names for the renderer); a fade's dither; scenery and a body darkening a pixel once; marked body
// pixels shadowed by scenery and by another body; a closed body's own pixels (no acne facing the light, at grazing light
// too; shadowed by its own far side facing away: self-shadowing); bodies outside the pool left out; synthetic crowds'
// build times (60 bodies, and 128 at 1 500 and 3 000 triangles), and at 2 560 x 1 440 the job's time with a crowd of 128
// under the rays. 16: the sun check view's class colours and
// counts on known pixels of each class, the same frames as the picture unchanged; the helper's line in its log. 17 (L6
// step B): faces turned from the light take other objects' shadows past the gate, not their own convex ridge's while its
// rock is thinner than the gate (and its own past it, at 8 times the size); a face barely facing the light at full weight
// where its facing is certain, faded where it is not; the view's classes, the rule's counts and its line in the helper's
// log. 18 to 26: our own sun and moon light (Slot::sun_own), its
// inputs synthetic as our scenery's raster writes them (the term from the true face, our scenery's depth, and the
// surface: the exact clip w and the true face normal). 18: test 12's shadow from the exact point, the mismatched depth
// left alone. 19: walls facing the light by 0.01 to 0.2 at 10 to 500 units, a fin's band at the whole term, each row one
// value, at three shifts; a wall turned 0.01 from the light left alone, not traced. 20: test 17's ridge lit at a
// 10-degree sun down to a facing of 0.05, not darkened by its own rock, a post's shadow across it, at 1 and 8 times its
// size; turned from the light, not traced. 21: a wall in a cliff's shadow (Sauromugue): the whole term off, half at
// strength 0.5. 22: a square 0.1 units in front of a plane 100 to 900 units away casts its contact shadow (without our
// own light, at 900, it does not). 23: marked pixels and bodies byte for byte as without it. 24: the sun only and no sun
// views (without our own light, the picture). 25: the check view's classes, among them no share; the turned faces' rule
// unused; the helper's line. 26: night's small terms taken off exactly, a zero term never traced.
// `bytes`: a texel's (4; 8 for the surface's R32G32_UINT).
// `data` (`w` x `h` texels of `bytes` bytes, rows packed) into `target`'s `subresource` (common before and after).
void upload_pixels(Gpu &gpu, ID3D12Resource *target, DXGI_FORMAT format, uint32_t w, uint32_t h, const void *data, UINT bytes = 4,
                   UINT subresource = 0) {
    const UINT pitch = (w * bytes + 255) & ~255u;
    ComPtr<ID3D12Resource> up = buffer(gpu.dev.Get(), D3D12_HEAP_TYPE_UPLOAD, UINT64(pitch) * h);
    uint8_t *p = nullptr;
    up->Map(0, nullptr, reinterpret_cast<void **>(&p));
    for (uint32_t y = 0; y < h; ++y)
        std::memcpy(p + size_t(y) * pitch, static_cast<const uint8_t *>(data) + size_t(y) * w * bytes, size_t(w) * bytes);
    up->Unmap(0, nullptr);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    fp.Footprint = {format, w, h, 1, pitch};
    ID3D12GraphicsCommandList *l = gpu.open();
    barrier(l, target, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION src{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    src.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION dst{target, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    dst.SubresourceIndex = subresource;
    l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    barrier(l, target, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    gpu.wait(gpu.submit());
}
void upload_texture(Gpu &gpu, ID3D12Resource *target, DXGI_FORMAT format, uint32_t w, uint32_t h,
                    void (*fill)(uint32_t x, uint32_t y, uint8_t *px), UINT subresource = 0, UINT bytes = 4) {
    std::vector<uint8_t> pixels(size_t(w) * h * bytes);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x)
            fill(x, y, pixels.data() + (size_t(y) * w + x) * bytes);
    upload_pixels(gpu, target, format, w, h, pixels.data(), bytes, subresource);
}
// Rows `y0` to `y0 + rows` of `source` (`w` texels of `bytes` bytes; common before and after) read back into `out`, packed.
void read_back(Gpu &gpu, ID3D12Resource *source, DXGI_FORMAT format, uint32_t w, uint32_t y0, uint32_t rows, UINT bytes,
               std::vector<uint8_t> &out) {
    const UINT pitch = (w * bytes + 255) & ~255u;
    ComPtr<ID3D12Resource> down = buffer(gpu.dev.Get(), D3D12_HEAP_TYPE_READBACK, UINT64(pitch) * rows);
    ID3D12GraphicsCommandList *l = gpu.open();
    barrier(l, source, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    fp.Footprint = {format, w, rows, 1, pitch};
    D3D12_TEXTURE_COPY_LOCATION src{source, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION dst{down.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    dst.PlacedFootprint = fp;
    const D3D12_BOX box{0, y0, 0, w, y0 + rows, 1};
    l->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
    barrier(l, source, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu.wait(gpu.submit());
    const uint8_t *p = nullptr;
    down->Map(0, nullptr, reinterpret_cast<void **>(const_cast<uint8_t **>(&p)));
    out.resize(size_t(w) * rows * bytes);
    for (uint32_t y = 0; y < rows; ++y)
        std::memcpy(out.data() + size_t(y) * w * bytes, p + size_t(y) * pitch, size_t(w) * bytes);
    const D3D12_RANGE none{0, 0};
    down->Unmap(0, &none);
}
constexpr uint32_t kSunSize = 128;
// The camera turned 30 degrees about y and moved to (5, 2, 3); the square and the light are placed in the world so it
// sees what an unturned camera at the origin would (row vectors, as the renderer's matrices).
constexpr float kCos = 0.8660254f, kSin = 0.5f;
const float kCamera[16] = {kCos, 0, -kSin, 0, 0, 1, 0, 0, kSin, 0, kCos, 0, 5, 2, 3, 1};   // camera to world
const float kView[16] = {kCos, 0, kSin, 0, 0, 1, 0, 0, -kSin, 0, kCos, 0, -(5 * kCos - 3 * kSin), -2, -(5 * kSin + 3 * kCos), 1};
// The way to the light in view space (off the view axis, so the shadow is offset from the square), and the shift.
const float kToLight[3] = {0.3f / 1.0630146f, 0.2f / 1.0630146f, 1.f / 1.0630146f};
const float kShift[2] = {2.5f, -3.5f};   // larger than a real one, so using the wrong shift fails
// The square (view space, at z = -5): off-centre, so a mirrored or swapped rebuild misses it.
constexpr float kX0 = 0.5f, kX1 = 4.f, kY0 = 1.f, kY1 = 3.f;
constexpr float kPoseShift = -4.f;   // a two-pose square's pose 1, along x: its shadow clear of pose 0's
constexpr float kNear = 0.1f, kFar = 1000.f, kWall = 10.f, kFarWall = 80.f;
float sun_wall_depth(float wall = kWall) {   // a wall at view z = -wall, right-handed 90-degree projection (near 0.1, far 1000)
    const float p33 = kFar / (kNear - kFar), p43 = kNear * kFar / (kNear - kFar);
    return -p33 + p43 / wall;
}
// Where pixel (x, y)'s ray from the wall (z = -wall) toward the light meets the plane z = -5. The same rule as the pass:
// (x, y) - shift is the unshifted point.
void sun_hit(uint32_t x, uint32_t y, float &hx, float &hy, float wall = kWall) {
    const float ax = float(x) - kShift[0], ay = float(y) - kShift[1];
    const float px = (2 * ax / kSunSize - 1) * wall, py = (1 - 2 * ay / kSunSize) * wall;
    const float t = (wall - 5.f) / kToLight[2];
    hx = px + t * kToLight[0], hy = py + t * kToLight[1];
}
// How far the point (hx, hy) of the plane z = -5 is inside the square (negative: outside).
float sun_inside(float hx, float hy) {
    const float a = hx - kX0 < kX1 - hx ? hx - kX0 : kX1 - hx, b = hy - kY0 < kY1 - hy ? hy - kY0 : kY1 - hy;
    return a < b ? a : b;
}
// Where pixel (x, y) is on the wall (z = -10) is in the shadow of the square moved `dx` along x: +1 inside by a fifth
// of a unit, -1 outside by as much, 0 in between (not checked).
int sun_expected(uint32_t x, uint32_t y, float dx = 0) {
    float hx, hy;
    sun_hit(x, y, hx, hy);
    const float inside = sun_inside(hx - dx, hy);
    return inside > 0.2f ? 1 : inside < -0.2f ? -1 : 0;
}
// How far the ray from pixel (x, y) on the wall, toward the light behind it (the way to it with z negated), is inside the
// square `depth` units behind the wall (at view z = -10 - depth).
float sun_inside_behind(uint32_t x, uint32_t y, float depth) {
    const float px = (2 * (float(x) - kShift[0]) / kSunSize - 1) * kWall, py = (1 - 2 * (float(y) - kShift[1]) / kSunSize) * kWall;
    const float t = depth / kToLight[2];
    return sun_inside(px + t * kToLight[0], py + t * kToLight[1]);
}
// The block inside the shadow where our scenery's depth is not the final one (a character in front, say).
bool sun_block(uint32_t x, uint32_t y) { return x >= 66 && x <= 70 && y >= 54 && y <= 58; }
// A frame's pixels that are not the wall's 200 outside the shadow of the square moved `dx` and `shadow` inside it (the
// block whose scenery depth does not match stays 200); `shadowed`: the pixels darker than 175.
unsigned sun_wrong(const std::vector<uint8_t> &px, float dx, int shadow, unsigned *shadowed = nullptr) {
    unsigned wrong = 0;
    for (uint32_t y = 0; y < kSunSize; ++y)
        for (uint32_t x = 0; x < kSunSize; ++x) {
            const bool block = sun_block(x, y);
            const int e = sun_expected(x, y, dx);
            const int want = e > 0 ? (block ? 200 : shadow) : e < 0 ? 200 : -1;
            const uint8_t *c = px.data() + (size_t(y) * kSunSize + x) * 4;
            if (shadowed)
                *shadowed += c[0] < 175;
            if (want >= 0 && (std::abs(int(c[0]) - want) > 1 || std::abs(int(c[1]) - want) > 1 || std::abs(int(c[2]) - want) > 1 || c[3] != 255)) {
                if (wrong++ < 4)
                    printf("  sun: pixel (%u, %u) is %u %u %u %u, want %d\n", x, y, c[0], c[1], c[2], c[3], want);
            }
        }
    return wrong;
}
// The sun frame's picture against the reference build's (--golden), or written for it (--golden-write): the next number.
void sun_golden(const std::vector<uint8_t> &px) {
    static unsigned frames = 0;
    wchar_t name[32];
    swprintf_s(name, L"sun-%04u.rgba", frames++);
    Golden(name, 4, kSunSize).add(px.data(), px.size());
}
// Casters as the renderer's RtAssets sends them (tests 12 to 27): each shape a shared buffer and an upload fence
// (signalled once its copy is in), named by its serial (an alpha-tested one's textures too), and an asset slot that
// describes it; then frames of placements. Every shared object is kept until the helper is done with it (as the renderer
// keeps its copies), and its name closed with these.
struct Vertex { float p[3], rest[9]; };   // 48-byte vertices, position first, as RtAssets packs them
using Fill = void (*)(uint32_t, uint32_t, uint8_t *);
struct Casters {
    Gpu &gpu;
    LookLink &link;
    xi12::rt::Control *ring;
    std::vector<ComPtr<ID3D12DeviceChild>> objects;
    std::vector<HANDLE> handles;
    Casters(Gpu &g, LookLink &l) : gpu(g), link(l), ring(l.scene()) {}
    ~Casters() {
        for (HANDLE h : handles)
            CloseHandle(h);
    }
    static LONG read(volatile LONG &v) { return InterlockedCompareExchange(&v, 0, 0); }
    bool share(ID3D12DeviceChild *object, const wchar_t *name) {
        HANDLE h = nullptr;
        objects.emplace_back(object);
        if (FAILED(gpu.dev->CreateSharedHandle(object, nullptr, GENERIC_ALL, name, &h)))
            return false;
        handles.push_back(h);
        return true;
    }
    // `texture`: shared as the renderer shares a shape under Wine (mirror.hpp: an R32_UINT texture holding its bytes row
    // after row), which the helper copies into a buffer of its own.
    bool buffer(uint32_t serial, const void *data, UINT64 bytes, bool texture = false) {
        uint32_t w = 0, h = 0;
        if (texture)
            xi12::mirror::size(bytes, w, h);
        const UINT64 staged = texture ? UINT64(w) * 4 * h : bytes;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = bytes;
        d.Height = d.DepthOrArraySize = d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
        ComPtr<ID3D12Resource> shared;
        ComPtr<ID3D12Fence> ready;
        wchar_t name[128];
        if ((texture ? FAILED(xi12::mirror::make(gpu.dev.Get(), w, h, D3D12_RESOURCE_STATE_COPY_DEST, IID_PPV_ARGS(&shared)))
                     : FAILED(gpu.dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &d, D3D12_RESOURCE_STATE_COPY_DEST,
                                                               nullptr, IID_PPV_ARGS(&shared)))) ||
            FAILED(gpu.dev->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&ready))))
            return false;
        xi12::rt::asset_name(name, GetCurrentProcessId(), serial, L'b');
        if (!share(shared.Get(), name))
            return false;
        xi12::rt::asset_name(name, GetCurrentProcessId(), serial, L'f');
        if (!share(ready.Get(), name))
            return false;
        ComPtr<ID3D12Resource> up = ::buffer(gpu.dev.Get(), D3D12_HEAP_TYPE_UPLOAD, staged);
        uint8_t *p = nullptr;
        up->Map(0, nullptr, reinterpret_cast<void **>(&p));
        std::memset(p, 0, size_t(staged));
        std::memcpy(p, data, size_t(bytes));
        up->Unmap(0, nullptr);
        ID3D12GraphicsCommandList *l = gpu.open();
        if (texture)
            xi12::mirror::copy(l, shared.Get(), up.Get(), 0, 0, h, true);
        else
            l->CopyBufferRegion(shared.Get(), 0, up.Get(), 0, bytes);
        barrier(l, shared.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        gpu.wait(gpu.submit());
        return SUCCEEDED(gpu.queue->Signal(ready.Get(), 1));
    }
    template <class F> bool slot(F fill) {
        for (xi12::rt::AssetSlot &a : ring->assets)
            if (InterlockedCompareExchange(&a.state, xi12::rt::SlotWriting, xi12::rt::SlotFree) == xi12::rt::SlotFree) {
                std::memset(&a.serial, 0, sizeof a - offsetof(xi12::rt::AssetSlot, serial));
                fill(a);
                InterlockedExchange(&a.state, xi12::rt::SlotReady);
                return true;
            }
        return false;
    }
    // An opaque shape of one part (`vertices` vertices from its buffer's start, `indices` indices at `index_at`), sent
    // and built; `flags`: its part's (rt::Geometry: the colour bounce light sees from bit 8).
    bool shape(uint32_t serial, const void *data, UINT64 bytes, uint32_t vertices, uint32_t index_at, uint32_t indices,
               uint32_t flags = 0, bool texture = false) {
        const LONG built_before = read(ring->assets_built);
        if (!buffer(serial, data, bytes, texture) || !slot([&](xi12::rt::AssetSlot &a) {
                a.serial = serial, a.geometry_count = 1, a.pose_count = 1, a.epoch = 1;
                a.geometry[0] = {0, vertices, uint32_t(sizeof(Vertex)), index_at, indices, flags, 0, 0, 0, xi12::rt::no_texture};
            }))
            return false;
        for (const double t0 = now_ms(); now_ms() - t0 < 5000 && read(ring->assets_built) == built_before; Sleep(5))
            link.poll();
        return read(ring->assets_built) == built_before + 1 && !read(ring->asset_failures);
    }
    // A shape's texture k: `width` x `height` RGBA8, a fill per level.
    bool texture(uint32_t serial, uint32_t k, uint32_t width, uint32_t height, std::initializer_list<Fill> levels) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = width, d.Height = height;
        d.DepthOrArraySize = 1;
        d.MipLevels = UINT16(levels.size());
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1;
        const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
        ComPtr<ID3D12Resource> image;
        if (FAILED(gpu.dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &d, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                    IID_PPV_ARGS(&image))))
            return false;
        UINT level = 0;
        for (Fill fill : levels) {
            const uint32_t w = width >> level ? width >> level : 1, h = height >> level ? height >> level : 1;
            upload_texture(gpu, image.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, w, h, fill, level);
            ++level;
        }
        wchar_t name[128];
        xi12::rt::asset_texture_name(name, GetCurrentProcessId(), serial, k);
        return share(image.Get(), name);
    }
    // An alpha-tested shape's buffer and slot sent (its textures already), and the helper's build of it waited for.
    template <class F> bool alpha(uint32_t serial, const void *data, UINT64 bytes, F fill) {
        const LONG alpha_before = read(ring->alpha_built), failures = read(ring->asset_failures);
        if (!buffer(serial, data, bytes) || !slot([&](xi12::rt::AssetSlot &a) {
                a.serial = serial, a.alpha_test = 1, a.epoch = 1;
                fill(a);
            }))
            return false;
        for (const double t0 = now_ms(); now_ms() - t0 < 5000 && read(ring->alpha_built) == alpha_before &&
                                         read(ring->asset_failures) == failures; Sleep(5))
            link.poll();
        return read(ring->alpha_built) == alpha_before + 1 && read(ring->asset_failures) == failures;
    }
    // A frame of placements, handed over once the helper has built its structure (the frame slot free again). `bias`:
    // its texture levels' (its sampler's MipLODBias, as the renderer sends it).
    bool frame(uint64_t number, const std::vector<xi12::rt::Placement> &placements, float bias = 0) {
        xi12::rt::FrameSlot *slot = nullptr;
        for (xi12::rt::FrameSlot &c : ring->frames)
            if (!slot && InterlockedCompareExchange(&c.state, xi12::rt::SlotWriting, xi12::rt::SlotFree) == xi12::rt::SlotFree)
                slot = &c;
        if (!slot)
            return false;
        slot->count = uint32_t(placements.size()), slot->epoch = 1, slot->frame = number;
        D3D12_SAMPLER_DESC sampler{};
        sampler.MipLODBias = bias;
        static_assert(sizeof sampler == sizeof slot->sampler);
        std::memcpy(slot->sampler, &sampler, sizeof sampler);
        std::copy(placements.begin(), placements.end(), slot->placements);
        InterlockedExchange(&slot->state, xi12::rt::SlotReady);
        for (const double t0 = now_ms(); now_ms() - t0 < 5000; Sleep(1))
            if (InterlockedCompareExchange(&slot->state, 0, 0) == xi12::rt::SlotFree)
                return true;
        return false;
    }
};
// Shape `serial` placed in pose `pose` with its own coordinates where the camera sees view space.
xi12::rt::Placement placed(uint32_t serial, uint32_t pose = 0) {
    xi12::rt::Placement p{};
    p.asset_serial = serial, p.pose = pose, p.fade = 255;
    std::memcpy(p.world, kCamera, sizeof kCamera);
    return p;
}
// A point of view space in the world (row vectors: p x camera), as a body's skinned positions and a lamp's place are.
void world(float x, float y, float z, float *out) {
    for (unsigned k = 0; k < 3; ++k)
        out[k] = x * kCamera[k] + y * kCamera[4 + k] + z * kCamera[8 + k] + kCamera[12 + k];
}
// pixel `p` of the sun check view is class `k`'s colour (look_protocol.hpp's order; look_sun.hlsl's colours)
// on the wall's 200 grey, within 2: at the grey's brightness (0.35 + 0.65 x its luminance, whose weights sum to 1),
// lighter by 1 - `weight` (the partial classes'); the pixels the pass leaves alone at 30 %.
bool sun_view_matches(const uint8_t *p, int k, float weight) {
    static const float colour[look::sun_classes][3] = {{0, 0, 0}, {0, 1, 1}, {0, 0.1f, 0.6f}, {0, 1, 0}, {1, 0, 0}, {0, 1, 0},
                                                       {1, 0, 0}, {1, 1, 0}, {1, 0.5f, 0}, {1, 0, 1}, {0.5f, 0, 0.8f},
                                                       {0.45f, 0.4f, 0.6f}};
    static_assert(look::sun_classes == 12, "the view's colours, one a class (the last: our own light's no share)");
    const float own = 200 / 255.f, bright = 0.35f + 0.65f * own;
    for (unsigned i = 0; i < 3; ++i) {
        const float v = k ? (colour[k][i] + (1 - colour[k][i]) * (1 - weight)) * bright : own * 0.3f;
        if (std::abs(int(p[i]) - int(std::floor(v * 255 + 0.5f))) > 2)
            return false;
    }
    return p[3] == 255;
}
// L6 step B, test 17's ridge: a convex low-poly ridge along the view's x, its profile 4 facets on a circle of radius
// kRidgeR about (kRidgeY, kRidgeZ) in view space (y, z), the vertices 40 degrees apart from -80 to 80 degrees off up
// toward the camera, so the facets' normals are at -60, -20, 20 and 60 degrees and each vertex's smooth normal (its
// angle) 20 degrees off its facets'. The light 10 degrees above the ridge's horizon, behind it. The camera, above the top
// and in front of it, sees the facet at 20 degrees (turned 10 degrees from the light by its flat face) and not the one
// behind the top: the game's light, from the smooth normals across the facet, still reaches its upper quarter.
constexpr float kRad = 3.14159265f / 180.f;
constexpr float kRidgeR = 6.f, kRidgeY = -7.f, kRidgeZ = -4.f, kRidgeX = 100.f;
const float kRidgeLight[3] = {0, std::sin(10 * kRad), -std::cos(10 * kRad)};   // toward the light, view space
struct RidgeRaster {
    float depth[kSunSize * kSunSize];       // the world depth (1: nothing there)
    uint8_t term[kSunSize * kSunSize];      // the game's sun term by the smooth normal (0: none)
    int8_t facet[kSunSize * kSunSize];      // the facet shown (-1: nothing)
    float through[kSunSize * kSunSize];     // from the point toward the light, the way through its own ridge
    float w[kSunSize * kSunSize];           // the point's view distance (its clip w; 0: nothing there)
};
RidgeRaster g_ridge;
void ridge_vertex(int k, float &y, float &z, float scale = 1) {   // the profile's vertex k (0 to 4), `scale` times as large
    const float a = (-80.f + 40.f * float(k)) * kRad;
    y = scale * (kRidgeY + kRidgeR * std::cos(a)), z = scale * (kRidgeZ + kRidgeR * std::sin(a));
}
// The ridge as the camera sees it through each pixel (the pass's rule: (x, y) - shift is the unshifted point); `scale`:
// the ridge and its place that many times as large about the camera (the same picture, its depths and ways through
// scaled).
void ridge_raster(const float *shift, float scale = 1) {
    float vy[5], vz[5];
    for (int k = 0; k < 5; ++k)
        ridge_vertex(k, vy[k], vz[k], scale);
    const float p33 = kFar / (kNear - kFar), p43 = kNear * kFar / (kNear - kFar);
    for (uint32_t y = 0; y < kSunSize; ++y)
        for (uint32_t x = 0; x < kSunSize; ++x) {
            const size_t i = size_t(y) * kSunSize + x;
            const float ny = 1 - 2 * (float(y) - shift[1]) / kSunSize;   // the pixel's ray: s x (ndc x, ndc y, -1)
            float s = 1e30f, u = 0;
            int f = -1;
            for (int k = 0; k < 4; ++k) {   // the nearest facet it meets (facet k from vertex k to k + 1)
                const float dy = vy[k + 1] - vy[k], dz = vz[k + 1] - vz[k], den = -dz * ny - dy;
                if (std::fabs(den) < 1e-9f)
                    continue;
                const float uk = (vy[k] + vz[k] * ny) / den, sk = -(vz[k] + uk * dz);
                if (uk >= 0 && uk <= 1 && sk > kNear && sk < s)
                    s = sk, u = uk, f = k;
            }
            g_ridge.facet[i] = int8_t(f);
            g_ridge.depth[i] = f < 0 ? 1.f : -p33 + p43 / s;
            g_ridge.w[i] = f < 0 ? 0.f : s;
            g_ridge.term[i] = 0;
            g_ridge.through[i] = 0;
            if (f < 0)
                continue;
            // The smooth normal (the facet's two vertex normals, interpolated) and the game's share of the sun by it.
            const float a0 = (-80.f + 40.f * float(f)) * kRad, a1 = a0 + 40 * kRad;
            const float sy = (1 - u) * std::cos(a0) + u * std::cos(a1), sz = (1 - u) * std::sin(a0) + u * std::sin(a1);
            const float facing = (sy * kRidgeLight[1] + sz * kRidgeLight[2]) / std::sqrt(sy * sy + sz * sz);
            g_ridge.term[i] = uint8_t((std::min)(200.f, (std::max)(0.f, std::floor(facing * 255 + 0.5f))));
            // From the point toward the light, out of the convex profile: the nearest of the planes it leaves by.
            const float py = vy[f] + u * (vy[f + 1] - vy[f]), pz = vz[f] + u * (vz[f + 1] - vz[f]);
            float out = 1e30f;
            for (int k = 0; k < 4; ++k) {
                const float m = (-60.f + 40.f * float(k)) * kRad, my = std::cos(m), mz = std::sin(m);
                const float along = my * kRidgeLight[1] + mz * kRidgeLight[2];
                if (along > 0)
                    out = (std::min)(out, (my * (vy[k] - py) + mz * (vz[k] - pz)) / along);
            }
            g_ridge.through[i] = out;
        }
}
// Our own sun and moon light (tests 18 to 26): the sun pass's inputs as our
// scenery's raster writes them with it on (scenery_renderer.cpp ps_sun_own): the world depth (1: nothing there), our
// scenery's depth (2 where it wrote none; negated on a marked pixel), the grey term, and the surface: the exact clip w's
// bits and the true face normal in view space, octahedral in 16 + 16 bits.
struct OwnRaster {
    float depth[kSunSize * kSunSize];
    float sun_depth[kSunSize * kSunSize];
    uint8_t term[kSunSize * kSunSize];
    uint32_t surface[kSunSize * kSunSize][2];
};
OwnRaster g_own;
// The raster's octahedral normal (scenery_renderer.cpp oct16: x in the low 16 bits, y in the high), rounded as HLSL's
// round (to nearest, ties to even).
uint32_t oct16(float x, float y, float z) {
    const float s = std::fabs(x) + std::fabs(y) + std::fabs(z);
    x /= s, y /= s, z /= s;
    const float ex = z >= 0 ? x : (1 - std::fabs(y)) * (x >= 0 ? 1.f : -1.f);
    const float ey = z >= 0 ? y : (1 - std::fabs(x)) * (y >= 0 ? 1.f : -1.f);
    const int qx = int(std::nearbyint(std::clamp(ex, -1.f, 1.f) * 32767)), qy = int(std::nearbyint(std::clamp(ey, -1.f, 1.f) * 32767));
    return (uint32_t(qx) & 0xFFFFu) | uint32_t(qy) << 16;
}
// The view-space point pixel (x, y) shows at view distance `w` (the pass's rule: (x, y) - shift is the unshifted point).
void own_point(uint32_t x, uint32_t y, float w, float *p, const float *shift = kShift) {
    p[0] = (2 * (float(x) - shift[0]) / kSunSize - 1) * w, p[1] = (1 - 2 * (float(y) - shift[1]) / kSunSize) * w, p[2] = -w;
}
// A plane facing the camera at view distance `w` (view z = -w, its true face (0, 0, 1)) on every pixel, its term `term`;
// `block`: with test 12's block, where our scenery's depth is not the final one.
void own_wall(float w, uint8_t term, bool block = true) {
    const float v = sun_wall_depth(w);
    uint32_t bits = 0;
    std::memcpy(&bits, &w, 4);
    const uint32_t face = oct16(0, 0, 1);
    for (uint32_t y = 0; y < kSunSize; ++y)
        for (uint32_t x = 0; x < kSunSize; ++x) {
            const size_t i = size_t(y) * kSunSize + x;
            g_own.depth[i] = v;
            g_own.sun_depth[i] = block && sun_block(x, y) ? 2.f : v;
            g_own.term[i] = term;
            g_own.surface[i][0] = bits, g_own.surface[i][1] = face;
        }
}
// Test 17's ridge (after ridge_raster) as our own light's raster writes it: each facet's term from its true face toward
// `to_light` (view space: 200 x its facing, at least 1 where it faces the light at all, else 0), its exact w and normal.
void own_ridge(const float *to_light) {
    for (size_t i = 0; i < size_t(kSunSize) * kSunSize; ++i) {
        const int f = g_ridge.facet[i];
        g_own.depth[i] = g_ridge.depth[i];
        g_own.sun_depth[i] = f < 0 ? 2.f : g_ridge.depth[i];
        g_own.term[i] = 0;
        g_own.surface[i][0] = g_own.surface[i][1] = 0;
        if (f < 0)
            continue;
        const float m = (-60.f + 40.f * float(f)) * kRad, ny = std::cos(m), nz = std::sin(m);
        const float facing = ny * to_light[1] + nz * to_light[2];
        g_own.term[i] = facing > 0 ? uint8_t((std::max)(1.f, std::floor(200 * facing + 0.5f))) : 0;
        std::memcpy(&g_own.surface[i][0], &g_ridge.w[i], 4);
        g_own.surface[i][1] = oct16(0, ny, nz);
    }
}
// g_own into the generation's pictures: the world depth, our scenery's depth, the term and the surface.
void own_upload(Gpu &gpu, const LookLink::Textures &t) {
    upload_texture(gpu, t.depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize,
                   [](uint32_t x, uint32_t y, uint8_t *p) { std::memcpy(p, &g_own.depth[size_t(y) * kSunSize + x], 4); });
    upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize,
                   [](uint32_t x, uint32_t y, uint8_t *p) { std::memcpy(p, &g_own.sun_depth[size_t(y) * kSunSize + x], 4); });
    upload_texture(gpu, t.sun_term.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, kSunSize, kSunSize,
                   [](uint32_t x, uint32_t y, uint8_t *p) { p[0] = p[1] = p[2] = g_own.term[size_t(y) * kSunSize + x], p[3] = 0; });
    upload_texture(gpu, t.sun_surface.Get(), DXGI_FORMAT_R32G32_UINT, kSunSize, kSunSize,
                   [](uint32_t x, uint32_t y, uint8_t *p) { std::memcpy(p, g_own.surface[size_t(y) * kSunSize + x], 8); }, 0, 8);
}
// One frame through the helper (the sun on or off), its result read back; `scene_frame`: the casters it traces;
// `to_light`: the way to the light in view space; `shift`: the one the world draws took; `pool` and `bodies`: the
// bodies that cast in it (the pool's serial, 0 none); `view`: the sun's check view, 0 the picture; `ngx`:
// the slot also asks for DLSS (pictures that have it), as the renderer's does with it on; `turned`: the
// turned faces' rule, its gate in units (0 off, as every frame of the reference build); `depth_step`: one
// step of the world depth as the slot gives it (D24's; a coarser one makes the pass take the facing as less certain);
// `own`: our own sun and moon light (Slot::sun_own, tests 18 to 26; never one of --golden's frames, all without it).
bool sun_frame(Gpu &gpu, LookLink &link, const LookLink::Textures &t, bool sun, std::vector<uint8_t> &out, float strength = 1.f,
               uint64_t scene_frame = 1, const float *to_light = kToLight, const float *shift = kShift, uint64_t pool = 0,
               const std::vector<look::Body> &bodies = {}, uint32_t view = 0, bool ngx = false, float turned = 0,
               float depth_step = 1.f / 16777216.f, bool own = false) {
    look::Slot slot{};
    slot.mode = look::ModeCopy;
    if (ngx)   // DLSS, with the shift below
        slot.sr = 1;
    slot.generation = t.generation;
    slot.render_width = kSunSize;
    slot.render_height = kSunSize;
    slot.motion_valid = 1;
    std::memcpy(slot.view, kView, sizeof kView);
    const float p33 = kFar / (kNear - kFar), p43 = kNear * kFar / (kNear - kFar);
    slot.projection[0] = slot.projection[5] = 1;
    slot.projection[10] = p33, slot.projection[11] = -1, slot.projection[14] = p43;
    // The way the light shines, in the world: minus the way to it, turned by the camera (row vectors: v * R).
    for (unsigned k = 0; k < 3; ++k)
        slot.sun_light[k] = -(to_light[0] * kCamera[0 + k] + to_light[1] * kCamera[4 + k] + to_light[2] * kCamera[8 + k]);
    slot.sun_jitter[0] = shift[0], slot.sun_jitter[1] = shift[1];
    slot.jitter[0] = -shift[0], slot.jitter[1] = -shift[1];   // DLSS's (here the flip test's): the pass must not use it
    slot.sun = sun ? 1 : 0;
    slot.depth_step = depth_step;
    slot.scene_frame = scene_frame;
    slot.sun_strength = strength;
    slot.bodies_pool = pool;
    slot.bodies = uint32_t(std::min<size_t>(bodies.size(), look::max_bodies));
    std::copy(bodies.begin(), bodies.begin() + slot.bodies, slot.body);
    slot.sun_view = view;
    slot.sun_turned = turned;
    slot.sun_own = own ? 1 : 0;
    const char *why = nullptr;
    link.poll();
    if (!link.usable(t.generation, why) || !link.hand_off(gpu.queue.Get(), slot, gpu.value + 1))
        return false;
    read_back(gpu, t.result.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, kSunSize, 0, kSunSize, 4, out);
    if (!view && !own && !g_golden.empty())
        sun_golden(out);
    return true;
}
void sun_test(Gpu &gpu) {
    LookLink link;
    gpu.link = &link;
    // With --nvidia, NVIDIA's folder too (for the sun check view with DLSS; nothing else here asks for it).
    check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug, g_nvidia_dir) && wait_ready(link, 15000), "sun: helper Ready");
    long state = 0;
    unsigned result = 0, casters = 0, assets = 0;
    for (const double t0 = now_ms(); now_ms() - t0 < 5000 && !state; Sleep(5)) {
        link.poll();
        link.sun_status(state, result, casters, assets);
    }
    printf("sun: state %ld, result 0x%08X\n", state, result);
    check(state == look::PartReady, "sun: ray tracing in the helper");
    xi12::rt::Control *scene = link.scene();
    check(scene != nullptr, "sun: the scene ring");
    if (state != look::PartReady || !scene) {
        link.stop();
        gpu.link = nullptr;
        return;
    }
    Casters sender(gpu, link);
    const auto read = Casters::read;
    // The square at z = -5 (view space): 32-bit indices, as RtAssets packs them.
    struct Square { Vertex v[4]; uint32_t i[6]; };
    const Square square{{{{kX0, kY0, -5}, {}}, {{kX1, kY0, -5}, {}}, {{kX1, kY1, -5}, {}}, {{kX0, kY1, -5}, {}}}, {0, 1, 2, 0, 2, 3}};
    InterlockedExchange64(&scene->scene_epoch, 1);
    check(sender.buffer(7, &square, sizeof square), "sun: the square's shared buffer and fence");
    sender.slot([&](xi12::rt::AssetSlot &a) {
        a.serial = 7, a.geometry_count = 1, a.pose_count = 1, a.epoch = 1;
        a.geometry[0] = {0, 4, uint32_t(sizeof(Vertex)), uint32_t(offsetof(Square, i)), 6, 0, 0, 0, 0, xi12::rt::no_texture};
    });
    xi12::rt::FrameSlot &f = scene->frames[0];
    f.count = 1, f.epoch = 1, f.frame = 1;
    f.placements[0] = {};
    f.placements[0].asset_serial = 7;
    std::memcpy(f.placements[0].world, kCamera, sizeof kCamera);   // the square where the camera sees it at z = -5
    InterlockedExchange(&f.state, xi12::rt::SlotReady);
    for (const double t0 = now_ms(); now_ms() - t0 < 5000 && casters != 1; Sleep(5)) {
        link.poll();
        link.sun_status(state, result, casters, assets);
    }
    check(casters == 1 && assets == 1, "sun: the helper built the square's structures");
    const auto give_up = [&] {
        link.stop();
        gpu.link = nullptr;
    };
    if (casters != 1)
        return give_up();
    // The pictures: the wall's colour (200 grey), its depth, the sun term (50) and our scenery's depth (the wall's, but
    // 2 in a block inside the shadow: a character in front, say).
    look::Generation g{};
    g.colour_format = DXGI_FORMAT_B8G8R8A8_UNORM;
    g.render_width = g.result_width = kSunSize;
    g.render_height = g.result_height = kSunSize;
    g.result_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    g.sun = 1;
    LookLink::Textures t;
    const bool published = link.publish(g, t) && t.sun_term && t.sun_depth && t.sun_surface;
    check(published, "sun: pictures with the sun's inputs published");
    const char *why = nullptr;
    for (const double t0 = now_ms(); published && now_ms() - t0 < 15000 && !link.usable(t.generation, why); Sleep(1))
        link.poll();
    const bool acknowledged = published && link.usable(t.generation, why);
    check(acknowledged, "sun: pictures acknowledged");
    if (!acknowledged)
        return give_up();
    upload_texture(gpu, t.colour.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, kSunSize, kSunSize,
                   [](uint32_t, uint32_t, uint8_t *px) { px[0] = px[1] = px[2] = 200, px[3] = 255; });
    upload_texture(gpu, t.depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize,
                   [](uint32_t, uint32_t, uint8_t *px) { const float v = sun_wall_depth(); std::memcpy(px, &v, 4); });
    upload_texture(gpu, t.sun_term.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, kSunSize, kSunSize,
                   [](uint32_t, uint32_t, uint8_t *px) { px[0] = px[1] = px[2] = 50, px[3] = 0; });
    upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, [](uint32_t x, uint32_t y, uint8_t *px) {
        const float v = sun_block(x, y) ? 2.f : sun_wall_depth();
        std::memcpy(px, &v, 4);
    });
    // In the square's shadow (sun_expected) 150, outside it 200; the block whose depth does not match stays 200.
    std::vector<uint8_t> px;
    unsigned shadowed = 0;
    check(sun_frame(gpu, link, t, true, px), "sun: a frame with the sun handed off");
    unsigned wrong = sun_wrong(px, 0, 150, &shadowed);
    printf("sun: %u pixels in shadow, %u wrong\n", shadowed, wrong);
    check(!wrong, "sun: the square's shadow exactly, the mismatched depth left alone");
    // At strength 0.4 a shadow takes 40 % of the term off: 200 - 0.4 * 50 = 180.
    check(sun_frame(gpu, link, t, true, px, 0.4f), "sun: a frame at strength 0.4 handed off");
    wrong = 0;
    for (uint32_t y = 0; y < kSunSize; ++y)
        for (uint32_t x = 0; x < kSunSize; ++x) {
            const bool block = sun_block(x, y);
            const int e = sun_expected(x, y);
            const int want = e > 0 ? (block ? 200 : 180) : e < 0 ? 200 : -1;
            const uint8_t *c = px.data() + (size_t(y) * kSunSize + x) * 4;
            wrong += want >= 0 && (std::abs(int(c[0]) - want) > 1 || std::abs(int(c[1]) - want) > 1 || std::abs(int(c[2]) - want) > 1);
        }
    check(!wrong, "sun: at strength 0.4, 40 % of the term off");
    check(sun_frame(gpu, link, t, false, px), "sun: a frame without the sun handed off");
    wrong = 0;
    for (size_t i = 0; i < px.size(); i += 4)
        wrong += px[i] != 200 || px[i + 1] != 200 || px[i + 2] != 200 || px[i + 3] != 255;
    check(!wrong, "sun: without it, the exact copy");

    // 13. One shape with two poses, packed as RtAssets packs a swaying model (a block of positions per pose after the
    // vertices and indices; Placement.pose picks one). Its vertices' own positions are all 0, so a structure built from
    // them would cast nothing; pose 0 is the square above, pose 1 the square moved kPoseShift along x.
    struct Posed { Vertex v[4]; uint32_t i[6]; float pose[2][4][3]; };
    Posed posed{};
    std::memcpy(posed.i, square.i, sizeof posed.i);
    for (unsigned k = 0; k < 2; ++k)
        for (unsigned v = 0; v < 4; ++v)
            for (unsigned c = 0; c < 3; ++c)
                posed.pose[k][v][c] = square.v[v].p[c] + (k && !c ? kPoseShift : 0.f);
    const LONG built = read(scene->assets_built);
    check(sender.buffer(8, &posed, sizeof posed) && sender.slot([&](xi12::rt::AssetSlot &a) {
              a.serial = 8, a.geometry_count = 1, a.pose_count = 2, a.epoch = 1;
              a.geometry[0] = {0, 4, uint32_t(sizeof(Vertex)), uint32_t(offsetof(Posed, i)), 6, 0, 0, 0, uint32_t(offsetof(Posed, pose)),
                               xi12::rt::no_texture};
          }),
          "sun poses: the two-pose shape sent");
    for (const double t0 = now_ms(); now_ms() - t0 < 5000 && read(scene->assets_built) == built; Sleep(5))
        link.poll();
    check(read(scene->assets_built) == built + 1 && !read(scene->asset_failures), "sun poses: built, a structure per pose");
    const float shift[2] = {0, kPoseShift};
    std::vector<uint8_t> pose0;
    unsigned in_shadow[2] = {}, both = 0;
    for (unsigned k = 0; k < 2; ++k) {
        wrong = ~0u;
        if (sender.frame(2 + k, {placed(8, k)}) && sun_frame(gpu, link, t, true, px, 1.f, 2 + k))
            wrong = sun_wrong(px, shift[k], 150, &in_shadow[k]);
        printf("sun poses: pose %u, %u pixels in shadow, %u wrong\n", k, in_shadow[k], wrong);
        check(!wrong, k ? "sun poses: pose 1's shadow exactly" : "sun poses: pose 0's shadow exactly (the square's)");
        if (!k)
            pose0 = px;
    }
    for (size_t i = 0; i < px.size() && pose0.size() == px.size(); i += 4)
        both += pose0[i] < 175 && px[i] < 175;
    check(in_shadow[0] == shadowed && in_shadow[1] > 0 && !both, "sun poses: pose 0 and pose 1 shadow different pixels");
    // 30 frames alternating poses: each builds its structure into the top-level ring, which stops growing after its
    // first frames; then a frame unchanged builds nothing.
    const LONG builds = read(scene->tlas_built), older = read(scene->tlas_incomplete);
    LONG ring10 = 0;
    unsigned bad = 0;
    for (uint64_t frame = 4; frame < 34; ++frame) {
        const unsigned k = unsigned(frame % 2);
        if (!sender.frame(frame, {placed(8, k)}) || !sun_frame(gpu, link, t, true, px, 1.f, frame) || sun_wrong(px, shift[k], 150))
            ++bad;
        if (frame == 13)
            ring10 = read(scene->tlas_live);
    }
    const LONG ring = read(scene->tlas_live), rebuilt = read(scene->tlas_built) - builds;
    printf("sun ring: 30 frames alternating poses, %u wrong; %ld built; the ring %ld after 10 frames, %ld after 30; %ld traced "
           "with an older one\n", bad, rebuilt, ring10, ring, read(scene->tlas_incomplete) - older);
    check(!bad, "sun ring: 30 frames alternating poses, every one exact");
    check(rebuilt == 30 && ring10 == ring && ring >= 1 && ring <= 12 && read(scene->tlas_incomplete) == older,
          "sun ring: one build per changed frame, the ring steady after its first frames");
    const LONG before = read(scene->tlas_built);
    check(sender.frame(34, {placed(8, 1)}) && sun_frame(gpu, link, t, true, px, 1.f, 34) && !sun_wrong(px, shift[1], 150) &&
              read(scene->tlas_built) == before,
          "sun ring: a frame unchanged builds nothing and traces the same");
    // An alpha-tested shape (its buffer starts with its record; it samples a texture of its own): the helper opens the
    // texture and makes the shape's views (its buffer, then the texture) and a structure whose triangles are candidates.
    // Placed behind the wall, where no ray goes, beside pose 0: the picture stays pose 0's. What a cut-out casts is the
    // cut-out ray's to check.
    struct Cutout { xi12::rt::Record r; Vertex v[4]; uint32_t i[6]; };
    Cutout cutout{};
    cutout.r = {uint32_t(offsetof(Cutout, v)), uint32_t(offsetof(Cutout, i)), uint32_t(sizeof(Vertex)), 0, 4.f, {}};
    for (unsigned v = 0; v < 4; ++v)
        cutout.v[v] = square.v[v], cutout.v[v].p[2] = -45;
    std::memcpy(cutout.i, square.i, sizeof cutout.i);
    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = td.Height = 4;
    td.DepthOrArraySize = td.MipLevels = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    ComPtr<ID3D12Resource> texture;
    wchar_t name[128];
    xi12::rt::asset_texture_name(name, GetCurrentProcessId(), 9, 0);
    const LONG alpha = read(scene->alpha_built), opened = read(scene->alpha_textures_opened);
    check(SUCCEEDED(gpu.dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &td, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                     IID_PPV_ARGS(&texture))) &&
              sender.share(texture.Get(), name) && sender.buffer(9, &cutout, sizeof cutout) && sender.slot([&](xi12::rt::AssetSlot &a) {
                  a.serial = 9, a.geometry_count = 1, a.pose_count = 1, a.texture_count = 1, a.alpha_test = 1, a.epoch = 1;
                  a.geometry[0] = {uint32_t(offsetof(Cutout, v)), 4, uint32_t(sizeof(Vertex)), uint32_t(offsetof(Cutout, i)), 6, 0,
                                   DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, 0, 0};
              }),
          "sun cut-out: the alpha-tested shape and its texture sent");
    for (const double t0 = now_ms(); now_ms() - t0 < 5000 && read(scene->alpha_built) == alpha && !read(scene->asset_failures); Sleep(5))
        link.poll();
    check(read(scene->alpha_built) == alpha + 1 && read(scene->alpha_textures_opened) == opened + 1 && !read(scene->asset_failures),
          "sun cut-out: built, its texture opened once");
    {
        const bool sent = sender.frame(35, {placed(8, 0), placed(9, 0)});
        const LONG instances = read(scene->tlas_instances);
        const bool drawn = sun_frame(gpu, link, t, true, px, 1.f, 35);
        const unsigned wrong = drawn ? sun_wrong(px, 0, 150) : 0;
        // (Three instances: the posed shape stands twice since 7ff1664, this frame's pose for the picture's rays and its
        // first pose for the light meters', and the cut-out once.)
        if (!sent || instances != 3 || !drawn || wrong)
            printf("sun cut-out beside pose 0: frame sent %d, %ld instances in the scene (3 wanted), drawn %d, %u pixels wrong\n", int(sent),
                   instances, int(drawn), wrong);
        check(sent && instances == 3 && drawn && !wrong, "sun cut-out: placed beside pose 0, which still casts exactly");
    }

    // 14. The cut-out ray. Each cut-out its own serial, packed as RtAssets packs one: its record, 4 vertices (colour at
    // +24, its alpha the top byte; uv at +28), 6 indices; a texture t0 when it has one. A square from (x0, y0) to (x1, y1)
    // at z = -5, uv from (u0, v0) to (u1, v1), every vertex's alpha `alpha`.
    struct Cut { xi12::rt::Record r; Vertex v[4]; uint32_t i[6]; };
    const auto cut = [&](float x0, float x1, float y0, float y1, float u0, float u1, float v0, float v1, uint8_t alpha,
                         bool textured, float density) {
        Cut c{};
        c.r = {uint32_t(offsetof(Cut, v)), uint32_t(offsetof(Cut, i)), uint32_t(sizeof(Vertex)), textured ? 0u : xi12::rt::no_texture,
               density, {}};
        const float corner[4][4] = {{x0, y0, u0, v0}, {x1, y0, u1, v0}, {x1, y1, u1, v1}, {x0, y1, u0, v1}};
        const uint32_t colour = uint32_t(alpha) << 24 | 0xFFFFFFu;
        for (unsigned k = 0; k < 4; ++k) {
            c.v[k].p[0] = corner[k][0], c.v[k].p[1] = corner[k][1], c.v[k].p[2] = -5;
            std::memcpy(&c.v[k].rest[3], &colour, 4);
            c.v[k].rest[4] = corner[k][2], c.v[k].rest[5] = corner[k][3];
        }
        std::memcpy(c.i, square.i, sizeof c.i);
        return c;
    };
    // A one-part cut-out sent and built: its texture first when it has one (`width` x `height`, a fill per level).
    const auto send_cut = [&](uint32_t serial, const Cut &c, uint32_t width = 0, uint32_t height = 0,
                              std::initializer_list<Fill> levels = {}) {
        if (levels.size() && !sender.texture(serial, 0, width, height, levels))
            return false;
        const uint32_t format = levels.size() ? DXGI_FORMAT_R8G8B8A8_UNORM : 0u;
        const uint32_t mapping = levels.size() ? D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING : 0u;
        return sender.alpha(serial, &c, sizeof c, [&](xi12::rt::AssetSlot &a) {
            a.geometry_count = 1, a.pose_count = 1, a.texture_count = uint16_t(levels.size() ? 1 : 0);
            a.geometry[0] = {c.r.vertex_offset, 4, uint32_t(sizeof(Vertex)), c.r.index_offset, 6, 0, format, mapping, 0, c.r.texture};
        });
    };
    const auto faded = [&](uint32_t serial, uint32_t fade) {
        xi12::rt::Placement p = placed(serial, 0);
        p.fade = fade;
        return p;
    };
    // A frame's pixels against `expected(x, y)`: +1 in shadow (150), -1 lit (200), 0 not checked. `shadowed`: the pixels
    // darker than 175.
    const auto compare = [](const std::vector<uint8_t> &px, auto expected, unsigned &shadowed, unsigned *lit = nullptr) {
        unsigned wrong = 0;
        shadowed = 0;
        for (uint32_t y = 0; y < kSunSize; ++y)
            for (uint32_t x = 0; x < kSunSize; ++x) {
                const uint8_t *c = px.data() + (size_t(y) * kSunSize + x) * 4;
                shadowed += c[0] < 175;
                const int e = expected(x, y), want = e > 0 ? 150 : 200;
                if (lit)
                    *lit += e < 0;
                const bool off = std::abs(int(c[0]) - want) > 1 || std::abs(int(c[1]) - want) > 1 || std::abs(int(c[2]) - want) > 1;
                if (e && (off || c[3] != 255) && wrong++ < 4)
                    printf("  sun: pixel (%u, %u) is %u %u %u %u, want %d\n", x, y, c[0], c[1], c[2], c[3], want);
            }
        return wrong;
    };
    const auto all_lit = [](uint32_t, uint32_t) { return -1; };
    // The pass's counts for the frame just traced: the helper adds them once its job is done (within its 100 ms rounds).
    // Every earlier pass first: no change over a few rounds.
    uint64_t passes = 0, rays = 0, candidates = 0;
    for (uint64_t p = ~0ull, r, c; p != passes; Sleep(400)) {
        p = passes;
        link.sun_rays(passes, r, c);
    }
    link.sun_rays(passes, rays, candidates);
    const auto counted = [&](uint64_t &frame_rays, uint64_t &frame_candidates) {
        uint64_t p = passes, r = rays, c = candidates;
        for (const double t0 = now_ms(); now_ms() - t0 < 3000 && p == passes; Sleep(1))
            link.sun_rays(p, r, c);
        frame_rays = r - rays, frame_candidates = c - candidates;
        const bool one = p == passes + 1;
        passes = p, rays = r, candidates = c;
        return one;
    };
    constexpr uint64_t kTraced = kSunSize * kSunSize - 25;   // every pixel but the block's: a ray each
    uint64_t frame_rays = 0, frame_candidates = 0;
    unsigned dark = 0, lit = 0;

    // A square with a transparent half: its texture's columns 0-3 clear, 4-7 opaque, the texel centres at the square's
    // edges (so nothing wraps across them): texel alpha exactly 0 up to u = 7/16, exactly 1 from 9/16. Lit behind the
    // hole, shadowed elsewhere; a candidate for each ray that crosses the square.
    check(send_cut(10, cut(kX0, kX1, kY0, kY1, 1 / 16.f, 15 / 16.f, 1 / 16.f, 15 / 16.f, 255, true, 2.65f), 8, 8,
                   {[](uint32_t x, uint32_t, uint8_t *px) { px[0] = px[1] = px[2] = 255, px[3] = x < 4 ? 0 : 255; }}),
          "sun cut-out ray: a square with a transparent half built");
    const auto hole = [](uint32_t x, uint32_t y) {
        if (sun_block(x, y))
            return -1;
        float hx, hy;
        sun_hit(x, y, hx, hy);
        const float inside = sun_inside(hx, hy), u = 1 / 16.f + (hx - kX0) / (kX1 - kX0) * 14 / 16.f;
        return inside < -0.2f || (inside > 0.2f && u < 7 / 16.f - 0.02f) ? -1 : inside > 0.2f && u > 9 / 16.f + 0.02f ? 1 : 0;
    };
    unsigned crossing = 0, near_crossing = 0;   // traced pixels whose ray crosses the square (by a fifth of a unit), or nearly
    for (uint32_t y = 0; y < kSunSize; ++y)
        for (uint32_t x = 0; x < kSunSize; ++x) {
            const int e = sun_expected(x, y);
            crossing += !sun_block(x, y) && e > 0;
            near_crossing += !sun_block(x, y) && e >= 0;
        }
    wrong = ~0u;
    if (sender.frame(36, {placed(10, 0)}) && sun_frame(gpu, link, t, true, px, 1.f, 36) && counted(frame_rays, frame_candidates))
        wrong = compare(px, hole, dark, &lit);
    printf("sun cut-out ray: the half-transparent square, %u pixels in shadow, %u checked lit, %u wrong; %llu rays, %llu candidates "
           "(%u to %u rays cross it)\n", dark, lit, wrong, static_cast<unsigned long long>(frame_rays),
           static_cast<unsigned long long>(frame_candidates), crossing, near_crossing);
    check(!wrong && dark > 0 && dark < shadowed, "sun cut-out ray: lit behind the hole, shadowed elsewhere");
    check(frame_rays == kTraced && frame_candidates >= crossing && frame_candidates <= near_crossing,
          "sun cut-out ray: a ray per traced pixel, a candidate per ray that crosses the cut-out");

    // Without a texture, its vertex alpha alone: 4 x 24/255 rounds to 96 (does not cast), 4 x 25/255 to 100 (casts).
    check(send_cut(11, cut(kX0, kX1, kY0, kY1, 0, 1, 0, 1, 24, false, 0)) &&
              send_cut(12, cut(kX0, kX1, kY0, kY1, 0, 1, 0, 1, 25, false, 0)),
          "sun cut-out ray: untextured squares at vertex alpha 24/255 and 25/255 built");
    wrong = ~0u;
    if (sender.frame(37, {placed(11, 0)}) && sun_frame(gpu, link, t, true, px, 1.f, 37) && counted(frame_rays, frame_candidates))
        wrong = compare(px, all_lit, dark);
    check(!wrong, "sun cut-out ray: vertex alpha 24/255 casts nothing");
    wrong = ~0u;
    dark = 0;
    if (sender.frame(38, {placed(12, 0)}) && sun_frame(gpu, link, t, true, px, 1.f, 38) && counted(frame_rays, frame_candidates))
        wrong = sun_wrong(px, 0, 150, &dark);
    printf("sun cut-out ray: vertex alpha 25/255, %u pixels in shadow, %u wrong\n", dark, wrong);
    check(!wrong && dark == shadowed, "sun cut-out ray: vertex alpha 25/255 casts the square's shadow exactly");

    // The fade: 0 casts nothing, 128 about half the shadow's pixels (the per-pixel dither), 255 all of it.
    wrong = ~0u;
    if (sender.frame(39, {faded(12, 0)}) && sun_frame(gpu, link, t, true, px, 1.f, 39) && counted(frame_rays, frame_candidates))
        wrong = compare(px, all_lit, dark);
    check(!wrong, "sun cut-out ray: fade 0 casts nothing");
    unsigned dithered = 0, inside = 0;
    wrong = ~0u;
    if (sender.frame(40, {faded(12, 128)}) && sun_frame(gpu, link, t, true, px, 1.f, 40) && counted(frame_rays, frame_candidates)) {
        wrong = 0;
        for (uint32_t y = 0; y < kSunSize; ++y)
            for (uint32_t x = 0; x < kSunSize; ++x) {
                const int e = sun_expected(x, y);
                const int v = px[(size_t(y) * kSunSize + x) * 4];
                const bool shade = std::abs(v - 150) <= 1, light = std::abs(v - 200) <= 1;
                if (e < 0 || (e > 0 && sun_block(x, y)))
                    wrong += !light;
                else if (e > 0)
                    ++inside, dithered += shade, wrong += !shade && !light;
            }
    }
    printf("sun cut-out ray: fade 128, %u of the shadow's %u pixels shadowed, %u wrong\n", dithered, inside, wrong);
    check(!wrong && dithered * 100 > inside * 35 && dithered * 100 < inside * 65, "sun cut-out ray: fade 128 shadows about half");
    const std::vector<uint8_t> fade_half = px;   // against another shift's dither below
    wrong = ~0u;
    dark = 0;
    if (sender.frame(41, {faded(12, 255)}) && sun_frame(gpu, link, t, true, px, 1.f, 41) && counted(frame_rays, frame_candidates))
        wrong = sun_wrong(px, 0, 150, &dark);
    check(!wrong && dark == shadowed, "sun cut-out ray: fade 255 casts it all");

    // The texture level from the receiving pixel's footprint: a plane wider than any ray's reach, 3 texels a unit, its
    // level 0 a checker of 4-texel cells (cell (0, 0) clear), its level 1 opaque. On the wall (10 units away) a pixel is
    // about half a texel: level 0, dappled. On a wall 80 units away a pixel is 3.5 to 6 texels: level 1, solid.
    constexpr float kReach = 200 * 3 / 16.f;   // the plane's uv at its edges: 3 texels a unit, 16 texels a repeat
    check(send_cut(13, cut(-200, 200, -200, 200, -kReach, kReach, -kReach, kReach, 255, true, 3), 16, 16,
                   {[](uint32_t x, uint32_t y, uint8_t *px) { px[0] = px[1] = px[2] = 255, px[3] = (x / 4 + y / 4) & 1 ? 255 : 0; },
                    [](uint32_t, uint32_t, uint8_t *px) { px[0] = px[1] = px[2] = px[3] = 255; }}),
          "sun cut-out ray: a checker plane with an opaque level 1 built");
    // Lit where every texel the filter reads is clear (well inside a clear cell); shadowed where at least half are opaque
    // (inside an opaque cell).
    const auto checker = [](uint32_t x, uint32_t y) {
        if (sun_block(x, y))
            return -1;
        float hx, hy;
        sun_hit(x, y, hx, hy);
        const float tx = hx * 3, ty = hy * 3, cx = std::floor(tx / 4), cy = std::floor(ty / 4), ix = tx - 4 * cx, iy = ty - 4 * cy;
        if (((long long)cx + (long long)cy) & 1)
            return ix > 0.1f && ix < 3.9f && iy > 0.1f && iy < 3.9f ? 1 : 0;
        return ix > 0.6f && ix < 3.4f && iy > 0.6f && iy < 3.4f ? -1 : 0;
    };
    unsigned checked_shadow = 0, checked_lit = 0;
    for (uint32_t y = 0; y < kSunSize; ++y)
        for (uint32_t x = 0; x < kSunSize; ++x)
            if (!sun_block(x, y))
                checked_shadow += checker(x, y) > 0, checked_lit += checker(x, y) < 0;
    wrong = ~0u;
    if (sender.frame(42, {placed(13, 0)}) && sun_frame(gpu, link, t, true, px, 1.f, 42) && counted(frame_rays, frame_candidates))
        wrong = compare(px, checker, dark);
    printf("sun cut-out ray: the checker near, %u pixels in shadow (%u checked shadowed, %u checked lit), %u wrong; %llu rays, "
           "%llu candidates\n", dark, checked_shadow, checked_lit, wrong, static_cast<unsigned long long>(frame_rays),
           static_cast<unsigned long long>(frame_candidates));
    check(!wrong && checked_shadow > 1000 && checked_lit > 1000, "sun cut-out ray: the near receiver is dappled (level 0)");
    check(frame_rays == kTraced && frame_candidates == frame_rays, "sun cut-out ray: the plane a candidate once per ray");
    upload_texture(gpu, t.depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize,
                   [](uint32_t, uint32_t, uint8_t *px) { const float v = sun_wall_depth(kFarWall); std::memcpy(px, &v, 4); });
    upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, [](uint32_t x, uint32_t y, uint8_t *px) {
        const float v = sun_block(x, y) ? 2.f : sun_wall_depth(kFarWall);
        std::memcpy(px, &v, 4);
    });
    wrong = ~0u;
    if (sender.frame(43, {placed(13, 0)}) && sun_frame(gpu, link, t, true, px, 1.f, 43) && counted(frame_rays, frame_candidates))
        wrong = compare(px, [](uint32_t x, uint32_t y) { return sun_block(x, y) ? -1 : 1; }, dark);
    printf("sun cut-out ray: the checker far, %u pixels in shadow, %u wrong; %llu rays, %llu candidates\n", dark, wrong,
           static_cast<unsigned long long>(frame_rays), static_cast<unsigned long long>(frame_candidates));
    check(!wrong && frame_rays == kTraced && frame_candidates == frame_rays, "sun cut-out ray: the far receiver is solid (level 1)");

    // A cut-out's own pixel, marked by its negated sun depth, traced whichever way it faces: the light behind the wall,
    // the opaque square behind it too (z = -15, where the light's ray from z = -10 meets it as the square at z = -5 above).
    // Unmarked, the wall faces away from the light and is left alone (no rays); marked, it takes the square's shadow.
    upload_texture(gpu, t.depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize,
                   [](uint32_t, uint32_t, uint8_t *px) { const float v = sun_wall_depth(); std::memcpy(px, &v, 4); });
    upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, [](uint32_t x, uint32_t y, uint8_t *px) {
        const float v = sun_block(x, y) ? 2.f : sun_wall_depth();
        std::memcpy(px, &v, 4);
    });
    const float behind_light[3] = {kToLight[0], kToLight[1], -kToLight[2]};
    xi12::rt::Placement behind = placed(7, 0);
    for (unsigned c = 0; c < 4; ++c)   // moved 10 units along the camera's -z first (row vectors: T x camera)
        behind.world[12 + c] = kCamera[12 + c] - 10 * kCamera[8 + c];
    wrong = ~0u;
    if (sender.frame(44, {behind}) && sun_frame(gpu, link, t, true, px, 1.f, 44, behind_light) && counted(frame_rays, frame_candidates))
        wrong = compare(px, all_lit, dark);
    check(!wrong && frame_rays == 0, "sun cut-out ray: an unmarked wall turned from the light is left alone");
    upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, [](uint32_t x, uint32_t y, uint8_t *px) {
        const float v = sun_block(x, y) ? 2.f : -sun_wall_depth();
        std::memcpy(px, &v, 4);
    });
    wrong = ~0u;
    dark = 0;
    if (sun_frame(gpu, link, t, true, px, 1.f, 44, behind_light) && counted(frame_rays, frame_candidates))
        wrong = sun_wrong(px, 0, 150, &dark);
    printf("sun cut-out ray: a marked wall turned from the light, %u pixels in shadow, %u wrong; %llu rays\n", dark, wrong,
           static_cast<unsigned long long>(frame_rays));
    check(!wrong && dark == shadowed && frame_rays == kTraced,
          "sun cut-out ray: a marked wall turned from the light takes the shadow");

    // The opaque square again, among the cut-outs' views: test 12's shadow exactly, with no candidates.
    upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, [](uint32_t x, uint32_t y, uint8_t *px) {
        const float v = sun_block(x, y) ? 2.f : sun_wall_depth();
        std::memcpy(px, &v, 4);
    });
    wrong = ~0u;
    dark = 0;
    if (sender.frame(45, {placed(7, 0)}) && sun_frame(gpu, link, t, true, px, 1.f, 45) && counted(frame_rays, frame_candidates))
        wrong = sun_wrong(px, 0, 150, &dark);
    check(!wrong && dark == shadowed && frame_rays == kTraced && !frame_candidates,
          "sun cut-out ray: the opaque square unchanged, no candidates");

    // The dither follows the world draws' shift: fade 128 again with the shift moved by a fraction of a pixel (every
    // shadow pixel above still well inside it), a new half of them; a pattern fixed to the pixels would pick the same.
    const float shift2[2] = {kShift[0] + 0.25f, kShift[1] + 0.125f};
    unsigned differ = 0;
    dithered = inside = 0;
    wrong = ~0u;
    if (sender.frame(46, {faded(12, 128)}) && sun_frame(gpu, link, t, true, px, 1.f, 46, kToLight, shift2) &&
        counted(frame_rays, frame_candidates)) {
        wrong = 0;
        for (uint32_t y = 0; y < kSunSize; ++y)
            for (uint32_t x = 0; x < kSunSize; ++x) {
                const int e = sun_expected(x, y);
                const size_t at = (size_t(y) * kSunSize + x) * 4;
                const bool shade = std::abs(px[at] - 150) <= 1, light = std::abs(px[at] - 200) <= 1;
                if (e < 0 || (e > 0 && sun_block(x, y)))
                    wrong += !light;
                else if (e > 0)
                    ++inside, dithered += shade, wrong += !shade && !light, differ += shade != (std::abs(fade_half[at] - 150) <= 1);
            }
    }
    printf("sun cut-out ray: fade 128 at another shift, %u of the shadow's %u pixels shadowed, %u of them not as before, %u wrong\n",
           dithered, inside, differ, wrong);
    check(!wrong && dithered * 100 > inside * 35 && dithered * 100 < inside * 65 && differ * 100 > inside * 25,
          "sun cut-out ray: the fade's dither changes with the shift");

    // A two-part cut-out with two poses and two textures: part 0 the square's left half, sampling texture 0 (clear),
    // part 1 its right half, sampling texture 1 (opaque); its vertices' own positions all 0, its poses the halves and
    // the halves moved kPoseShift. Only the right half casts, in each pose: a ray reads part 1's own record and texture.
    static constexpr float kXm = (kX0 + kX1) / 2;
    struct Split { xi12::rt::Record r[2]; Vertex v[8]; uint32_t i[12]; float pose[2][2][4][3]; };   // pose[part][pose]
    Split split{};
    for (unsigned part = 0; part < 2; ++part) {
        const uint32_t v = uint32_t(offsetof(Split, v) + part * 4 * sizeof(Vertex)), i = uint32_t(offsetof(Split, i) + part * 24);
        split.r[part] = {v, i, uint32_t(sizeof(Vertex)), part, 1.f, {}};
        const float x0 = part ? kXm : kX0, x1 = part ? kX1 : kXm;
        const float corner[4][2] = {{x0, kY0}, {x1, kY0}, {x1, kY1}, {x0, kY1}};
        for (unsigned k = 0; k < 4; ++k) {
            const uint32_t colour = 0xFFFFFFFFu;
            std::memcpy(&split.v[part * 4 + k].rest[3], &colour, 4);
            split.v[part * 4 + k].rest[4] = corner[k][0] / 4, split.v[part * 4 + k].rest[5] = corner[k][1] / 4;
            for (unsigned pose = 0; pose < 2; ++pose) {
                split.pose[part][pose][k][0] = corner[k][0] + (pose ? kPoseShift : 0.f);
                split.pose[part][pose][k][1] = corner[k][1];
                split.pose[part][pose][k][2] = -5;
            }
        }
        std::memcpy(split.i + part * 6, square.i, sizeof square.i);
    }
    check(sender.texture(14, 0, 4, 4, {[](uint32_t, uint32_t, uint8_t *px) { px[0] = px[1] = px[2] = 255, px[3] = 0; }}) &&
              sender.texture(14, 1, 4, 4, {[](uint32_t, uint32_t, uint8_t *px) { px[0] = px[1] = px[2] = px[3] = 255; }}) &&
              sender.alpha(14, &split, sizeof split, [&](xi12::rt::AssetSlot &a) {
                  a.geometry_count = 2, a.pose_count = 2, a.texture_count = 2;
                  for (unsigned part = 0; part < 2; ++part)
                      a.geometry[part] = {split.r[part].vertex_offset, 4, uint32_t(sizeof(Vertex)), split.r[part].index_offset, 6, 0,
                                          DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                          uint32_t(offsetof(Split, pose) + part * sizeof split.pose[0]), part};
              }),
          "sun cut-out ray: a two-part, two-pose cut-out with a texture per part built");
    for (unsigned pose = 0; pose < 2; ++pose) {
        const float dx = pose ? kPoseShift : 0.f;
        const auto right_half = [dx](uint32_t x, uint32_t y) {
            if (sun_block(x, y))
                return -1;
            float hx, hy;
            sun_hit(x, y, hx, hy);
            const float inside = sun_inside(hx - dx, hy), right = hx - dx - kXm;
            return inside < -0.2f || (inside > 0.2f && right < -0.2f) ? -1 : inside > 0.2f && right > 0.2f ? 1 : 0;
        };
        unsigned checked = 0;
        for (uint32_t y = 0; y < kSunSize; ++y)
            for (uint32_t x = 0; x < kSunSize; ++x)
                checked += right_half(x, y) > 0;
        wrong = ~0u;
        if (sender.frame(47 + pose, {placed(14, pose)}) && sun_frame(gpu, link, t, true, px, 1.f, 47 + pose) &&
            counted(frame_rays, frame_candidates))
            wrong = compare(px, right_half, dark);
        printf("sun cut-out ray: the two-part cut-out in pose %u, %u pixels in shadow (%u checked shadowed), %u wrong\n", pose, dark,
               checked, wrong);
        check(!wrong && checked > 30, pose ? "sun cut-out ray: pose 1 of the two-part cut-out, its right half casts"
                                           : "sun cut-out ray: pose 0 of the two-part cut-out, its right half casts");
    }

    // The texture level, checked to within a twentieth of one: a plane wider than any ray's reach, 16 texels a unit, an
    // 8 x 8 texture whose levels 0 and 2 are opaque and 1 and 3 clear, its vertex alpha 48/255 (so it casts where the
    // filtered texel alpha is at least 0.503). On the wall a pixel's footprint across the light is its width (2 x 10 /
    // 128), times the facing (0.94) over its slant to the eye: level 1.23 at the middle (lit) to 2.05 in the corners
    // (shadowed). The same plane at half size placed at scale 2 with twice the density gives the same picture; a frame
    // bias of 1 the inverse; a marked wall takes a pixel's width alone (level 1.32: lit; with a bias of 0.5, shadowed).
    static constexpr float kDensity = 16;
    const auto level_alpha = [](uint32_t x, uint32_t y, bool marked, float bias) {
        const float ax = float(x) - kShift[0], ay = float(y) - kShift[1];
        const float px = (2 * ax / kSunSize - 1) * kWall, py = (1 - 2 * ay / kSunSize) * kWall;
        const float slant = kWall / std::sqrt(px * px + py * py + kWall * kWall);   // dot(n, V)
        float level = std::log2(2 * kWall / kSunSize * (marked ? 1 : kToLight[2] / slant) * kDensity) + bias;
        level = level < 0 ? 0 : level > 3 ? 3 : level;
        const float whole = std::floor(level), f = level - whole;
        return int(whole) & 1 ? f : 1 - f;   // between a clear level and an opaque one, or the other way
    };
    const auto levels_expected = [&](bool marked, float bias) {
        return [=](uint32_t x, uint32_t y) {
            if (sun_block(x, y))
                return -1;
            const float a = level_alpha(x, y, marked, bias);
            return a > 0.55f ? 1 : a < 0.45f ? -1 : 0;
        };
    };
    const Fill opaque = [](uint32_t, uint32_t, uint8_t *px) { px[0] = px[1] = px[2] = px[3] = 255; };
    const Fill clear = [](uint32_t, uint32_t, uint8_t *px) { px[0] = px[1] = px[2] = 255, px[3] = 0; };
    Cut half = cut(-100, 100, -100, 100, 0, 1, 0, 1, 48, true, 2 * kDensity);
    for (Vertex &v : half.v)
        v.p[2] = -2.5f;
    check(send_cut(15, cut(-200, 200, -200, 200, 0, 1, 0, 1, 48, true, kDensity), 8, 8, {opaque, clear, opaque, clear}) &&
              send_cut(16, half, 8, 8, {opaque, clear, opaque, clear}),
          "sun cut-out ray: a plane with alternating levels built, and its half-size copy");
    xi12::rt::Placement doubled = placed(16, 0);
    for (unsigned k = 0; k < 12; ++k)   // scale 2 first (row vectors: S x camera)
        doubled.world[k] *= 2;
    struct LevelCase { const char *what; xi12::rt::Placement placement; bool marked; float bias; };
    const LevelCase level_cases[] = {   // the marked ones last
        {"sun cut-out ray: the levels at scale 1", placed(15, 0), false, 0},
        {"sun cut-out ray: the levels half size at scale 2", doubled, false, 0},
        {"sun cut-out ray: the levels with a frame bias of 1", placed(15, 0), false, 1},
        {"sun cut-out ray: the levels on a marked wall", placed(15, 0), true, 0},
        {"sun cut-out ray: the levels on a marked wall with a frame bias of 0.5", placed(15, 0), true, 0.5f},
    };
    uint64_t level_frame = 49;
    bool marked = false;
    for (const LevelCase &c : level_cases) {
        if (c.marked && !marked) {
            upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, [](uint32_t x, uint32_t y, uint8_t *px) {
                const float v = sun_block(x, y) ? 2.f : -sun_wall_depth();
                std::memcpy(px, &v, 4);
            });
            marked = true;
        }
        const auto expected = levels_expected(c.marked, c.bias);
        unsigned checked_shadow = 0, checked_lit = 0;
        for (uint32_t y = 0; y < kSunSize; ++y)
            for (uint32_t x = 0; x < kSunSize; ++x)
                if (!sun_block(x, y))
                    checked_shadow += expected(x, y) > 0, checked_lit += expected(x, y) < 0;
        wrong = ~0u;
        if (sender.frame(level_frame, {c.placement}, c.bias) && sun_frame(gpu, link, t, true, px, 1.f, level_frame) &&
            counted(frame_rays, frame_candidates))
            wrong = compare(px, expected, dark);
        ++level_frame;
        printf("%s, %u pixels in shadow (%u checked shadowed, %u checked lit), %u wrong; %llu rays, %llu candidates\n", c.what,
               dark, checked_shadow, checked_lit, wrong, static_cast<unsigned long long>(frame_rays),
               static_cast<unsigned long long>(frame_candidates));
        // Unmarked: shadowed corners and a lit middle (or the other way), thousands of each; marked: all one or the other.
        const bool both = checked_shadow > 2000 && checked_lit > 2000, one = checked_shadow + checked_lit > kTraced - 100;
        check(!wrong && frame_rays == kTraced && frame_candidates == frame_rays && (c.marked ? one : both), c.what);
    }

    // 15. Bodies cast. The pool made as the renderer
    // makes it (a shared buffer named for the link and a serial); a body's world-space positions and its 32-bit triangle
    // list written into it on our queue before the hand-off (as the renderer's copies are, at the cut); the slot's table
    // naming them. The helper builds them in that hand-off's job, and the sun pass traces them where the scenery let
    // the light through.
    upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, [](uint32_t x, uint32_t y, uint8_t *px) {
        const float v = sun_block(x, y) ? 2.f : sun_wall_depth();
        std::memcpy(px, &v, 4);
    });
    // 12 again, as under Wine: the square shared as the renderer shares a shape there (a texture, mirror.hpp), which the
    // helper copies into a buffer of its own before the build. The same shadow exactly.
    wrong = ~0u;
    dark = 0;
    if (sender.shape(107, &square, sizeof square, 4, uint32_t(offsetof(Square, i)), 6, 0, true) && sender.frame(54, {placed(107)}) &&
        sun_frame(gpu, link, t, true, px, 1.f, 54) && counted(frame_rays, frame_candidates))
        wrong = sun_wrong(px, 0, 150, &dark);
    printf("sun under Wine: the square shared as a texture, %u pixels in shadow, %u wrong; %llu rays\n", dark, wrong,
           static_cast<unsigned long long>(frame_rays));
    check(!wrong && dark == shadowed && frame_rays == kTraced, "sun under Wine: a shape shared as a texture casts exactly as from a buffer");
    constexpr uint64_t kPool = 77;
    constexpr UINT64 kPoolBytes = 8u << 20;   // (room for a crowd of 128 bodies of 3 000 triangles)
    ComPtr<ID3D12Resource> pool;
    {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = kPoolBytes;
        d.Height = d.DepthOrArraySize = d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        look::object_name(name, link.mapping(), L"bodies", kPool);
        check(SUCCEEDED(gpu.dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &d, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                         IID_PPV_ARGS(&pool))) && sender.share(pool.Get(), name),
              "bodies: the pool made and shared");
    }
    // Into the pool at `at`, on our queue (the pool common before and after, as the helper takes it).
    const auto pool_write = [&](UINT64 at, const void *data, UINT64 bytes, ID3D12Resource *into = nullptr) {
        into = into ? into : pool.Get();
        ComPtr<ID3D12Resource> up = buffer(gpu.dev.Get(), D3D12_HEAP_TYPE_UPLOAD, bytes);
        uint8_t *p = nullptr;
        up->Map(0, nullptr, reinterpret_cast<void **>(&p));
        std::memcpy(p, data, size_t(bytes));
        up->Unmap(0, nullptr);
        ID3D12GraphicsCommandList *l = gpu.open();
        barrier(l, into, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        l->CopyBufferRegion(into, at, up.Get(), 0, bytes);
        barrier(l, into, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        gpu.wait(gpu.submit());
    };
    // The square of test 12 as a body at view z = `z`, moved `dx` along x: its four positions at `at` (12 bytes each).
    const auto body_square = [&](UINT64 at, float dx, float z, ID3D12Resource *into = nullptr) {
        float p[4][3];
        const float corner[4][2] = {{kX0, kY0}, {kX1, kY0}, {kX1, kY1}, {kX0, kY1}};
        for (unsigned k = 0; k < 4; ++k)
            world(corner[k][0] + dx, corner[k][1], z, p[k]);
        pool_write(at, p, sizeof p, into);
    };
    constexpr uint32_t kSquare = 0, kSquareList = 4096, kOther = 8192, kOtherList = 12288;
    pool_write(kSquareList, square.i, sizeof square.i);
    pool_write(kOtherList, square.i, sizeof square.i);
    body_square(kSquare, 0, -5);
    const auto body = [](uint32_t positions, uint32_t indices, uint32_t fade) { return look::Body{1, positions, 4, indices, 6, fade}; };
    uint64_t body_rays = 0;
    const auto counted_bodies = [&](uint64_t &frame_rays, uint64_t &frame_body_rays) {
        uint64_t candidates_now = 0, builds = 0, rays_now = 0;
        double total = 0, most = 0;
        unsigned bodies_now = 0, triangles_now = 0;
        const bool one = counted(frame_rays, candidates_now);
        link.body_stats(builds, total, most, rays_now, bodies_now, triangles_now);
        frame_body_rays = rays_now - body_rays;
        body_rays = rays_now;
        return one;
    };
    {
        uint64_t b = 0, r = 0;
        double total = 0, most = 0;
        unsigned n = 0, tri = 0;
        link.body_stats(b, total, most, body_rays, n, tri);
    }
    uint64_t frame_body_rays = 0;
    // No scenery (a frame with no placements): only the body casts, exactly the square's shadow, each traced pixel's ray
    // a body's ray.
    check(sender.frame(60, {}), "bodies: a frame without scenery sent");
    wrong = ~0u;
    dark = 0;
    if (sun_frame(gpu, link, t, true, px, 1.f, 60, kToLight, kShift, kPool, {body(kSquare, kSquareList, 255)}) &&
        counted_bodies(frame_rays, frame_body_rays))
        wrong = sun_wrong(px, 0, 150, &dark);
    printf("bodies: the square as a body with no scenery, %u pixels in shadow, %u wrong; %llu rays, %llu of them the bodies'\n", dark,
           wrong, static_cast<unsigned long long>(frame_rays), static_cast<unsigned long long>(frame_body_rays));
    check(!wrong && dark == shadowed && frame_rays == kTraced && frame_body_rays == kTraced,
          "bodies: a body's shadow on the wall exactly, with no scenery");
    // The same, as under Wine: the pool shared as the renderer shares it there (mirror.hpp: a texture the pool's rows are
    // copied into before each hand-off, which the helper copies into a buffer of its own at each job's start). The same
    // shadow exactly, and the next frame, moved, it follows; then the helper takes the first pool back.
    {
        constexpr uint64_t kMirrored = 78;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = kPoolBytes;
        d.Height = d.DepthOrArraySize = d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        uint32_t w = 0, h = 0;
        xi12::mirror::size(kPoolBytes, w, h);
        ComPtr<ID3D12Resource> source, mirrored;
        look::object_name(name, link.mapping(), L"bodies", kMirrored);
        check(SUCCEEDED(gpu.dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                         IID_PPV_ARGS(&source))) &&
                  SUCCEEDED(xi12::mirror::make(gpu.dev.Get(), w, h, D3D12_RESOURCE_STATE_COMMON, IID_PPV_ARGS(&mirrored))) &&
                  sender.share(mirrored.Get(), name),
              "bodies under Wine: the pool and its texture made, the texture shared");
        const auto mirror_pool = [&] {   // every row (the renderer copies only the rows it wrote)
            std::vector<bool> rows(h, true);
            ID3D12GraphicsCommandList *l = gpu.open();
            barrier(l, mirrored.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            xi12::mirror::copy_rows(l, mirrored.Get(), source.Get(), rows, true);
            barrier(l, mirrored.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
            gpu.wait(gpu.submit());
        };
        pool_write(kSquareList, square.i, sizeof square.i, source.Get());
        body_square(kSquare, 0, -5, source.Get());
        mirror_pool();
        unsigned moved_wrong = ~0u, moved_dark = 0;
        uint64_t moved_body_rays = 0;
        wrong = ~0u;
        dark = 0;
        if (sun_frame(gpu, link, t, true, px, 1.f, 60, kToLight, kShift, kMirrored, {body(kSquare, kSquareList, 255)}) &&
            counted_bodies(frame_rays, frame_body_rays))
            wrong = sun_wrong(px, 0, 150, &dark);
        body_square(kSquare, kPoseShift, -5, source.Get());
        mirror_pool();
        if (sun_frame(gpu, link, t, true, px, 1.f, 60, kToLight, kShift, kMirrored, {body(kSquare, kSquareList, 255)}) &&
            counted_bodies(frame_rays, moved_body_rays))
            moved_wrong = sun_wrong(px, kPoseShift, 150, &moved_dark);
        printf("bodies under Wine: the pool shared as a texture, %u pixels in shadow, %u wrong, %llu bodies' rays; moved, %u, %u wrong, "
               "%llu\n", dark, wrong, static_cast<unsigned long long>(frame_body_rays), moved_dark, moved_wrong,
               static_cast<unsigned long long>(moved_body_rays));
        check(!wrong && dark == shadowed && frame_body_rays == kTraced && !moved_wrong && moved_dark == in_shadow[1] &&
                  moved_body_rays == kTraced,
              "bodies under Wine: a pool shared as a texture casts exactly as from a buffer, and follows a move");
    }
    // The next frame the body moved (its positions rewritten in its block): the shadow follows exactly, the old place lit.
    body_square(kSquare, kPoseShift, -5);
    wrong = ~0u;
    dark = 0;
    unsigned ghost = 0;
    if (sun_frame(gpu, link, t, true, px, 1.f, 60, kToLight, kShift, kPool, {body(kSquare, kSquareList, 255)}) &&
        counted_bodies(frame_rays, frame_body_rays)) {
        wrong = sun_wrong(px, kPoseShift, 150, &dark);
        for (uint32_t y = 0; y < kSunSize; ++y)
            for (uint32_t x = 0; x < kSunSize; ++x)
                ghost += sun_expected(x, y) > 0 && sun_expected(x, y, kPoseShift) < 0 && px[(size_t(y) * kSunSize + x) * 4] < 175;
    }
    printf("bodies: moved, %u pixels in shadow, %u wrong, %u dark where it was\n", dark, wrong, ghost);
    check(!wrong && dark == in_shadow[1] && !ghost, "bodies: moved the next frame, the shadow follows exactly and the old place is lit");
    body_square(kSquare, 0, -5);
    // No bodies in the table (the pool named), or bodies with no pool: nothing casts (and with no scenery, no pass).
    unsigned lit_wrong = 0;
    check(sun_frame(gpu, link, t, true, px, 1.f, 60, kToLight, kShift, kPool, {}), "bodies: a frame with no bodies handed off");
    lit_wrong += compare(px, all_lit, dark);
    check(sun_frame(gpu, link, t, true, px, 1.f, 60, kToLight, kShift, 0, {body(kSquare, kSquareList, 255)}),
          "bodies: a frame with bodies but no pool handed off");
    lit_wrong += compare(px, all_lit, dark);
    check(!lit_wrong, "bodies: a count of 0, or no pool, casts nothing");
    // The fade: 0 casts nothing, 128 about half the shadow's pixels (the dither), 255 all of it.
    check(sun_frame(gpu, link, t, true, px, 1.f, 60, kToLight, kShift, kPool, {body(kSquare, kSquareList, 0)}) && !compare(px, all_lit, dark),
          "bodies: fade 0 casts nothing");
    dithered = inside = 0;
    wrong = ~0u;
    if (sun_frame(gpu, link, t, true, px, 1.f, 60, kToLight, kShift, kPool, {body(kSquare, kSquareList, 128)}) &&
        counted_bodies(frame_rays, frame_body_rays)) {
        wrong = 0;
        for (uint32_t y = 0; y < kSunSize; ++y)
            for (uint32_t x = 0; x < kSunSize; ++x) {
                const int e = sun_expected(x, y);
                const int v = px[(size_t(y) * kSunSize + x) * 4];
                const bool shade = std::abs(v - 150) <= 1, light = std::abs(v - 200) <= 1;
                if (e < 0 || (e > 0 && sun_block(x, y)))
                    wrong += !light;
                else if (e > 0)
                    ++inside, dithered += shade, wrong += !shade && !light;
            }
    }
    printf("bodies: fade 128, %u of the shadow's %u pixels shadowed, %u wrong\n", dithered, inside, wrong);
    check(!wrong && dithered * 100 > inside * 35 && dithered * 100 < inside * 65, "bodies: fade 128 shadows about half");
    wrong = ~0u;
    dark = 0;
    if (sun_frame(gpu, link, t, true, px, 1.f, 60, kToLight, kShift, kPool, {body(kSquare, kSquareList, 255)}) &&
        counted_bodies(frame_rays, frame_body_rays))
        wrong = sun_wrong(px, 0, 150, &dark);
    check(!wrong && dark == shadowed, "bodies: fade 255 casts it all");
    // Scenery and a body that cast the same shadow darken each pixel once; the bodies' rays only where the scenery's found
    // nothing. Moved apart, each casts its own (the union, each pixel once).
    check(sender.frame(61, {placed(7, 0)}), "bodies: the scenery square sent again");
    wrong = ~0u;
    dark = 0;
    if (sun_frame(gpu, link, t, true, px, 1.f, 61, kToLight, kShift, kPool, {body(kSquare, kSquareList, 255)}) &&
        counted_bodies(frame_rays, frame_body_rays))
        wrong = sun_wrong(px, 0, 150, &dark);
    printf("bodies: the scenery square and the body in one place, %u pixels in shadow, %u wrong; %llu rays, %llu of them the bodies'\n",
           dark, wrong, static_cast<unsigned long long>(frame_rays), static_cast<unsigned long long>(frame_body_rays));
    check(!wrong && dark == shadowed && frame_rays == kTraced && frame_body_rays == kTraced - shadowed,
          "bodies: scenery and a body over one pixel darken it once; the bodies' ray only where the scenery's missed");
    body_square(kSquare, kPoseShift, -5);
    const auto either = [](uint32_t x, uint32_t y) {
        if (sun_block(x, y))
            return -1;
        const int a = sun_expected(x, y), b = sun_expected(x, y, kPoseShift);
        return a > 0 || b > 0 ? 1 : a < 0 && b < 0 ? -1 : 0;
    };
    wrong = ~0u;
    if (sun_frame(gpu, link, t, true, px, 1.f, 61, kToLight, kShift, kPool, {body(kSquare, kSquareList, 255)}) &&
        counted_bodies(frame_rays, frame_body_rays))
        wrong = compare(px, either, dark);
    check(!wrong && dark == shadowed + in_shadow[1], "bodies: the scenery square and the moved body, each its own shadow, each pixel once");
    body_square(kSquare, 0, -5);
    // A body's own pixels (marked: their sun depth negated, their term above 0) are traced from their point whichever way
    // they face: with the light behind the wall, shadowed by the scenery square behind it, and by a body square there.
    upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, [](uint32_t x, uint32_t y, uint8_t *px) {
        const float v = sun_block(x, y) ? 2.f : -sun_wall_depth();
        std::memcpy(px, &v, 4);
    });
    check(sender.frame(62, {behind}), "bodies: the scenery square behind the wall sent");
    wrong = ~0u;
    dark = 0;
    if (sun_frame(gpu, link, t, true, px, 1.f, 62, behind_light, kShift, kPool, {body(kSquare, kSquareList, 255)}) &&
        counted_bodies(frame_rays, frame_body_rays))
        wrong = sun_wrong(px, 0, 150, &dark);
    check(!wrong && dark == shadowed && frame_rays == kTraced, "bodies: a marked body pixel shadowed by the scenery");
    body_square(kOther, 0, -15);
    wrong = ~0u;
    dark = 0;
    if (sun_frame(gpu, link, t, true, px, 1.f, 60, behind_light, kShift, kPool,
                  {body(kSquare, kSquareList, 255), body(kOther, kOtherList, 255)}) &&
        counted_bodies(frame_rays, frame_body_rays))
        wrong = sun_wrong(px, 0, 150, &dark);
    printf("bodies: marked pixels behind another body, %u pixels in shadow, %u wrong; %llu bodies' rays\n", dark, wrong,
           static_cast<unsigned long long>(frame_body_rays));
    check(!wrong && dark == shadowed && frame_body_rays == kTraced, "bodies: a marked body pixel shadowed by another body");
    // A body's own pixels on a closed body: a box whose front face is the wall (the marked pixels on it), 2 units deep and
    // wider than the view. With the light in front they are lit, at 3 degrees of grazing too (no acne from the body's own
    // triangles), and another body in front shadows them exactly. With the light behind them (they face away from it,
    // their term above 0, as near a character's light-to-shadow line) the box's own far side shadows them: self-shadowing
    // is on, so on a low-poly body the line follows its facets (a recorded limit).
    constexpr uint32_t kBox = 16384, kBoxList = 20480;
    {
        float p[8][3];
        for (unsigned k = 0; k < 8; ++k)   // bit 0: x, bit 1: y, bit 2: the back
            world(k & 1 ? 12.f : -12.f, k & 2 ? 12.f : -12.f, k & 4 ? -12.f : -10.f, p[k]);
        pool_write(kBox, p, sizeof p);
        const uint32_t faces[6][4] = {{0, 1, 3, 2}, {4, 6, 7, 5}, {0, 4, 5, 1}, {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 5, 7, 3}};
        uint32_t list[36];
        for (unsigned f = 0; f < 6; ++f) {
            const uint32_t *q = faces[f];
            const uint32_t two[6] = {q[0], q[1], q[2], q[0], q[2], q[3]};
            std::memcpy(list + f * 6, two, sizeof two);
        }
        pool_write(kBoxList, list, sizeof list);
    }
    const look::Body box{2, kBox, 8, kBoxList, 36, 255};
    const float grazing[3] = {0.99875f, 0.f, 0.05f};   // 2.9 degrees off the wall
    const auto all_dark = [](uint32_t x, uint32_t y) { return sun_block(x, y) ? -1 : 1; };
    check(sender.frame(63, {}), "bodies: a frame without scenery sent again");
    const struct {
        const char *what;
        const float *to_light;
        bool square;
        int expect;   // 1: the square's shadow, 0: all lit, -1: all dark
    } box_cases[] = {
        {"bodies: a body's own pixels facing the light, not shadowed by its own triangles", kToLight, false, 0},
        {"bodies: a body's own pixels at 3 degrees of grazing light, not shadowed by its own triangles (no acne)", grazing, false, 0},
        {"bodies: a body's own pixels shadowed by another body in front of them, exactly", kToLight, true, 1},
        {"bodies: a body's own pixels facing away from the light, shadowed by its own far side (self-shadowing)", behind_light, false, -1},
    };
    for (const auto &c : box_cases) {
        std::vector<look::Body> bodies = {box};
        if (c.square)
            bodies.push_back(body(kSquare, kSquareList, 255));
        wrong = ~0u;
        dark = 0;
        if (sun_frame(gpu, link, t, true, px, 1.f, 63, c.to_light, kShift, kPool, bodies) && counted_bodies(frame_rays, frame_body_rays))
            wrong = c.expect > 0 ? sun_wrong(px, 0, 150, &dark) : c.expect < 0 ? compare(px, all_dark, dark) : compare(px, all_lit, dark);
        printf("%s: %u pixels in shadow, %u wrong; %llu bodies' rays\n", c.what, dark, wrong, static_cast<unsigned long long>(frame_body_rays));
        check(!wrong && frame_body_rays == kTraced && dark == (c.expect > 0 ? shadowed : c.expect < 0 ? unsigned(kTraced) : 0u), c.what);
    }
    upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, [](uint32_t x, uint32_t y, uint8_t *px) {
        const float v = sun_block(x, y) ? 2.f : sun_wall_depth();
        std::memcpy(px, &v, 4);
    });
    // A pool serial the helper cannot open casts nothing and fails nothing (the scenery still casts); a body outside the
    // pool is left out; the right pool afterwards still casts.
    check(sun_frame(gpu, link, t, true, px, 1.f, 60, kToLight, kShift, 9999, {body(kSquare, kSquareList, 255)}) &&
              !compare(px, all_lit, dark) && link.state() == LookLink::Ready,
          "bodies: an unknown pool casts nothing, and the link stays in use");
    check(link.bodies_refused(9999) && !link.bodies_refused(kPool),
          "bodies: the helper names the pool it could not open (the renderer then stops its bodies' work for the link)");
    wrong = ~0u;
    if (sun_frame(gpu, link, t, true, px, 1.f, 61, kToLight, kShift, 9999, {body(kSquare, kSquareList, 255)}) &&
        counted_bodies(frame_rays, frame_body_rays))
        wrong = sun_wrong(px, 0, 150, &dark);
    check(!wrong && dark == shadowed && !frame_body_rays, "bodies: an unknown pool beside the scenery, the scenery's shadow alone");
    check(sun_frame(gpu, link, t, true, px, 1.f, 60, kToLight, kShift, kPool,
                    {look::Body{1, uint32_t(kPoolBytes - 24), 4, kSquareList, 6, 255}, look::Body{1, kSquare, 4, uint32_t(kPoolBytes - 12), 6, 255}}) &&
              !compare(px, all_lit, dark),
          "bodies: bodies outside the pool are left out");
    wrong = ~0u;
    if (sun_frame(gpu, link, t, true, px, 1.f, 60, kToLight, kShift, kPool, {body(kSquare, kSquareList, 255)}) &&
        counted_bodies(frame_rays, frame_body_rays))
        wrong = sun_wrong(px, 0, 150, &dark);
    check(!wrong && dark == shadowed && link.state() == LookLink::Ready, "bodies: the right pool afterwards casts exactly");

    // Synthetic crowds: bodies of `columns` x `rows` positions (a body-sized sheet, bent a little; 1 500 triangles at
    // 26 x 31, 3 000 at 31 x 51), written into the pool from 64 KB on; `place` puts body b's grid point (c, r) in view space.
    constexpr uint32_t kCrowdAt = 64u << 10;
    const auto crowd_of = [&](uint32_t count, uint32_t columns, uint32_t rows, auto place) {
        const uint32_t vertices = columns * rows, indices = (columns - 1) * (rows - 1) * 6;
        std::vector<uint32_t> grid;
        for (uint32_t r = 0; r + 1 < rows; ++r)
            for (uint32_t c = 0; c + 1 < columns; ++c) {
                const uint32_t v = r * columns + c;
                for (uint32_t i : {v, v + 1, v + columns, v + 1, v + columns + 1, v + columns})
                    grid.push_back(i);
            }
        const uint32_t bytes = ((vertices * 12 + indices * 4) + 255) & ~255u;
        std::vector<look::Body> crowd;
        std::vector<uint8_t> block(bytes);
        for (uint32_t b = 0; b < count; ++b) {
            float *p = reinterpret_cast<float *>(block.data());
            for (uint32_t r = 0; r < rows; ++r)
                for (uint32_t c = 0; c < columns; ++c, p += 3) {
                    float v[3];
                    place(b, c, r, v);
                    world(v[0], v[1], v[2], p);
                }
            std::memcpy(block.data() + vertices * 12, grid.data(), grid.size() * 4);
            const uint32_t at = kCrowdAt + b * bytes;
            pool_write(at, block.data(), block.size());
            crowd.push_back({b + 100, at, vertices, at + vertices * 12, indices, 255});
        }
        return crowd;
    };
    // Far to the side, where no ray goes (rows of 10, 3 units apart).
    const auto aside = [](uint32_t b, uint32_t c, uint32_t r, float *v) {
        v[0] = 500.f + 3.f * float(b % 10) + 0.03f * float(c), v[1] = 0.06f * float(r), v[2] = -20.f - 3.f * float(b / 10) + 0.01f * float(c * r % 7);
    };
    // Each build's time once its job has run (10 jobs first to warm up, then 60 timed): the median, the fastest, the
    // slowest; the crowd casts nowhere the rays go.
    const auto crowd_builds = [&](const std::vector<look::Body> &crowd, const char *what) {
        uint64_t builds = 0, rays = 0;
        double total = 0, most = 0;
        unsigned bodies = 0, triangles = 0, frames_wrong = 0, missed = 0;
        gpu.wait(gpu.value);
        link.body_stats(builds, total, most, rays, bodies, triangles);
        std::vector<double> times;
        for (unsigned f = 0; f < 70; ++f) {
            const uint64_t before_builds = builds;
            const double before_total = total;
            if (!sun_frame(gpu, link, t, true, px, 1.f, 60, kToLight, kShift, kPool, crowd) || compare(px, all_lit, dark))
                ++frames_wrong;
            for (const double t0 = now_ms(); now_ms() - t0 < 1000 && builds == before_builds; Sleep(1))
                link.body_stats(builds, total, most, rays, bodies, triangles);
            if (builds != before_builds + 1)
                ++missed;
            else if (f >= 10)
                times.push_back(total - before_total);
        }
        std::sort(times.begin(), times.end());
        const double median = times.empty() ? 0 : times[times.size() / 2];
        uint32_t all = 0;
        for (const look::Body &b : crowd)
            all += b.index_count / 3;
        printf("bodies: %s, %zu bodies x %u triangles (%u in all): %zu builds timed after 10, %.3f ms of GPU time a build at the "
               "median (the gate 0.3 ms), %.3f ms the fastest, %.3f ms the slowest; the last build %u bodies, %u triangles; %u "
               "frames wrong, %u builds not seen\n", what, crowd.size(), crowd.empty() ? 0u : crowd[0].index_count / 3, all,
               times.size(), median, times.empty() ? 0.0 : times.front(), times.empty() ? 0.0 : times.back(), bodies, triangles,
               frames_wrong, missed);
        check(times.size() == 60 && !missed && bodies == crowd.size() && triangles == all && !frames_wrong,
              (std::string("bodies: ") + what + ", built in each of 70 jobs, casts nowhere the rays go").c_str());
        return median;
    };
    crowd_builds(crowd_of(60, 26, 31, aside), "the crowd the gate was set for");
    crowd_builds(crowd_of(look::max_bodies, 26, 31, aside), "a crowd at the cap");
    crowd_builds(crowd_of(look::max_bodies, 31, 51, aside), "a crowd at the cap, twice the triangles");
    gpu.wait(gpu.value);

    // 16. The sun's check view: each pixel coloured by what the
    // pass did with it, each frame first drawn as the picture (which the view leaves exactly as it was) and then in the
    // view. Test 12's wall and square (traced: lit, shadowed); its marked wall with the light behind (marked: lit,
    // shadowed); the unmarked wall with the light behind (turned from the light, never traced: the view's test ray clear,
    // or blocked by the square 1, 5 or 25 units behind the wall); the light grazing the wall at 0.05 (a partial weight:
    // lit, and shadowed by a tall plane beside the wall); the block whose sun depth does not match (left: the picture at
    // 30 %).
    struct Side { Vertex v[4]; uint32_t i[6]; };   // the tall plane at view x = 12, beside the wall and toward the camera
    const Side side{{{{12, -30, -12}, {}}, {{12, 30, -12}, {}}, {{12, 30, 0}, {}}, {{12, -30, 0}, {}}}, {0, 1, 2, 0, 2, 3}};
    const LONG side_built = read(scene->assets_built);
    check(sender.buffer(17, &side, sizeof side) && sender.slot([&](xi12::rt::AssetSlot &a) {
              a.serial = 17, a.geometry_count = 1, a.pose_count = 1, a.epoch = 1;
              a.geometry[0] = {0, 4, uint32_t(sizeof(Vertex)), uint32_t(offsetof(Side, i)), 6, 0, 0, 0, 0, xi12::rt::no_texture};
          }),
          "sun view: the tall plane beside the wall sent");
    for (const double t0 = now_ms(); now_ms() - t0 < 5000 && read(scene->assets_built) == side_built; Sleep(5))
        link.poll();
    check(read(scene->assets_built) == side_built + 1 && !read(scene->asset_failures), "sun view: the tall plane built");
    // The square `depth` units behind the wall (view z = -10 - depth): moved 5 + depth along the camera's -z.
    const auto behind_by = [&](float depth) {
        xi12::rt::Placement p = placed(7, 0);
        for (unsigned c = 0; c < 4; ++c)
            p.world[12 + c] = kCamera[12 + c] - (5 + depth) * kCamera[8 + c];
        return p;
    };
    // The classes as the view names them (look_protocol.hpp SunClass), and the picture each leaves (the term 50 off 200:
    // all of it, or at the grazing light about half).
    enum {
        Skipped, MarkedLit, MarkedShadowed, Lit, Shadowed, PartLit, PartShadowed, TurnedClear, TurnedNear, TurnedMid, TurnedFar, NoShare,
        Classes
    };
    static_assert(Classes == look::sun_classes, "the view's classes as the helper counts them");
    const auto picture_of = [](int k) { return k == Shadowed || k == MarkedShadowed ? 150 : k == PartShadowed ? 175 : 200; };
    const float grazing_light[3] = {0.99875f, 0.f, 0.05f};   // the wall faces it by 0.05: half the term at a hit
    // A case's class at pixel (x, y), -1 not checked (within a fifth of a unit of a shadow's edge); `depth`: how far
    // behind the wall the square is (0: not behind it).
    using Expected = int (*)(uint32_t x, uint32_t y, float depth);
    const Expected by_square = [](uint32_t x, uint32_t y, float) {
        const int e = sun_expected(x, y);
        return sun_block(x, y) ? int(Skipped) : e > 0 ? int(Shadowed) : e < 0 ? int(Lit) : -1;
    };
    const Expected by_marked = [](uint32_t x, uint32_t y, float) {
        const int e = sun_expected(x, y);
        return sun_block(x, y) ? int(Skipped) : e > 0 ? int(MarkedShadowed) : e < 0 ? int(MarkedLit) : -1;
    };
    const Expected by_behind = [](uint32_t x, uint32_t y, float depth) {
        if (sun_block(x, y))
            return int(Skipped);
        const float in = depth > 0 ? sun_inside_behind(x, y, depth) : -1;
        const int blocked = depth < 2 ? TurnedNear : depth < 20 ? TurnedMid : TurnedFar;
        return in > 0.2f ? blocked : in < -0.2f ? int(TurnedClear) : -1;
    };
    const Expected all_part_lit = [](uint32_t x, uint32_t y, float) { return sun_block(x, y) ? int(Skipped) : int(PartLit); };
    const Expected all_part_shadowed = [](uint32_t x, uint32_t y, float) { return sun_block(x, y) ? int(Skipped) : int(PartShadowed); };
    struct ViewCase {
        const char *what;
        std::vector<xi12::rt::Placement> placements;
        const float *to_light;
        bool marked;
        Expected expected;
        float depth;
    };
    const ViewCase view_cases[] = {
        {"sun view: the wall facing the light, lit and shadowed by the square", {placed(7, 0)}, kToLight, false, by_square, 0},
        {"sun view: the marked wall, the light behind, lit and shadowed by the square", {behind_by(5)}, behind_light, true, by_marked, 0},
        {"sun view: the wall turned from the light, nothing behind it", {placed(7, 0)}, behind_light, false, by_behind, 0},
        {"sun view: the wall turned from the light, the square 1 unit behind", {behind_by(1)}, behind_light, false, by_behind, 1},
        {"sun view: the wall turned from the light, the square 5 units behind", {behind_by(5)}, behind_light, false, by_behind, 5},
        {"sun view: the wall turned from the light, the square 25 units behind", {behind_by(25)}, behind_light, false, by_behind, 25},
        {"sun view: the light grazing the wall, a partial weight, lit", {placed(7, 0)}, grazing_light, false, all_part_lit, 0},
        {"sun view: the light grazing the wall, a partial weight, shadowed by the tall plane", {placed(7, 0), placed(17, 0)},
         grazing_light, false, all_part_shadowed, 0},
    };
    const Fill unmarked_wall = [](uint32_t x, uint32_t y, uint8_t *px) {
        const float v = sun_block(x, y) ? 2.f : sun_wall_depth();
        std::memcpy(px, &v, 4);
    };
    const Fill marked_wall = [](uint32_t x, uint32_t y, uint8_t *px) {
        const float v = sun_block(x, y) ? 2.f : -sun_wall_depth();
        std::memcpy(px, &v, 4);
    };
    for (uint64_t p = ~0ull, r, c; p != passes; Sleep(400)) {   // the crowds' passes counted first (as for test 14)
        p = passes;
        link.sun_rays(passes, r, c);
    }
    link.sun_rays(passes, rays, candidates);
    const std::wstring helper_log = g_exe.substr(0, g_exe.find_last_of(L"\\/") + 1) + L"xiris-helper.log";
    long view_log_from = 0;   // the helper's log up to this case
    if (FILE *f = _wfsopen(helper_log.c_str(), L"rb", _SH_DENYNO)) {
        if (!std::fseek(f, 0, SEEK_END))
            view_log_from = std::ftell(f);
        std::fclose(f);
    }
    uint64_t view_frame = 70;
    bool view_marked = false;
    for (const ViewCase &c : view_cases) {
        if (c.marked != view_marked)
            upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, c.marked ? marked_wall : unmarked_wall);
        view_marked = c.marked;
        // The frame's casters, then the frame as the picture: each checked pixel as its class leaves it.
        unsigned checked = 0;
        wrong = ~0u;
        if (sender.frame(view_frame, c.placements) && sun_frame(gpu, link, t, true, px, 1.f, view_frame, c.to_light) &&
            counted(frame_rays, frame_candidates)) {
            wrong = 0;
            for (uint32_t y = 0; y < kSunSize; ++y)
                for (uint32_t x = 0; x < kSunSize; ++x) {
                    const int k = c.expected(x, y, c.depth);
                    if (k < 0)
                        continue;
                    ++checked;
                    const uint8_t *p = px.data() + (size_t(y) * kSunSize + x) * 4;
                    const int want = picture_of(k), slack = k == PartShadowed ? 2 : 1;
                    if ((std::abs(p[0] - want) > slack || std::abs(p[1] - want) > slack || std::abs(p[2] - want) > slack || p[3] != 255) &&
                        wrong++ < 4)
                        printf("  sun view: pixel (%u, %u) of the picture is %u %u %u %u, want %d\n", x, y, p[0], p[1], p[2], p[3], want);
                }
        }
        printf("%s, as the picture: %u pixels checked, %u wrong; %llu rays\n", c.what, checked, wrong,
               static_cast<unsigned long long>(frame_rays));
        check(!wrong && checked > 1000, (std::string(c.what) + ", as the picture").c_str());
        // The same frame in the view: each checked pixel in its class's colour; every pixel in one class's colour, as
        // many in each as the pass counted (all 128 x 128, the block's 25 left alone); the classes that take the term
        // off exactly the pixels the picture darkened; the same rays as the picture (the test rays are the view's own).
        const std::vector<uint8_t> picture = px;
        const uint64_t picture_rays = frame_rays;
        uint64_t view_passes = 0, view_passes_after = 0, before_classes[look::sun_classes]{}, classes[look::sun_classes]{};
        link.sun_classes(view_passes, before_classes);
        unsigned colours[Classes + 1]{}, against_picture = 0;   // pixels by the class their colour names (the last: none)
        checked = 0;
        wrong = ~0u;
        if (sun_frame(gpu, link, t, true, px, 1.f, view_frame, c.to_light, kShift, 0, {}, 1) &&
            counted(frame_rays, frame_candidates)) {
            link.sun_classes(view_passes_after, classes);
            wrong = 0;
            for (uint32_t y = 0; y < kSunSize; ++y)
                for (uint32_t x = 0; x < kSunSize; ++x) {
                    const size_t at = (size_t(y) * kSunSize + x) * 4;
                    const uint8_t *p = px.data() + at;
                    int named = Classes;
                    for (int k = 0; k < Classes && named == Classes; ++k)
                        if (sun_view_matches(p, k, k == PartLit || k == PartShadowed ? 0.5f : 1.f))
                            named = k;
                    ++colours[named];
                    const bool takes = named == MarkedShadowed || named == Shadowed || named == PartShadowed;
                    against_picture += takes != (picture[at] < 195);
                    const int k = c.expected(x, y, c.depth);
                    if (k < 0)
                        continue;
                    ++checked;
                    if (named != k && wrong++ < 4)
                        printf("  sun view: pixel (%u, %u) of the view is %u %u %u %u (class %d), want class %d\n", x, y, p[0], p[1], p[2],
                               p[3], named, k);
                }
        }
        bool counts_right = view_passes_after == view_passes + 1 && !colours[Classes];
        uint64_t all = 0;
        for (unsigned k = 0; k < look::sun_classes; ++k) {
            const uint64_t n = classes[k] - before_classes[k];
            all += n;
            counts_right = counts_right && n == colours[k];
        }
        counts_right = counts_right && all == uint64_t(kSunSize) * kSunSize && colours[Skipped] == 25;
        printf("%s, in the view: %u pixels checked, %u wrong, %u against the picture; by class (counted / by colour):", c.what,
               checked, wrong, against_picture);
        for (unsigned k = 0; k < look::sun_classes; ++k)
            if (classes[k] - before_classes[k] || colours[k])
                printf(" %u: %llu / %u", k, static_cast<unsigned long long>(classes[k] - before_classes[k]), colours[k]);
        printf("; %u in no class's colour; %llu rays (as the picture: %llu)\n", colours[Classes],
               static_cast<unsigned long long>(frame_rays), static_cast<unsigned long long>(picture_rays));
        check(!wrong && checked > 1000 && !against_picture, (std::string(c.what) + ", in the view's colours").c_str());
        check(counts_right && frame_rays == picture_rays && !frame_candidates,
              (std::string(c.what) + ", the view's counts by class, the picture's rays").c_str());
        ++view_frame;
    }
    if (view_marked)
        upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, unmarked_wall);
    // The helper's log line, once a second while the view is drawn (its last line here covers the case's last frames).
    {
        std::string text, line;
        for (const double t0 = now_ms(); now_ms() - t0 < 3000 && text.find("sun view: hand-off") == std::string::npos; Sleep(100)) {
            link.poll();
            text.clear();
            if (FILE *f = _wfsopen(helper_log.c_str(), L"rb", _SH_DENYNO)) {
                if (!std::fseek(f, view_log_from, SEEK_SET)) {
                    char chunk[4096];
                    for (size_t n; (n = std::fread(chunk, 1, sizeof chunk, f)) > 0;)
                        text.append(chunk, n);
                }
                std::fclose(f);
            }
        }
        const size_t at = text.rfind("sun view: hand-off");
        line = at == std::string::npos ? std::string() : text.substr(at, text.find('\n', at) - at);
        printf("sun view: the helper's last line: %s\n", line.empty() ? "(none)" : line.c_str());
        check(!line.empty() && line.find("turned from the light") != std::string::npos, "sun view: the helper logs the view's classes");
    }
    // 17. Faces turned from the sun take other objects' shadows (the
    // turned faces' rule), on at a gate of 2 units. (a) Test 16's wall turned from the light, the square 1, 5 and 25 units
    // behind it, or nothing: shadowed at full weight where the square is at the gate or beyond (5, 25), left alone at 1;
    // the view's classes as the rule decided them; the rule's counts. (b) A convex low-poly ridge (smooth normals 20
    // degrees off its facets) at a 10-degree sun, nothing else around: its turned facet that still carries the game's sun
    // term is traced and not shadowed by its own ridge, whose way through from those faces is under the gate; at a gate
    // of 0.25 its own rock does shadow them (the facets the gate keeps away); at 8 times its size, its own rock shadows
    // them wherever their way through passes the gate (the gate's limit, recorded). (c) The light grazing the wall at
    // 0.05: the tall plane's shadow at full weight (test 16's half without the rule), and at the half again where the
    // facing is uncertain (a coarse depth step). The rule's line in the helper's log. Not the reference build's frames
    // (--golden): the rule is off in all of those.
    {
        std::wstring golden;
        golden.swap(g_golden);
        constexpr float kGate = 2.f;
        uint64_t rule_seen[4]{};
        link.sun_turned(rule_seen[0], rule_seen[1], rule_seen[2], rule_seen[3]);
        uint64_t rule[4]{};   // the last frame's: passes, turned faces shadowed, partial pixels, partial pixels shadowed
        const auto ruled = [&] {   // after counted(): the rule's counts are in before the pass is
            uint64_t now[4]{};
            link.sun_turned(now[0], now[1], now[2], now[3]);
            for (unsigned k = 0; k < 4; ++k)
                rule[k] = now[k] - rule_seen[k], rule_seen[k] = now[k];
        };
        // A frame's pixels against `want(x, y)` (-1 not checked; within 1, a faded shadow's 175 within 2 as test 16's),
        // and those darker than 175.
        const auto picture_wrong = [&](auto want, unsigned &dark_now) {
            unsigned bad = 0;
            dark_now = 0;
            for (uint32_t y = 0; y < kSunSize; ++y)
                for (uint32_t x = 0; x < kSunSize; ++x) {
                    const uint8_t *p = px.data() + (size_t(y) * kSunSize + x) * 4;
                    dark_now += p[0] < 175;
                    const int v = want(x, y), slack = v == 175 ? 2 : 1;
                    if (v >= 0 && (std::abs(p[0] - v) > slack || std::abs(p[1] - v) > slack || std::abs(p[2] - v) > slack || p[3] != 255) &&
                        bad++ < 4)
                        printf("  sun turned: pixel (%u, %u) is %u %u %u %u, want %d\n", x, y, p[0], p[1], p[2], p[3], v);
                }
            return bad;
        };
        // (a) The wall turned from the light (its sun depth unmarked, as test 16 leaves it).
        const struct { float depth; bool shadowed; } walls[] = {{0, false}, {1, false}, {5, true}, {25, true}};
        for (const auto &c : walls) {
            const std::vector<xi12::rt::Placement> placements = {c.depth > 0 ? behind_by(c.depth) : placed(7, 0)};
            const auto want = [&c](uint32_t x, uint32_t y) {
                if (sun_block(x, y))
                    return 200;
                const float in = c.shadowed ? sun_inside_behind(x, y, c.depth) : -1;
                return in > 0.2f ? 150 : in < -0.2f ? 200 : -1;
            };
            unsigned inside = 0;   // the pixels well inside the square's shadow (checked dark; its edge not checked)
            for (uint32_t y = 0; y < kSunSize; ++y)
                for (uint32_t x = 0; x < kSunSize; ++x)
                    inside += want(x, y) == 150;
            unsigned bad = ~0u, dark_now = 0;
            if (sender.frame(view_frame, placements) &&
                sun_frame(gpu, link, t, true, px, 1.f, view_frame, behind_light, kShift, 0, {}, 0, false, kGate) &&
                counted(frame_rays, frame_candidates)) {
                ruled();
                bad = picture_wrong(want, dark_now);
            }
            printf("sun turned: the wall turned from the light, the square %.0f units behind, the rule on: %u pixels in shadow (%u "
                   "well inside it), %u wrong; %llu rays; the rule's counts: %llu passes, %llu faces shadowed, %llu at a partial "
                   "facing\n", c.depth, dark_now, inside, bad, static_cast<unsigned long long>(frame_rays),
                   static_cast<unsigned long long>(rule[0]), static_cast<unsigned long long>(rule[1]),
                   static_cast<unsigned long long>(rule[2]));
            const std::string what = std::string("sun turned: the wall turned from the light, ") +
                                     (c.depth > 0 ? "the square " + std::to_string(int(c.depth)) + " units behind" : "nothing behind");
            check(!bad && frame_rays == kTraced && (c.shadowed ? inside > 150 && dark_now >= inside : !inside && !dark_now),
                  (what + (c.shadowed ? ": shadowed at full weight (at the gate or beyond)" : ": left as the game lit it")).c_str());
            check(rule[0] == 1 && rule[1] == dark_now && !rule[2] && !rule[3], (what + ": the rule's counts").c_str());
            // In the view: the faces it shadowed in their distance colour, the rest clear (the square at 1 unit is passed
            // over: nearer than the gate), exactly where the picture darkened; every pixel counted in one class.
            uint64_t vp = 0, vp_after = 0, before_classes[look::sun_classes]{}, classes[look::sun_classes]{};
            link.sun_classes(vp, before_classes);
            unsigned wrong_view = ~0u, against = 0;
            if (sun_frame(gpu, link, t, true, px, 1.f, view_frame, behind_light, kShift, 0, {}, 1, false, kGate) &&
                counted(frame_rays, frame_candidates)) {
                ruled();
                link.sun_classes(vp_after, classes);
                wrong_view = 0;
                const int blocked = c.depth < 20 ? TurnedMid : TurnedFar;
                for (uint32_t y = 0; y < kSunSize; ++y)
                    for (uint32_t x = 0; x < kSunSize; ++x) {
                        const uint8_t *p = px.data() + (size_t(y) * kSunSize + x) * 4;
                        const int v = want(x, y), k = sun_block(x, y) ? int(Skipped) : v == 150 ? blocked : v == 200 ? int(TurnedClear) : -1;
                        const bool takes = sun_view_matches(p, blocked, 1.f);
                        against += !sun_block(x, y) && v >= 0 && takes != (v == 150);
                        if (k >= 0 && !sun_view_matches(p, k, 1.f) && wrong_view++ < 4)
                            printf("  sun turned: pixel (%u, %u) of the view is %u %u %u %u, want class %d\n", x, y, p[0], p[1], p[2],
                                   p[3], k);
                    }
            }
            const uint64_t clear = classes[TurnedClear] - before_classes[TurnedClear],
                           shadowed_classes = classes[TurnedNear] + classes[TurnedMid] + classes[TurnedFar] -
                                              before_classes[TurnedNear] - before_classes[TurnedMid] - before_classes[TurnedFar];
            printf("sun turned: ... in the view: %u wrong, %u against the picture; %llu clear, %llu shadowed by the rule\n", wrong_view,
                   against, static_cast<unsigned long long>(clear), static_cast<unsigned long long>(shadowed_classes));
            check(!wrong_view && !against && vp_after == vp + 1 && shadowed_classes == dark_now && clear + shadowed_classes == kTraced &&
                      rule[0] == 1 && rule[1] == dark_now,
                  (what + ", in the view's colours and counts").c_str());
            ++view_frame;
        }
        // (b) The ridge: its own pictures (the term from its smooth normals), its shape as a caster, and it alone.
        ridge_raster(kShift);
        upload_texture(gpu, t.depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize,
                       [](uint32_t x, uint32_t y, uint8_t *p) { std::memcpy(p, &g_ridge.depth[size_t(y) * kSunSize + x], 4); });
        upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, [](uint32_t x, uint32_t y, uint8_t *p) {
            const size_t i = size_t(y) * kSunSize + x;
            const float v = g_ridge.facet[i] < 0 ? 2.f : g_ridge.depth[i];
            std::memcpy(p, &v, 4);
        });
        upload_texture(gpu, t.sun_term.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, kSunSize, kSunSize, [](uint32_t x, uint32_t y, uint8_t *p) {
            p[0] = p[1] = p[2] = g_ridge.term[size_t(y) * kSunSize + x], p[3] = 0;
        });
        struct RidgeShape { Vertex v[10]; uint32_t i[24]; };
        RidgeShape ridge{};
        for (int k = 0; k < 5; ++k) {
            float y = 0, z = 0;
            ridge_vertex(k, y, z);
            ridge.v[2 * k] = {{-kRidgeX, y, z}, {}};
            ridge.v[2 * k + 1] = {{kRidgeX, y, z}, {}};
        }
        for (uint32_t k = 0; k < 4; ++k) {   // facet k: its two long edges' ends
            const uint32_t quad[6] = {2 * k, 2 * k + 1, 2 * k + 3, 2 * k, 2 * k + 3, 2 * k + 2};
            std::memcpy(ridge.i + 6 * k, quad, sizeof quad);
        }
        const LONG ridge_built = read(scene->assets_built);
        check(sender.buffer(18, &ridge, sizeof ridge) && sender.slot([&](xi12::rt::AssetSlot &a) {
                  a.serial = 18, a.geometry_count = 1, a.pose_count = 1, a.epoch = 1;
                  a.geometry[0] = {0, 10, uint32_t(sizeof(Vertex)), uint32_t(offsetof(RidgeShape, i)), 24, 0, 0, 0, 0,
                                   xi12::rt::no_texture};
              }),
              "sun turned: the ridge sent");
        for (const double t0 = now_ms(); now_ms() - t0 < 5000 && read(scene->assets_built) == ridge_built; Sleep(5))
            link.poll();
        check(read(scene->assets_built) == ridge_built + 1 && !read(scene->asset_failures), "sun turned: the ridge built");
        // Its faces that carry a term: all on the facet turned from the light; their way through the ridge, the longest.
        unsigned with_term = 0, other_facets = 0;
        float through = 0;
        for (size_t i = 0; i < size_t(kSunSize) * kSunSize; ++i)
            if (g_ridge.term[i]) {
                ++with_term, other_facets += g_ridge.facet[i] != 2;
                through = (std::max)(through, g_ridge.through[i]);
            }
        const auto ridge_lit = [](uint32_t, uint32_t) { return 200; };
        unsigned bad = ~0u, dark_now = 0;
        uint64_t rays_off = ~0ull;
        if (sender.frame(view_frame, {placed(18, 0)}) && sun_frame(gpu, link, t, true, px, 1.f, view_frame, kRidgeLight) &&
            counted(frame_rays, frame_candidates)) {
            rays_off = frame_rays;
            bad = picture_wrong(ridge_lit, dark_now);
        }
        check(!bad && !rays_off && with_term > 500 && !other_facets && through > 0.5f && through < kGate,
              "sun turned: the ridge's turned facet carries the game's term and, without the rule, is left as the game lit it");
        bad = ~0u;
        if (sun_frame(gpu, link, t, true, px, 1.f, view_frame, kRidgeLight, kShift, 0, {}, 0, false, kGate) &&
            counted(frame_rays, frame_candidates)) {
            ruled();
            bad = picture_wrong(ridge_lit, dark_now);
        }
        const uint64_t ridge_rays = frame_rays, own_at_gate = rule[1];
        unsigned own_small = ~0u, dark_small = 0;
        if (sun_frame(gpu, link, t, true, px, 1.f, view_frame, kRidgeLight, kShift, 0, {}, 0, false, 0.25f) &&
            counted(frame_rays, frame_candidates)) {
            ruled();
            own_small = unsigned(rule[1]);
            picture_wrong([](uint32_t, uint32_t) { return -1; }, dark_small);
        }
        unsigned shaded_small = 0;   // the faces whose term the ridge's own rock took off at the small gate
        for (size_t i = 0; i < size_t(kSunSize) * kSunSize; ++i)
            shaded_small += g_ridge.term[i] && px[i * 4] < 200;
        printf("sun turned: the ridge at a 10-degree sun, the rule on at the gate of %.2f units: %u pixels of its turned facet carry "
               "the game's term (their way through the ridge toward the light at most %.2f units), %llu traced, %u wrong, %llu "
               "shadowed by their own ridge; at a gate of 0.25 units %u of them are (the facets the gate keeps away)\n", kGate,
               with_term, through, static_cast<unsigned long long>(ridge_rays), bad, static_cast<unsigned long long>(own_at_gate),
               own_small);
        check(!bad && ridge_rays == with_term && !own_at_gate,
              "sun turned: no turned facet of the ridge is shadowed by its own ridge, its way through under the gate");
        check(own_small > with_term / 2 && own_small == shaded_small,
              "sun turned: at a gate of 0.25 units the ridge's own rock shadows its turned facet (what the gate keeps away)");
        {   // In the view at the gate: the turned facet clear (yellow) wherever it carries a term.
            uint64_t vp = 0, vp_after = 0, before_classes[look::sun_classes]{}, classes[look::sun_classes]{};
            link.sun_classes(vp, before_classes);
            unsigned wrong_view = ~0u;
            if (sun_frame(gpu, link, t, true, px, 1.f, view_frame, kRidgeLight, kShift, 0, {}, 1, false, kGate) &&
                counted(frame_rays, frame_candidates)) {
                ruled();
                link.sun_classes(vp_after, classes);
                wrong_view = 0;
                for (size_t i = 0; i < size_t(kSunSize) * kSunSize; ++i)
                    wrong_view += g_ridge.term[i] && !sun_view_matches(px.data() + i * 4, TurnedClear, 1.f);
            }
            check(!wrong_view && vp_after == vp + 1 && classes[TurnedClear] - before_classes[TurnedClear] == with_term &&
                      classes[TurnedNear] + classes[TurnedMid] + classes[TurnedFar] ==
                          before_classes[TurnedNear] + before_classes[TurnedMid] + before_classes[TurnedFar],
                  "sun turned: in the view the ridge's turned facet is clear (left as the game lit it) at the gate");
        }
        ++view_frame;
        {   // The ridge at 8 times its size about the camera (the same picture and term; facets about 33 units wide, the
            // ways through 8 times as long). The gate is a distance, not the face's own surface: wherever the way
            // through the face's own rock passes the gate, the rock shadows the face (from just past the gate on, a hard
            // step inside the facet). The gate's limit, recorded as it is (an own-surface rule is not built).
            constexpr float kScale = 8.f;
            ridge_raster(kShift, kScale);
            upload_texture(gpu, t.depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize,
                           [](uint32_t x, uint32_t y, uint8_t *p) { std::memcpy(p, &g_ridge.depth[size_t(y) * kSunSize + x], 4); });
            upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, [](uint32_t x, uint32_t y, uint8_t *p) {
                const size_t i = size_t(y) * kSunSize + x;
                const float v = g_ridge.facet[i] < 0 ? 2.f : g_ridge.depth[i];
                std::memcpy(p, &v, 4);
            });
            xi12::rt::Placement big = placed(18, 0);
            for (unsigned k = 0; k < 12; ++k)   // the scale first (row vectors: S x camera)
                big.world[k] *= kScale;
            unsigned big_term = 0, past = 0, under = 0;   // the pixels with a term; their way through past the gate, under it
            float through_big = 0;
            for (size_t i = 0; i < size_t(kSunSize) * kSunSize; ++i)
                if (g_ridge.term[i]) {
                    ++big_term, past += g_ridge.through[i] > kGate + 0.1f, under += g_ridge.through[i] < kGate;
                    through_big = (std::max)(through_big, g_ridge.through[i]);
                }
            unsigned big_bad = ~0u, against = ~0u, shaded = 0, dark_big = 0;
            uint64_t big_rays = ~0ull;
            if (sender.frame(view_frame, {big}) &&
                sun_frame(gpu, link, t, true, px, 1.f, view_frame, kRidgeLight, kShift, 0, {}, 0, false, kGate) &&
                counted(frame_rays, frame_candidates)) {
                ruled();
                big_rays = frame_rays;
                big_bad = picture_wrong([](uint32_t x, uint32_t y) { return g_ridge.term[size_t(y) * kSunSize + x] ? -1 : 200; },
                                        dark_big);
                against = 0;   // shadowed where the way through is under the gate, or lit where it is past it
                for (size_t i = 0; i < size_t(kSunSize) * kSunSize; ++i)
                    if (g_ridge.term[i]) {
                        const bool dark = px[i * 4] < 200;
                        shaded += dark;
                        against += g_ridge.through[i] > kGate + 0.1f ? !dark : g_ridge.through[i] < kGate ? dark : false;
                    }
            }
            printf("sun turned: the ridge at %.0f times its size (facets %.1f units wide), the rule on at the gate of %.2f units: of "
                   "its %u pixels with the game's term (their way through the ridge toward the light at most %.2f units; %u past "
                   "the gate, %u under it), %u shadowed by their own ridge (%.0f %%), %u against the way through, %u wrong "
                   "elsewhere; %llu traced, the rule counted %llu\n", kScale, 2 * kRidgeR * std::sin(20 * kRad) * kScale, kGate,
                   big_term, through_big, past, under, shaded, big_term ? 100.0 * shaded / big_term : 0.0, against, big_bad,
                   static_cast<unsigned long long>(big_rays), static_cast<unsigned long long>(rule[1]));
            check(!big_bad && !against && big_term == with_term && big_rays == with_term && shaded == rule[1] && past > with_term / 2,
                  "sun turned: the ridge at 8 times its size: its own rock shadows its turned facet wherever the way through "
                  "passes the gate (the gate's limit, recorded)");
            ++view_frame;
        }
        upload_texture(gpu, t.depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize,
                       [](uint32_t, uint32_t, uint8_t *p) { const float v = sun_wall_depth(); std::memcpy(p, &v, 4); });
        upload_texture(gpu, t.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, unmarked_wall);
        upload_texture(gpu, t.sun_term.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, kSunSize, kSunSize,
                       [](uint32_t, uint32_t, uint8_t *p) { p[0] = p[1] = p[2] = 50, p[3] = 0; });
        // (c) The light grazing the wall (facing 0.05): with the rule, the tall plane's shadow at full weight (150) and
        // the light alone leaves it lit; without, the fade's half (175), as test 16. With the rule and a depth step 1 024
        // times as coarse (the facing from depths as uncertain as at a few hundred units: one step across one pixel about
        // 0.39), the fade's half again: the fade only goes where the facing is certain.
        const auto all_at = [](int v) { return [v](uint32_t x, uint32_t y) { return sun_block(x, y) ? 200 : v; }; };
        constexpr float kStep = 1.f / 16777216.f;
        const struct { const char *what; std::vector<xi12::rt::Placement> placements; float gate; int want; float step; } grazing[] = {
            {"sun turned: the light grazing the wall, the rule on: the tall plane's shadow at full weight", {placed(7, 0), placed(17, 0)}, kGate, 150, kStep},
            {"sun turned: the light grazing the wall, the rule off: the tall plane's shadow faded to half", {placed(7, 0), placed(17, 0)}, 0, 175, kStep},
            {"sun turned: the light grazing the wall, the rule on, nothing in its way: lit", {placed(7, 0)}, kGate, 200, kStep},
            {"sun turned: the light grazing the wall, the rule on, its facing uncertain (a depth step 1 024 times as coarse): the "
             "tall plane's shadow faded to half, as without the rule", {placed(7, 0), placed(17, 0)}, kGate, 175, 1024 * kStep},
        };
        for (const auto &c : grazing) {
            bad = ~0u;
            if (sender.frame(view_frame, c.placements) &&
                sun_frame(gpu, link, t, true, px, 1.f, view_frame, grazing_light, kShift, 0, {}, 0, false, c.gate, c.step) &&
                counted(frame_rays, frame_candidates)) {
                if (c.gate > 0)
                    ruled();
                bad = picture_wrong(all_at(c.want), dark_now);
            }
            printf("%s: %u wrong, %u darker than 175; the rule's counts %llu passes, %llu pixels at a partial facing, %llu of them "
                   "shadowed\n", c.what, bad, dark_now, static_cast<unsigned long long>(c.gate > 0 ? rule[0] : 0),
                   static_cast<unsigned long long>(c.gate > 0 ? rule[2] : 0), static_cast<unsigned long long>(c.gate > 0 ? rule[3] : 0));
            check(!bad && frame_rays == kTraced && (c.gate <= 0 || (rule[0] == 1 && !rule[1] && rule[2] == kTraced &&
                                                                    rule[3] == (c.want < 200 ? kTraced : 0))),
                  c.what);
            if (c.gate > 0 && c.want < 200) {   // in the view: shadowed at the weight it took (full: no white mix), counted as partial
                const float weight = c.want == 150 ? 1.f : 0.5f;
                uint64_t vp = 0, vp_after = 0, before_classes[look::sun_classes]{}, classes[look::sun_classes]{};
                link.sun_classes(vp, before_classes);
                unsigned wrong_view = ~0u;
                if (sun_frame(gpu, link, t, true, px, 1.f, view_frame, grazing_light, kShift, 0, {}, 1, false, c.gate, c.step) &&
                    counted(frame_rays, frame_candidates)) {
                    ruled();
                    link.sun_classes(vp_after, classes);
                    wrong_view = 0;
                    for (uint32_t y = 0; y < kSunSize; ++y)
                        for (uint32_t x = 0; x < kSunSize; ++x)
                            wrong_view += !sun_view_matches(px.data() + (size_t(y) * kSunSize + x) * 4,
                                                            sun_block(x, y) ? int(Skipped) : int(PartShadowed), weight);
                }
                check(!wrong_view && vp_after == vp + 1 && classes[PartShadowed] - before_classes[PartShadowed] == kTraced,
                      weight == 1 ? "sun turned: in the view the grazing wall's shadow at full colour, counted at a partial facing"
                                  : "sun turned: in the view the uncertain grazing wall's shadow lighter by its fade, counted at a partial facing");
            }
            ++view_frame;
        }
        // The rule's line in the helper's log, once a second while it is on: its last line, once one names the gate of 2
        // units (a line written just after the ridge's pass at 0.25 names that gate).
        std::string line;
        for (const double t0 = now_ms(); now_ms() - t0 < 3000 && line.find("gate 2.00 units") == std::string::npos; Sleep(100)) {
            link.poll();
            std::string text;
            if (FILE *f = _wfsopen(helper_log.c_str(), L"rb", _SH_DENYNO)) {
                if (!std::fseek(f, view_log_from, SEEK_SET)) {
                    char chunk[4096];
                    for (size_t n; (n = std::fread(chunk, 1, sizeof chunk, f)) > 0;)
                        text.append(chunk, n);
                }
                std::fclose(f);
            }
            const size_t at = text.rfind("sun turned: hand-off");
            line = at == std::string::npos ? std::string() : text.substr(at, text.find('\n', at) - at);
        }
        printf("sun turned: the helper's last line: %s\n", line.empty() ? "(none)" : line.c_str());
        check(!line.empty() && line.find("taken into a shadow") != std::string::npos && line.find("gate 2.00 units") != std::string::npos,
              "sun turned: the helper logs what the rule changed");
        g_golden.swap(golden);
    }
    // 18 to 26. Our own sun and moon light (Slot::sun_own):
    // the term is our scenery's own share of the light, from its true face, and each pixel of ours with a term is traced
    // from its exact point (the generation's surface picture: the exact clip w and the true face normal), lifted along
    // that face, at full weight; marked pixels as before. The inputs are synthetic, as the raster writes them (g_own). Not
    // the reference build's frames (--golden): our own light is off in all of those, and the frames here without it are
    // new ones.
    {
        std::wstring golden;
        golden.swap(g_golden);
        constexpr float kStep = 1.f / 16777216.f;
        for (uint64_t p = ~0ull, r, c; p != passes; Sleep(400)) {   // every earlier pass counted first (as for test 14)
            p = passes;
            link.sun_rays(passes, r, c);
        }
        link.sun_rays(passes, rays, candidates);
        uint64_t rule_before[4]{}, rule_after[4]{};   // the turned faces' rule's counts, which our own light never adds to
        link.sun_turned(rule_before[0], rule_before[1], rule_before[2], rule_before[3]);
        // One frame of the generation's pictures with our own light (or without it, the same frame as before), the casters
        // of scene frame `frame`, its counts waited for.
        const auto own_frame = [&](uint64_t frame, const float *to_light, uint32_t view = 0, bool own = true, float strength = 1.f,
                                   const float *at_shift = kShift, float turned = 0) {
            return sun_frame(gpu, link, t, true, px, strength, frame, to_light, at_shift, 0, {}, view, false, turned, kStep, own) &&
                   counted(frame_rays, frame_candidates);
        };
        // The frame's pixels against `want(x, y)` (-1: not checked): each channel within `slack`, alpha 255.
        const auto own_wrong = [&](auto want, int slack = 1) {
            unsigned bad = 0;
            for (uint32_t y = 0; y < kSunSize; ++y)
                for (uint32_t x = 0; x < kSunSize; ++x) {
                    const int v = want(x, y);
                    const uint8_t *p = px.data() + (size_t(y) * kSunSize + x) * 4;
                    if (v >= 0 && (std::abs(p[0] - v) > slack || std::abs(p[1] - v) > slack || std::abs(p[2] - v) > slack || p[3] != 255) &&
                        bad++ < 4)
                        printf("  sun own: pixel (%u, %u) is %u %u %u %u, want %d\n", x, y, p[0], p[1], p[2], p[3], v);
                }
            return bad;
        };
        const auto differ = [](const std::vector<uint8_t> &a, const std::vector<uint8_t> &b) {   // the pixels not byte for byte equal
            if (a.size() != b.size())
                return ~0u;
            unsigned n = 0;
            for (size_t i = 0; i < a.size(); i += 4)
                n += std::memcmp(a.data() + i, b.data() + i, 4) != 0;
            return n;
        };
        const auto scaled = [&](uint32_t serial, float s) {   // a shape placed `s` times as large about the camera (S x camera)
            xi12::rt::Placement p = placed(serial, 0);
            for (unsigned k = 0; k < 12; ++k)
                p.world[k] *= s;
            return p;
        };
        const uint64_t all_pixels = uint64_t(kSunSize) * kSunSize;

        // 18. The exact point: test 12's wall (10 units away, its true face toward the camera), the square, the block where
        // our scenery's depth is not the final one. With our own light: test 12's shadow within 1, the block left alone, a
        // ray for each pixel of ours with a term; against the same frame without it, within 1 but at the shadow's very edge
        // (within a fifth of a unit, where the exact point and the one rebuilt from depths may fall either side).
        own_wall(kWall, 50);
        own_upload(gpu, t);
        {
            const uint64_t frame = view_frame++;
            unsigned bad = ~0u, apart = ~0u, at_edge = 0;
            uint64_t rays_off = ~0ull;
            dark = 0;
            if (sender.frame(frame, {placed(7, 0)}) && own_frame(frame, kToLight, 0, false)) {
                const std::vector<uint8_t> off = px;
                rays_off = frame_rays;
                if (own_frame(frame, kToLight)) {
                    bad = sun_wrong(px, 0, 150, &dark);
                    apart = 0;
                    for (uint32_t y = 0; y < kSunSize; ++y)
                        for (uint32_t x = 0; x < kSunSize; ++x) {
                            const size_t at = (size_t(y) * kSunSize + x) * 4;
                            const bool other = std::abs(px[at] - off[at]) > 1 || std::abs(px[at + 1] - off[at + 1]) > 1 ||
                                               std::abs(px[at + 2] - off[at + 2]) > 1 || px[at + 3] != off[at + 3];
                            if (sun_expected(x, y))
                                apart += other;
                            else
                                at_edge += other;
                        }
                }
            }
            printf("sun own: test 12's wall and square from the exact point, %u pixels in shadow (test 12: %u), %u wrong; against "
                   "the frame without our own light %u pixels apart, %u at the shadow's very edge; %llu rays (without it %llu)\n",
                   dark, shadowed, bad, apart, at_edge, static_cast<unsigned long long>(frame_rays),
                   static_cast<unsigned long long>(rays_off));
            check(!bad && frame_rays == kTraced && !frame_candidates && rays_off == kTraced,
                  "sun own: test 12's shadow from the exact point, the mismatched depth left alone, a ray for each pixel of ours with a term");
            check(!apart, "sun own: test 12's frame as without our own light, within 1 but at the shadow's very edge");
        }

        // 19. Edge-on receivers: a wall facing the camera (itself a caster too, wider than the view) lit from the side at a
        // grazing angle, facing the light by 0.01, 0.05 and 0.2, its term as small as the raster's would be (250 x the
        // facing: 3, 13 and 50); a fin beside it, from view y -2 to 3, casts a band across it. At 10, 100 and 500 units (all
        // of it scaled about the camera), each at three shifts: inside the band every pixel is the colour less its whole
        // term (no fade), outside it as it was (no shadow from its own plane: the start lifted along its true face), each
        // row one value (no crosshatch), a ray each. Turned 0.01 from the light its term is 0: left alone, no rays.
        const Side edge_wall{{{{-15, -15, -10}, {}}, {{15, -15, -10}, {}}, {{15, 15, -10}, {}}, {{-15, 15, -10}, {}}}, {0, 1, 2, 0, 2, 3}};
        const Side fin{{{{12, -2, -12}, {}}, {{12, 3, -12}, {}}, {{12, 3, 0}, {}}, {{12, -2, 0}, {}}}, {0, 1, 2, 0, 2, 3}};
        check(sender.shape(19, &edge_wall, sizeof edge_wall, 4, uint32_t(offsetof(Side, i)), 6) &&
                  sender.shape(20, &fin, sizeof fin, 4, uint32_t(offsetof(Side, i)), 6),
              "sun own: the edge-on wall and the fin beside it built");
        {
            const float shifts[3][2] = {{kShift[0], kShift[1]}, {kShift[0] + 0.25f, kShift[1] + 0.125f}, {0.4f, 0.7f}};
            for (const float s : {1.f, 10.f, 50.f}) {
                const uint64_t frame = view_frame++;
                const bool sent = sender.frame(frame, {scaled(19, s), scaled(20, s)});
                for (const float facing : {0.01f, 0.05f, 0.2f, -0.01f}) {
                    const int term = facing > 0 ? int(std::floor(250 * facing + 0.5f)) : 0;
                    own_wall(kWall * s, uint8_t(term), false);
                    own_upload(gpu, t);
                    const float to_light[3] = {std::sqrt(1 - facing * facing), 0, facing};
                    for (unsigned k = 0; k < (term ? 3u : 1u); ++k) {
                        const float *shift_k = shifts[k];
                        // A row inside the fin's band by a fifth of a pixel: the colour less the term; outside it, as it was.
                        const auto want = [&](uint32_t, uint32_t y) {
                            const float py = (1 - 2 * (float(y) - shift_k[1]) / kSunSize) * kWall * s, margin = 0.4f * kWall * s / kSunSize;
                            return !term || py < -2 * s - margin || py > 3 * s + margin ? 200
                                   : py > -2 * s + margin && py < 3 * s - margin       ? 200 - term
                                                                                       : -1;
                        };
                        unsigned bad = ~0u, mixed = ~0u, band = 0;
                        if (sent && own_frame(frame, to_light, 0, true, 1.f, shift_k)) {
                            bad = own_wrong(want);
                            mixed = 0;
                            for (uint32_t y = 0; y < kSunSize; ++y) {
                                const uint8_t *row = px.data() + size_t(y) * kSunSize * 4;
                                if (term && want(0, y) == 200 - term)
                                    ++band;
                                for (uint32_t x = 1; x < kSunSize; ++x)
                                    if (std::memcmp(row + x * 4, row, 4)) {
                                        ++mixed;
                                        break;
                                    }
                            }
                        }
                        char what[160];
                        if (term)
                            snprintf(what, sizeof what, "sun own: a wall %.0f units away facing the light by %.2f, at shift %u", kWall * s,
                                     facing, k + 1);
                        else
                            snprintf(what, sizeof what, "sun own: a wall %.0f units away turned 0.01 from the light", kWall * s);
                        printf("%s: %u rows in the fin's band, %u wrong, %u rows of more than one value; %llu rays\n", what, band, bad, mixed,
                               static_cast<unsigned long long>(frame_rays));
                        check(!bad && !mixed && !frame_candidates && (term ? band > 20 && frame_rays == all_pixels : !frame_rays),
                              (std::string(what) + (term ? ": the fin's band takes the whole term, nothing else changes, each row one value"
                                                         : ": no term, left alone and not traced"))
                                  .c_str());
                    }
                }
            }
        }

        // 20. Rounded low-poly rock: test 17's ridge (the camera sees its facet at 20 degrees) at a 10-degree sun from the
        // side, turned until that facet faces it by 0.05, and again by 0.3; its term from its true face (200 x the
        // facing), its exact w and facet normal. Lit, the facet is not darkened by its own rock (a ray each); a post above
        // the ridge, between it and the light, casts its shadow across it (each pixel's ray to the post's plane, a tenth of
        // a unit's margin, scaled); at 1 and 8 times its size. At test 17's sun behind it the facet is turned from the
        // light: no term (where the game's smooth normals gave its upper quarter one), left alone, no rays.
        const auto side_sun = [](float facing, float *l) {   // view space: 10 degrees up, turned about y to `facing` on the facet
            const float up = std::sin(10 * kRad), across = std::cos(10 * kRad);
            const float c = (facing - std::cos(20 * kRad) * up) / (std::sin(20 * kRad) * across);
            l[0] = across * std::sqrt(1 - c * c), l[1] = up, l[2] = across * c;
        };
        float sun_low[3], sun_high[3];
        side_sun(0.05f, sun_low);
        side_sun(0.3f, sun_high);
        const Side post{{{{6, 0, -30}, {}}, {{6, 5, -30}, {}}, {{6, 5, 10}, {}}, {{6, 0, 10}, {}}}, {0, 1, 2, 0, 2, 3}};
        check(sender.shape(21, &post, sizeof post, 4, uint32_t(offsetof(Side, i)), 6), "sun own: the post above the ridge built");
        // Ridge pixel (x, y), the ridge `s` times its size, toward `l`: +1 in the post's shadow by a tenth of a unit
        // (scaled), -1 out of it by as much, 0 near its edge.
        const auto post_shadow = [](uint32_t x, uint32_t y, float s, const float *l) {
            float p[3];
            own_point(x, y, g_ridge.w[size_t(y) * kSunSize + x], p);
            const float along = (6 * s - p[0]) / l[0], hy = p[1] + along * l[1], hz = p[2] + along * l[2];
            const float in = (std::min)((std::min)(hy, 5 * s - hy), (std::min)(hz + 30 * s, 10 * s - hz));
            return in > 0.1f * s ? 1 : in < -0.1f * s ? -1 : 0;
        };
        for (const float s : {1.f, 8.f}) {
            ridge_raster(kShift, s);
            const uint64_t alone = view_frame++;
            const bool alone_sent = sender.frame(alone, {scaled(18, s)});
            for (const float *l : {sun_low, sun_high}) {
                own_ridge(l);
                own_upload(gpu, t);
                unsigned termed = 0, off_facet = 0, bad = ~0u;
                for (size_t i = 0; i < size_t(kSunSize) * kSunSize; ++i)
                    if (g_own.term[i])
                        ++termed, off_facet += g_ridge.facet[i] != 2;
                if (alone_sent && own_frame(alone, l))
                    bad = own_wrong([](uint32_t, uint32_t) { return 200; });
                char what[160];
                snprintf(what, sizeof what, "sun own: the ridge at %.0f times its size, its facet facing a 10-degree sun by %s", s,
                         l == sun_low ? "0.05" : "0.3");
                printf("%s: %u pixels with a term (%u not on that facet), %u wrong; %llu rays\n", what, termed, off_facet, bad,
                       static_cast<unsigned long long>(frame_rays));
                check(!bad && termed > 500 && !off_facet && frame_rays == termed && !frame_candidates,
                      (std::string(what) + ": not darkened by its own rock, a ray each").c_str());
            }
            if (s == 1) {   // test 17's sun, behind the ridge
                own_ridge(kRidgeLight);
                own_upload(gpu, t);
                unsigned termed = 0, bad = ~0u;
                for (size_t i = 0; i < size_t(kSunSize) * kSunSize; ++i)
                    termed += g_own.term[i] != 0;
                if (alone_sent && own_frame(alone, kRidgeLight))
                    bad = own_wrong([](uint32_t, uint32_t) { return 200; });
                check(!bad && !termed && !frame_rays, "sun own: the ridge's facet turned from test 17's sun has no term, is left alone and not traced");
            }
            const uint64_t posted = view_frame++;
            const bool posted_sent = sender.frame(posted, {scaled(18, s), scaled(21, s)});
            for (const float *l : {sun_low, sun_high}) {
                own_ridge(l);
                own_upload(gpu, t);
                unsigned termed = 0, in_shadow = 0, out_of_it = 0, bad = ~0u;
                for (uint32_t y = 0; y < kSunSize; ++y)
                    for (uint32_t x = 0; x < kSunSize; ++x)
                        if (g_own.term[size_t(y) * kSunSize + x]) {
                            const int e = post_shadow(x, y, s, l);
                            ++termed, in_shadow += e > 0, out_of_it += e < 0;
                        }
                const auto want = [&](uint32_t x, uint32_t y) {
                    const int term = g_own.term[size_t(y) * kSunSize + x];
                    if (!term)
                        return 200;
                    const int e = post_shadow(x, y, s, l);
                    return e > 0 ? 200 - term : e < 0 ? 200 : -1;
                };
                if (posted_sent && own_frame(posted, l))
                    bad = own_wrong(want);
                char what[160];
                snprintf(what, sizeof what, "sun own: the ridge at %.0f times its size, its facet facing a 10-degree sun by %s, the post in the way", s,
                         l == sun_low ? "0.05" : "0.3");
                printf("%s: of its %u pixels with a term %u checked in the post's shadow, %u checked out of it; %u wrong; %llu rays\n", what,
                       termed, in_shadow, out_of_it, bad, static_cast<unsigned long long>(frame_rays));
                check(!bad && in_shadow > 100 && out_of_it > 100 && frame_rays == termed,
                      (std::string(what) + ": the post's shadow across it takes the whole term, the rest lit").c_str());
            }
        }

        // 21. A wall in a cliff's shadow (a Sauromugue Champaign wall). (a) Test 16's wall facing the light by
        // 0.05, the tall plane beside it in the way: with our own light the whole term off (150), at strength 0.5 half of it
        // (175); without it the fade's half (175, as test 16: the facing rebuilt from depths is uncertain at a grazing
        // light). (b) Test 20's ridge, its facet facing the light by 0.05 (its term 10), behind the tall plane: every pixel
        // with a term the colour less it (190), at strength 0.5 less half of it (195), the rest as it was; a ray each.
        {
            own_wall(kWall, 50);
            own_upload(gpu, t);
            const uint64_t frame = view_frame++;
            const bool sent = sender.frame(frame, {placed(7, 0), placed(17, 0)});
            const struct { const char *what; bool own; float strength; int want; } walls[] = {
                {"sun own: a wall facing the light by 0.05 in the tall plane's shadow loses its whole term", true, 1.f, 150},
                {"sun own: a wall facing the light by 0.05 in the tall plane's shadow at strength 0.5 loses half its term", true, 0.5f, 175},
                {"sun own: a wall facing the light by 0.05 in the tall plane's shadow without our own light loses the fade's half", false, 1.f, 175},
            };
            for (const auto &c : walls) {
                unsigned bad = ~0u;
                if (sent && own_frame(frame, grazing_light, 0, c.own, c.strength))
                    bad = own_wrong([&c](uint32_t x, uint32_t y) { return sun_block(x, y) ? 200 : c.want; }, c.own ? 1 : 2);
                printf("%s: %u wrong; %llu rays\n", c.what, bad, static_cast<unsigned long long>(frame_rays));
                check(!bad && frame_rays == kTraced, c.what);
            }
            ridge_raster(kShift);
            own_ridge(sun_low);
            own_upload(gpu, t);
            unsigned termed = 0;
            for (size_t i = 0; i < size_t(kSunSize) * kSunSize; ++i)
                termed += g_own.term[i] != 0;
            const uint64_t cliff = view_frame++;
            const bool cliff_sent = sender.frame(cliff, {placed(18, 0), placed(17, 0)});
            for (const float strength : {1.f, 0.5f}) {
                unsigned bad = ~0u;
                if (cliff_sent && own_frame(cliff, sun_low, 0, true, strength))
                    bad = own_wrong([strength](uint32_t x, uint32_t y) {
                        const int term = g_own.term[size_t(y) * kSunSize + x];
                        return term ? int(std::floor(200 - term * strength + 0.5f)) : 200;
                    });
                const char *what = strength < 1 ? "sun own: the ridge's facet facing the light by 0.05 behind the tall plane at strength 0.5 loses half its term"
                                                : "sun own: the ridge's facet facing the light by 0.05 behind the tall plane loses its whole term";
                printf("%s: %u pixels with a term, %u wrong; %llu rays\n", what, termed, bad, static_cast<unsigned long long>(frame_rays));
                check(!bad && termed > 500 && frame_rays == termed, what);
            }
        }

        // 22. Far precision: a plane facing the camera 100, 500 and 900 units away (wider than the view, itself a caster
        // too) and a square 0.1 units in front of it where test 12's square shows. With our own light (the exact w; the
        // start lifted 0.02 + 1e-5 x w along the true face, 0.029 units at 900) the square's contact shadow, its edge within
        // a fifth of a pixel, and no specks from the plane's own triangles. Without it, at 900 units, the start rebuilt from
        // depths (0.02 + 4 depth steps there, about 1.95 units off the plane) is past the square: no shadow at all.
        {
            struct Far { Vertex v[8]; uint32_t i[12]; };
            const float far_at[3] = {100, 500, 900};
            // Pixel (x, y) of the plane `w` away: +1 in the square's shadow by a fifth of a pixel, -1 out of it by as much.
            const auto far_shadow = [](uint32_t x, uint32_t y, float w) {
                float p[3];
                own_point(x, y, w, p);
                const float along = (0.1f - (0.02f + 1e-5f * w)) / kToLight[2], a = w / 5, margin = 0.4f * w / kSunSize;
                const float hx = p[0] + along * kToLight[0], hy = p[1] + along * kToLight[1];
                const float in = (std::min)((std::min)(hx - kX0 * a, kX1 * a - hx), (std::min)(hy - kY0 * a, kY1 * a - hy));
                return in > margin ? 1 : in < -margin ? -1 : 0;
            };
            for (unsigned k = 0; k < 3; ++k) {
                const float w = far_at[k], a = w / 5;
                Far shape{};
                for (unsigned v = 0; v < 4; ++v) {   // the square (vertices 0-3), then the plane (4-7)
                    const bool right = v == 1 || v == 2, top = v >= 2;
                    shape.v[v].p[0] = (right ? kX1 : kX0) * a, shape.v[v].p[1] = (top ? kY1 : kY0) * a, shape.v[v].p[2] = 0.1f - w;
                    shape.v[4 + v].p[0] = (right ? 1.5f : -1.5f) * w, shape.v[4 + v].p[1] = (top ? 1.5f : -1.5f) * w, shape.v[4 + v].p[2] = -w;
                }
                const uint32_t quads[12] = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
                std::memcpy(shape.i, quads, sizeof quads);
                own_wall(w, 50, false);
                own_upload(gpu, t);
                const uint64_t frame = view_frame++;
                const bool sent = sender.shape(22 + k, &shape, sizeof shape, 8, uint32_t(offsetof(Far, i)), 12) &&
                                  sender.frame(frame, {placed(22 + k, 0)});
                unsigned in_shadow = 0, bad = ~0u;
                for (uint32_t y = 0; y < kSunSize; ++y)
                    for (uint32_t x = 0; x < kSunSize; ++x)
                        in_shadow += far_shadow(x, y, w) > 0;
                const auto want = [w, &far_shadow](uint32_t x, uint32_t y) {
                    const int e = far_shadow(x, y, w);
                    return e > 0 ? 150 : e < 0 ? 200 : -1;
                };
                if (sent && own_frame(frame, kToLight))
                    bad = own_wrong(want);
                char what[160];
                snprintf(what, sizeof what, "sun own: a square 0.1 units in front of a plane %.0f units away", w);
                printf("%s: %u pixels checked in its shadow, %u wrong; %llu rays\n", what, in_shadow, bad,
                       static_cast<unsigned long long>(frame_rays));
                check(!bad && in_shadow > 500 && frame_rays == all_pixels && !frame_candidates,
                      (std::string(what) + ": its contact shadow from the exact point, no specks from the plane").c_str());
                if (k == 2) {
                    bad = ~0u;
                    if (sent && own_frame(frame, kToLight, 0, false))
                        bad = own_wrong([](uint32_t, uint32_t) { return 200; });
                    printf("%s, without our own light: %u not lit; %llu rays\n", what, bad, static_cast<unsigned long long>(frame_rays));
                    check(!bad && frame_rays == all_pixels,
                          (std::string(what) + ": without our own light the start rebuilt from depths is past it, no shadow").c_str());
                }
            }
        }

        // 23. Marked pixels (cut-outs, characters) and bodies as before: test 14's marked wall turned from the light with
        // the square behind it, test 15's marked body pixels behind another body, and its box's own pixels (facing the
        // light, at a grazing light, shadowed by a body square in front, turned from the light): with our own light each
        // frame byte for byte the frame without it, with the same rays and bodies' rays. A body's shadow on our scenery
        // (unmarked) with our own light: test 15's, exactly.
        {
            own_wall(kWall, 50);
            for (float &v : g_own.sun_depth)
                if (v < 1.5f)
                    v = -v;   // marked (the block stays 2)
            own_upload(gpu, t);
            {   // the bodies' rays counted from here
                uint64_t builds = 0;
                double total = 0, most = 0;
                unsigned n = 0, tri = 0;
                link.body_stats(builds, total, most, body_rays, n, tri);
            }
            const uint64_t scenery_frame = view_frame++, bodies_frame = view_frame++;
            const bool sent = sender.frame(scenery_frame, {behind}) && sender.frame(bodies_frame, {});
            const struct { const char *what; bool scenery; const float *to_light; std::vector<look::Body> bodies; } marked_cases[] = {
                {"sun own: a marked wall turned from the light, the square behind it", true, behind_light, {}},
                {"sun own: marked body pixels behind another body", false, behind_light,
                 {body(kSquare, kSquareList, 255), body(kOther, kOtherList, 255)}},
                {"sun own: a body's own pixels facing the light", false, kToLight, {box}},
                {"sun own: a body's own pixels at 3 degrees of grazing light", false, grazing, {box}},
                {"sun own: a body's own pixels shadowed by a body in front of them", false, kToLight, {box, body(kSquare, kSquareList, 255)}},
                {"sun own: a body's own pixels turned from the light", false, behind_light, {box}},
            };
            for (const auto &c : marked_cases) {
                const uint64_t frame = c.scenery ? scenery_frame : bodies_frame, pool_serial = c.bodies.empty() ? 0 : kPool;
                uint64_t rays_off = ~0ull, body_rays_off = ~0ull, rays_on = 0, body_rays_on = 0;
                bool drawn = sent &&
                             sun_frame(gpu, link, t, true, px, 1.f, frame, c.to_light, kShift, pool_serial, c.bodies, 0, false, 0, kStep, false) &&
                             counted_bodies(rays_off, body_rays_off);
                const std::vector<uint8_t> off = px;
                drawn = drawn &&
                        sun_frame(gpu, link, t, true, px, 1.f, frame, c.to_light, kShift, pool_serial, c.bodies, 0, false, 0, kStep, true) &&
                        counted_bodies(rays_on, body_rays_on);
                const unsigned apart = drawn ? differ(off, px) : ~0u;
                printf("%s: with our own light %u pixels apart from without it; %llu rays, %llu of them the bodies' (without it %llu, "
                       "%llu)\n", c.what, apart, static_cast<unsigned long long>(rays_on), static_cast<unsigned long long>(body_rays_on),
                       static_cast<unsigned long long>(rays_off), static_cast<unsigned long long>(body_rays_off));
                check(drawn && !apart && rays_on == rays_off && body_rays_on == body_rays_off && rays_on == kTraced,
                      (std::string(c.what) + ": with our own light byte for byte as without it").c_str());
            }
            own_wall(kWall, 50);   // our scenery, unmarked
            own_upload(gpu, t);
            wrong = ~0u;
            dark = 0;
            if (sent &&
                sun_frame(gpu, link, t, true, px, 1.f, bodies_frame, kToLight, kShift, kPool, {body(kSquare, kSquareList, 255)}, 0, false, 0,
                          kStep, true) &&
                counted_bodies(frame_rays, frame_body_rays))
                wrong = sun_wrong(px, 0, 150, &dark);
            printf("sun own: the square as a body over our scenery, %u pixels in shadow, %u wrong; %llu rays, %llu of them the bodies'\n",
                   dark, wrong, static_cast<unsigned long long>(frame_rays), static_cast<unsigned long long>(frame_body_rays));
            check(!wrong && frame_rays == kTraced && frame_body_rays == kTraced,
                  "sun own: a body's shadow on our scenery from the exact point, as test 15's");
        }

        // 24. The views with our own light (Slot::sun_view 2 and 3): test 12's wall and square, its columns 0 to 23 our
        // scenery without a term (turned from the light). Sun only: on our scenery the term where the light reaches it
        // (50), less the strength where it does not (0; 30 at strength 0.4), black where there is none; the block, not
        // ours, as it was. No sun: our scenery less its whole term (150; 200 where it has none), no rays. Neither is
        // counted as the check view. Without our own light both are the picture, byte for byte.
        {
            own_wall(kWall, 50);
            for (uint32_t y = 0; y < kSunSize; ++y)
                for (uint32_t x = 0; x < 24; ++x)
                    g_own.term[size_t(y) * kSunSize + x] = 0;
            own_upload(gpu, t);
            const uint64_t frame = view_frame++, termed = uint64_t(kSunSize - 24) * kSunSize - 25;
            const bool sent = sender.frame(frame, {placed(7, 0)});
            // Pixel (x, y) of view `view` (0 the picture, 2 sun only, 3 no sun) at `strength`; -1 within a fifth of a unit
            // of the shadow's edge.
            const auto in_view = [](uint32_t view, float strength) {
                return [view, strength](uint32_t x, uint32_t y) {
                    if (sun_block(x, y))
                        return 200;
                    const int term = x < 24 ? 0 : 50, e = term ? sun_expected(x, y) : -1;
                    if (view == 3)
                        return 200 - term;
                    if (!e)
                        return -1;
                    const float left = e > 0 ? 1 - strength : 1;   // the share of the term the light still gives
                    return view == 2 ? int(std::floor(term * left + 0.5f)) : 200 - int(std::floor(term * (1 - left) + 0.5f));
                };
            };
            uint64_t view_passes = 0, view_passes_after = 0, classes_now[look::sun_classes]{};
            link.sun_classes(view_passes, classes_now);
            const struct { const char *what; uint32_t view; float strength; } own_views[] = {
                {"sun own: the picture, test 12's wall with its columns 0 to 23 without a term", 0, 1.f},
                {"sun own: sun only, the term where the light reaches our scenery, black where it does not or there is none", 2, 1.f},
                {"sun own: sun only at strength 0.4, 60 % of the term in the shadow", 2, 0.4f},
                {"sun own: no sun, our scenery less its whole term, no rays", 3, 1.f},
            };
            for (const auto &v : own_views) {
                unsigned bad = ~0u;
                if (sent && own_frame(frame, kToLight, v.view, true, v.strength))
                    bad = own_wrong(in_view(v.view, v.strength));
                printf("%s: %u wrong; %llu rays\n", v.what, bad, static_cast<unsigned long long>(frame_rays));
                check(!bad && frame_rays == (v.view == 3 ? 0 : termed) && !frame_candidates, v.what);
            }
            link.sun_classes(view_passes_after, classes_now);
            check(view_passes_after == view_passes, "sun own: sun only and no sun are not counted as the check view");
            unsigned apart_only = ~0u, apart_none = ~0u;
            uint64_t plain_rays = ~0ull, rays_only = 0, rays_none = 0;
            if (sent && own_frame(frame, kToLight, 0, false)) {
                const std::vector<uint8_t> plain = px;
                plain_rays = frame_rays;
                if (own_frame(frame, kToLight, 2, false))
                    apart_only = differ(plain, px), rays_only = frame_rays;
                if (own_frame(frame, kToLight, 3, false))
                    apart_none = differ(plain, px), rays_none = frame_rays;
            }
            printf("sun own: without our own light, sun only %u and no sun %u pixels apart from the picture; %llu rays (sun only %llu, "
                   "no sun %llu)\n", apart_only, apart_none, static_cast<unsigned long long>(plain_rays),
                   static_cast<unsigned long long>(rays_only), static_cast<unsigned long long>(rays_none));
            check(!apart_only && !apart_none && plain_rays == termed && rays_only == plain_rays && rays_none == plain_rays,
                  "sun own: without our own light, sun only and no sun are the picture, byte for byte");
        }

        // 25. The check view's classes with our own light: test 12's wall and square; its columns 0 to 23 ours with no term
        // (no share); from column 72 on marked (cut-outs, characters: lit and shadowed as before), and there rows 0 to 15
        // marked with no term (left as they were); the turned faces' rule asked for (a gate of 2 units), which our own light
        // does not use. Only Skipped, MarkedLit, MarkedShadowed, Lit, Shadowed and NoShare occur, each pixel in its class's
        // colour, counted as the colours say (921 left alone, 3 072 with no share, 6 119 lit or shadowed, 6 272 marked lit
        // or shadowed); the picture the same with the rule asked for or not. The helper's line counts the no-share pixels.
        {
            own_wall(kWall, 50);
            unsigned want_skipped = 0, want_no_share = 0, want_plain = 0, want_marked = 0;
            for (uint32_t y = 0; y < kSunSize; ++y)
                for (uint32_t x = 0; x < kSunSize; ++x) {
                    const size_t i = size_t(y) * kSunSize + x;
                    if (x < 24)
                        g_own.term[i] = 0;
                    if (x >= 72) {
                        g_own.sun_depth[i] = -g_own.sun_depth[i];
                        if (y < 16)
                            g_own.term[i] = 0;
                    }
                    if (sun_block(x, y) || (x >= 72 && y < 16))
                        ++want_skipped;
                    else if (x < 24)
                        ++want_no_share;
                    else if (x >= 72)
                        ++want_marked;
                    else
                        ++want_plain;
                }
            own_upload(gpu, t);
            const auto class_of = [](uint32_t x, uint32_t y) {   // -1: within a fifth of a unit of the shadow's edge
                if (sun_block(x, y) || (x >= 72 && y < 16))
                    return int(Skipped);
                if (x < 24)
                    return int(NoShare);
                const int e = sun_expected(x, y);
                const bool mark = x >= 72;
                return e > 0 ? int(mark ? MarkedShadowed : Shadowed) : e < 0 ? int(mark ? MarkedLit : Lit) : -1;
            };
            const uint64_t frame = view_frame++;
            const bool sent = sender.frame(frame, {placed(7, 0)});
            bool same_picture = false;
            uint64_t picture_rays = ~0ull;
            if (sent && own_frame(frame, kToLight)) {
                const std::vector<uint8_t> plain = px;
                picture_rays = frame_rays;
                same_picture = own_frame(frame, kToLight, 0, true, 1.f, kShift, 2.f) && !differ(plain, px) && frame_rays == picture_rays;
            }
            check(same_picture && picture_rays == want_plain + want_marked,
                  "sun own: the turned faces' rule asked for leaves the picture as it was, a ray for each pixel of ours with a term");
            long log_from = 0;   // the helper's log up to this view
            if (FILE *log_file = _wfsopen(helper_log.c_str(), L"rb", _SH_DENYNO)) {
                if (!std::fseek(log_file, 0, SEEK_END))
                    log_from = std::ftell(log_file);
                std::fclose(log_file);
            }
            uint64_t vp = 0, vp_after = 0, before_classes[look::sun_classes]{}, classes[look::sun_classes]{};
            link.sun_classes(vp, before_classes);
            unsigned colours[Classes + 1]{}, wrong_view = ~0u, checked = 0;
            if (sent && own_frame(frame, kToLight, 1, true, 1.f, kShift, 2.f)) {
                link.sun_classes(vp_after, classes);
                wrong_view = 0;
                for (uint32_t y = 0; y < kSunSize; ++y)
                    for (uint32_t x = 0; x < kSunSize; ++x) {
                        const uint8_t *p = px.data() + (size_t(y) * kSunSize + x) * 4;
                        int named = Classes;
                        for (int k = 0; k < Classes && named == Classes; ++k)
                            if (sun_view_matches(p, k, 1.f))
                                named = k;
                        ++colours[named];
                        const int k = class_of(x, y);
                        if (k < 0)
                            continue;
                        ++checked;
                        if (named != k && wrong_view++ < 4)
                            printf("  sun own: pixel (%u, %u) of the view is %u %u %u %u (class %d), want class %d\n", x, y, p[0], p[1], p[2],
                                   p[3], named, k);
                    }
            }
            uint64_t n[look::sun_classes]{}, all = 0;
            bool counts_right = vp_after == vp + 1 && !colours[Classes];
            for (unsigned k = 0; k < look::sun_classes; ++k) {
                n[k] = classes[k] - before_classes[k];
                all += n[k];
                counts_right = counts_right && n[k] == colours[k];
            }
            const uint64_t others = n[PartLit] + n[PartShadowed] + n[TurnedClear] + n[TurnedNear] + n[TurnedMid] + n[TurnedFar];
            counts_right = counts_right && all == all_pixels && !others && n[Skipped] == want_skipped && n[NoShare] == want_no_share &&
                           n[Lit] + n[Shadowed] == want_plain && n[MarkedLit] + n[MarkedShadowed] == want_marked && n[Lit] && n[Shadowed] &&
                           n[MarkedLit] && n[MarkedShadowed];
            printf("sun own: the check view, %u pixels checked, %u wrong; counted (by colour): left alone %llu (%u), marked lit %llu (%u), "
                   "marked shadowed %llu (%u), lit %llu (%u), shadowed %llu (%u), no share %llu (%u), any other class %llu; %u in no "
                   "class's colour; %llu rays (the picture %llu)\n", checked, wrong_view, static_cast<unsigned long long>(n[Skipped]),
                   colours[Skipped], static_cast<unsigned long long>(n[MarkedLit]), colours[MarkedLit],
                   static_cast<unsigned long long>(n[MarkedShadowed]), colours[MarkedShadowed], static_cast<unsigned long long>(n[Lit]),
                   colours[Lit], static_cast<unsigned long long>(n[Shadowed]), colours[Shadowed],
                   static_cast<unsigned long long>(n[NoShare]), colours[NoShare], static_cast<unsigned long long>(others), colours[Classes],
                   static_cast<unsigned long long>(frame_rays), static_cast<unsigned long long>(picture_rays));
            check(!wrong_view && checked > 15000, "sun own: in the check view each pixel in its class's colour, no share among them");
            check(counts_right && frame_rays == picture_rays,
                  "sun own: the check view's counts, only left alone, marked lit and shadowed, lit, shadowed and no share");
            // The helper's line once a second while the view is drawn: a pass's no-share pixels (on average since its last
            // line, so 3 072 when it covers this pass alone), its last number.
            const char *key = "not receiving it) ";
            std::string line;
            for (const double t0 = now_ms(); now_ms() - t0 < 3000 && line.find(key) == std::string::npos; Sleep(100)) {
                link.poll();
                std::string text;
                if (FILE *log_file = _wfsopen(helper_log.c_str(), L"rb", _SH_DENYNO)) {
                    if (!std::fseek(log_file, log_from, SEEK_SET)) {
                        char chunk[4096];
                        for (size_t got; (got = std::fread(chunk, 1, sizeof chunk, log_file)) > 0;)
                            text.append(chunk, got);
                    }
                    std::fclose(log_file);
                }
                const size_t at = text.rfind("sun view: hand-off");
                line = at == std::string::npos ? std::string() : text.substr(at, text.find('\n', at) - at);
            }
            const size_t share_at = line.find(key);
            const double no_share = share_at == std::string::npos ? -1 : std::atof(line.c_str() + share_at + std::strlen(key));
            printf("sun own: the helper's last line: %s\n", line.empty() ? "(none)" : line.c_str());
            check(no_share > 0 && no_share <= double(want_no_share), "sun own: the helper's line counts our scenery with no share");
        }

        // 26. Night (the moon's light is as small): test 12's wall and square with a term of 3 and of 1 (of 255): taken off
        // exactly in the square's shadow (197, 199), a ray each; with no term at all nothing is traced (no rays) and the
        // picture is as it was.
        {
            const uint64_t frame = view_frame++;
            const bool sent = sender.frame(frame, {placed(7, 0)});
            for (const int term : {3, 1, 0}) {
                own_wall(kWall, uint8_t(term));
                own_upload(gpu, t);
                wrong = ~0u;
                if (sent && own_frame(frame, kToLight))
                    wrong = sun_wrong(px, 0, 200 - term);
                printf("sun own: a term of %d at night, %u wrong; %llu rays\n", term, wrong, static_cast<unsigned long long>(frame_rays));
                check(!wrong && frame_rays == (term ? kTraced : 0),
                      term == 3   ? "sun own: a night term of 3 is taken off exactly in the shadow, a ray each"
                      : term == 1 ? "sun own: a night term of 1 is taken off exactly in the shadow, a ray each"
                                  : "sun own: with no term nothing is traced and the picture is as it was");
            }
        }
        link.sun_turned(rule_after[0], rule_after[1], rule_after[2], rule_after[3]);
        check(!std::memcmp(rule_before, rule_after, sizeof rule_before),
              "sun own: the turned faces' rule's counts untouched by our own light, its gate asked for or not");
        g_golden.swap(golden);
    }
    // L6 step A with DLSS (only with --nvidia): pictures that have it (DLAA), the first view case's frame on a pattern
    // (which it changes visibly), each slot drawn with it asked for (as the renderer asks with it on) and without. In the
    // view it does not run (exactly the view without it), and the next picture has it; a slot in the view whose sun pass
    // does not run this frame is the picture as usual (it runs on it). Not the reference build's frames (--golden).
    if (!g_nvidia_dir.empty()) {
        look::Generation ng = g;
        ng.dlss = look::SrDlaa;
        LookLink::Textures nt;
        bool made = link.publish(ng, nt) && nt.sun_term && nt.sun_depth;
        for (const double t0 = now_ms(); made && now_ms() - t0 < 15000 && !link.usable(nt.generation, why); Sleep(1))
            link.poll();
        made = made && link.usable(nt.generation, why);
        long sr_state = 0;
        unsigned code = 0;
        link.sr_status(sr_state, code);
        check(made && sr_state == look::PartReady, "sun view + dlss: pictures with DLAA made");
        if (made) {
            upload_texture(gpu, nt.colour.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, kSunSize, kSunSize, [](uint32_t x, uint32_t y, uint8_t *px) {
                px[0] = uint8_t(x * 2 + y), px[1] = uint8_t(y * 3 + 40), px[2] = uint8_t((x ^ y) + 60), px[3] = 255;
            });
            upload_texture(gpu, nt.depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize,
                           [](uint32_t, uint32_t, uint8_t *px) { const float v = sun_wall_depth(); std::memcpy(px, &v, 4); });
            upload_texture(gpu, nt.sun_term.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, kSunSize, kSunSize,
                           [](uint32_t, uint32_t, uint8_t *px) { px[0] = px[1] = px[2] = 50, px[3] = 0; });
            upload_texture(gpu, nt.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kSunSize, kSunSize, unmarked_wall);
            std::wstring golden;
            golden.swap(g_golden);
            const ViewCase &c = view_cases[0];
            // In the view without, then with, DLSS; as the picture with it (straight after the view: its history starts
            // afresh), then without; in the view without the sun pass, with it, then without.
            std::vector<uint8_t> frames[6];
            uint64_t view_passes = 0, view_passes_after = 0, before_classes[look::sun_classes]{}, classes[look::sun_classes]{};
            link.sun_classes(view_passes, before_classes);
            bool drawn = sender.frame(view_frame, c.placements);
            for (unsigned f = 0; f < 6 && drawn; ++f) {
                const bool sun = f < 4, view = f < 2 || f >= 4, ngx = f == 1 || f == 2 || f == 4;
                drawn = sun_frame(gpu, link, nt, sun, frames[f], 1.f, view_frame, c.to_light, kShift, 0, {}, view, ngx) &&
                        (!sun || counted(frame_rays, frame_candidates));
            }
            g_golden.swap(golden);
            link.sun_classes(view_passes_after, classes);
            uint64_t all = 0;
            for (unsigned k = 0; k < look::sun_classes; ++k)
                all += classes[k] - before_classes[k];
            const auto apart = [&](unsigned a, unsigned b) {
                unsigned d = 0;
                for (size_t i = 0; drawn && i < frames[a].size(); i += 4)
                    d += std::memcmp(frames[a].data() + i, frames[b].data() + i, 4) != 0;
                return d;
            };
            const unsigned in_view = apart(0, 1), view_picture = apart(0, 3), as_picture = apart(2, 3), unlit = apart(4, 5);
            link.sr_status(sr_state, code);
            printf("sun view + dlss: in the view a slot asking for DLSS differs from one that does not in %u pixels "
                   "(the view itself %u from the picture; %llu view passes, %llu pixels counted by class); as the picture it "
                   "changes %u; in the view without the sun pass %u\n",
                   in_view, view_picture, static_cast<unsigned long long>(view_passes_after - view_passes),
                   static_cast<unsigned long long>(all), as_picture, unlit);
            check(drawn && !in_view && view_picture > 1000 && view_passes_after == view_passes + 2 &&
                      all == 2ull * kSunSize * kSunSize,
                  "sun view + dlss: in the view DLSS does not run, whatever the slot asks");
            check(drawn && as_picture > 0 && unlit > 0 && sr_state == look::PartReady,
                  "sun view + dlss: it runs on the picture after the view, and on a view frame without the sun pass");
        }
    }

    // The bodies' cost in a picture of 2 560 x 1 440 (a generation of its own): the helper's GPU time a job with the
    // scenery square alone, then with a crowd at the cap under the rays (128 bodies of 1 500 triangles between the wall
    // and the light, in a 16 x 8 grid with gaps), at the median of 30 after 10: the difference is the build and the
    // bodies' rays (where the scenery's met nothing).
    constexpr uint32_t kBigW = 2560, kBigH = 1440;
    look::Generation big{};
    big.colour_format = DXGI_FORMAT_B8G8R8A8_UNORM;
    big.render_width = big.result_width = kBigW;
    big.render_height = big.result_height = kBigH;
    big.result_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    big.sun = 1;
    LookLink::Textures bt;
    bool big_ready = link.publish(big, bt) && bt.sun_term && bt.sun_depth;
    for (const double t0 = now_ms(); big_ready && now_ms() - t0 < 15000 && !link.usable(bt.generation, why); Sleep(1))
        link.poll();
    big_ready = big_ready && link.usable(bt.generation, why);
    check(big_ready, "bodies: a 2560 x 1440 generation with the sun's inputs acknowledged");
    if (big_ready) {
        upload_texture(gpu, bt.colour.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, kBigW, kBigH,
                       [](uint32_t, uint32_t, uint8_t *px) { px[0] = px[1] = px[2] = 200, px[3] = 255; });
        const auto wall = [](uint32_t, uint32_t, uint8_t *px) { const float v = sun_wall_depth(); std::memcpy(px, &v, 4); };
        upload_texture(gpu, bt.depth.Get(), DXGI_FORMAT_R32_FLOAT, kBigW, kBigH, wall);
        upload_texture(gpu, bt.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kBigW, kBigH, wall);
        upload_texture(gpu, bt.sun_term.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, kBigW, kBigH,
                       [](uint32_t, uint32_t, uint8_t *px) { px[0] = px[1] = px[2] = 50, px[3] = 0; });
        // One job's GPU time (the helper's own timestamps around the whole job), once it has run.
        const auto big_job = [&](uint64_t scene_frame, const std::vector<look::Body> &bodies, double &ms) {
            look::Slot slot{};
            slot.mode = look::ModeCopy;
            slot.generation = bt.generation;
            slot.render_width = kBigW;
            slot.render_height = kBigH;
            slot.motion_valid = 1;
            std::memcpy(slot.view, kView, sizeof kView);
            const float p33 = kFar / (kNear - kFar), p43 = kNear * kFar / (kNear - kFar);
            slot.projection[0] = slot.projection[5] = 1;
            slot.projection[10] = p33, slot.projection[11] = -1, slot.projection[14] = p43;
            for (unsigned k = 0; k < 3; ++k)
                slot.sun_light[k] = -(kToLight[0] * kCamera[0 + k] + kToLight[1] * kCamera[4 + k] + kToLight[2] * kCamera[8 + k]);
            slot.sun = 1;
            slot.depth_step = 1.f / 16777216.f;
            slot.scene_frame = scene_frame;
            slot.sun_strength = 1;
            slot.bodies_pool = bodies.empty() ? 0 : kPool;
            slot.bodies = uint32_t(std::min<size_t>(bodies.size(), look::max_bodies));
            std::copy(bodies.begin(), bodies.begin() + slot.bodies, slot.body);
            uint64_t count = 0, now_count = 0;
            double mean = 0, now_mean = 0, most_ms = 0;
            link.poll();
            link.job_stats(count, mean, most_ms);
            const char *gate = nullptr;
            if (!link.usable(bt.generation, gate) || !link.hand_off(gpu.queue.Get(), slot, gpu.value + 1))
                return false;
            gpu.open();
            gpu.wait(gpu.submit());
            now_count = count, now_mean = mean;
            for (const double t0 = now_ms(); now_ms() - t0 < 1000 && now_count == count; Sleep(1))
                link.job_stats(now_count, now_mean, most_ms);
            ms = now_mean * double(now_count) - mean * double(count);
            return now_count == count + 1;
        };
        const auto big_median = [&](uint64_t scene_frame, const std::vector<look::Body> &bodies) {
            std::vector<double> times;
            for (unsigned f = 0; f < 40; ++f) {
                double ms = 0;
                if (big_job(scene_frame, bodies, ms) && f >= 10)
                    times.push_back(ms);
            }
            std::sort(times.begin(), times.end());
            return times.size() == 30 ? times[15] : -1.0;
        };
        const auto under = [](uint32_t b, uint32_t c, uint32_t r, float *v) {   // 0.75 x 1.8 sheets in 1 x 2 cells
            v[0] = -8.f + float(b % 16) + 0.03f * float(c), v[1] = -8.f + 2.f * float(b / 16) + 0.06f * float(r);
            v[2] = -7.f - 0.5f * float((b * 7) % 5) + 0.01f * float(c * r % 7);
        };
        const std::vector<look::Body> crowd = crowd_of(look::max_bodies, 26, 31, under);
        uint64_t builds0 = 0, rays0 = 0, builds1 = 0, rays1 = 0;
        double total0 = 0, total1 = 0, most = 0;
        unsigned n = 0, tri = 0;
        const double alone = big_median(61, {});
        link.body_stats(builds0, total0, most, rays0, n, tri);
        const double with = big_median(61, crowd);
        for (const double t0 = now_ms(); now_ms() - t0 < 1000 && builds1 < builds0 + 40; Sleep(1))
            link.body_stats(builds1, total1, most, rays1, n, tri);
        const double build = builds1 > builds0 ? (total1 - total0) / double(builds1 - builds0) : -1;
        printf("bodies: at 2560 x 1440 the helper's job takes %.3f ms of GPU time with the scenery square alone and %.3f ms with "
               "%u bodies x 1500 triangles under the rays (median of 30): %.3f ms more, of it %.3f ms the build (mean); %.0f "
               "bodies' rays a job\n", alone, with, look::max_bodies, with - alone, build,
               builds1 > builds0 ? double(rays1 - rays0) / double(builds1 - builds0) : 0.0);
        check(alone > 0 && with > 0 && build > 0 && n == look::max_bodies && rays1 > rays0,
              "bodies: the crowd under the rays timed at 2560 x 1440");
    }
    // A shape whose indices run past its buffer: counted, and the helper's log says why (last: the checks above want none).
    {
        long log_from = 0;
        if (FILE *f = _wfsopen(helper_log.c_str(), L"rb", _SH_DENYNO)) {
            if (!std::fseek(f, 0, SEEK_END))
                log_from = std::ftell(f);
            std::fclose(f);
        }
        const LONG failures = read(scene->asset_failures);
        const bool sent = sender.buffer(90, &square, sizeof square) && sender.slot([&](xi12::rt::AssetSlot &a) {
            a.serial = 90, a.geometry_count = 1, a.pose_count = 1, a.epoch = 1;
            a.geometry[0] = {0, 4, uint32_t(sizeof(Vertex)), uint32_t(sizeof square), 6, 0, 0, 0, 0, xi12::rt::no_texture};
        });
        std::string text;
        for (const double t0 = now_ms(); sent && now_ms() - t0 < 5000 && text.find("sun: shape 90's") == std::string::npos; Sleep(20)) {
            link.poll();
            text.clear();
            if (FILE *f = _wfsopen(helper_log.c_str(), L"rb", _SH_DENYNO)) {
                if (!std::fseek(f, log_from, SEEK_SET)) {
                    char chunk[4096];
                    for (size_t n; (n = std::fread(chunk, 1, sizeof chunk, f)) > 0;)
                        text.append(chunk, n);
                }
                std::fclose(f);
            }
        }
        const size_t at = text.find("sun: shape 90's");
        const std::string line = at == std::string::npos ? std::string() : text.substr(at, text.find_first_of("\r\n", at) - at);
        printf("sun: the broken shape's line: %s\n", line.empty() ? "(none)" : line.c_str());
        check(read(scene->asset_failures) == failures + 1 && line.find("lies outside its buffer") != std::string::npos,
              "sun: a broken shape counted, and the helper's log says why");
    }
    gpu.wait(gpu.value);
    link.poll();
    link.stop();
    check(link.state() == LookLink::Off, "sun: stopped");
    gpu.link = nullptr;
}

// 27. The whole look (docs/HOW-IT-WORKS.md, "The look helper's reference pictures"): VR's two
// eyes (Generation::views 2) at 640 x 480 through the renderer's own link code, our own sun light with everything on, in
// a helper of its own (its eyes and light meters start afresh). The scene, in test 12's camera's view space (each eye
// 0.04 units to its side, with its own shift and a skewed frustum, as a headset's): a wall 10 units away up to 5 units
// up (the sky above it), a floor 3 units down, test 12's square, a block against the wall, a post near the camera, a
// cut-out with a clear half, a body; a patch of the wall marked (a character's pixels); six lamps with a width, two
// behind the square, one at the marked patch. On: soft edges (0.53 degrees), soft lamp shadows, contact shading
// (strength 1, radius 2.5), light shafts at 50 %, the bodies and the light meters (spacing 1), after a dark start. Each
// case's two results and the meters' two pictures after 40 jobs are reference pictures (--golden), and each
// feature is shown to change them, so a match cannot hold by default. With --nvidia, the same start and 8 frames
// through DLAA for both eyes, each frame its own shift.
constexpr uint32_t kLookW = 640, kLookH = 480;
constexpr float kLookP11 = 1.125f, kLookP22 = 1.5f;
const float kLookEye[2] = {-0.04f, 0.04f};    // each eye's place along x in the centre camera's view space
const float kLookSkew[2] = {-0.05f, 0.05f};   // ... and its frustum's skew (the projection's P._31)
// What our own light's raster writes for one eye: the colour (B8G8R8A8), the term (R8G8B8A8), the world depth, our
// scenery's depth (negated on the marked patch, 2 on the sky), the surface (the exact w's bits and the true face) and the
// lamp surface (its own colour at half a light's and the fog's share; the smooth normal), two words a texel each.
struct LookRaster {
    std::vector<uint32_t> colour, term, surface, lamps;
    std::vector<float> depth, sun_depth;
};
void look_light(float *l) {   // toward the light, view space
    const float n = std::sqrt(0.35f * 0.35f + 0.55f * 0.55f + 0.75f * 0.75f);
    l[0] = 0.35f / n, l[1] = 0.55f / n, l[2] = 0.75f / n;
}
// Eye `eye`'s pictures at shift `shift` (the pass's rule: (x, y) - shift is the unshifted point), its colour times `dark`.
void look_raster(unsigned eye, const float *shift, float dark, LookRaster &r) {
    const size_t n = size_t(kLookW) * kLookH;
    r.colour.assign(n, 0), r.term.assign(n, 0), r.surface.assign(2 * n, 0), r.lamps.assign(2 * n, 0);
    r.depth.assign(n, 1.f), r.sun_depth.assign(n, 2.f);
    float l[3];
    look_light(l);
    const float p33 = kFar / (kNear - kFar), p43 = kNear * kFar / (kNear - kFar);
    const auto byte = [](float v) { return uint32_t(std::floor(std::clamp(v, 0.f, 1.f) * 255 + 0.5f)); };
    const auto bytes = [&](const float *c, uint32_t fourth) { return byte(c[0]) | byte(c[1]) << 8 | byte(c[2]) << 16 | fourth << 24; };
    static const float wall[3] = {0.62f, 0.55f, 0.47f}, ground[3] = {0.45f, 0.43f, 0.38f}, patch[3] = {0.7f, 0.42f, 0.33f};
    for (uint32_t y = 0; y < kLookH; ++y)
        for (uint32_t x = 0; x < kLookW; ++x) {
            const size_t i = size_t(y) * kLookW + x;
            const float nx = 2 * (float(x) - shift[0]) / kLookW - 1, ny = 1 - 2 * (float(y) - shift[1]) / kLookH;
            const float dx = (nx + kLookSkew[eye]) / kLookP11, dy = ny / kLookP22;   // the pixel's ray, a unit of view distance
            const bool floor = dy < -0.3f;   // (the floor ends at the wall)
            const float w = floor ? -3 / dy : 10.f, px = kLookEye[eye] + w * dx, py = w * dy, pz = -w;
            if (!floor && py > 5) {
                const float sky[3] = {0.85f * dark, 0.65f * dark, 0.5f * dark};   // (blue, green, red)
                r.colour[i] = bytes(sky, 255);
                continue;
            }
            const bool marked = !floor && px > -8 && px < -5.5f && py > 2 && py < 5;
            const bool checker = (int(std::floor(px)) + int(std::floor(floor ? pz : py))) & 1;
            const float *base = marked ? patch : floor ? ground : wall, shade = marked || !checker ? 1.f : 0.86f;
            const float facing = floor ? l[1] : l[2];
            float own[3], term[3], colour[3], half[3];
            for (unsigned k = 0; k < 3; ++k) {
                own[k] = base[k] * shade, half[k] = own[k] / 2;
                term[k] = own[k] * 0.62f * facing;
                colour[k] = own[k] * (0.38f + 0.62f * facing) * dark;
            }
            const float bgr[3] = {colour[2], colour[1], colour[0]};
            r.colour[i] = bytes(bgr, 255);
            r.term[i] = bytes(term, 0);
            r.depth[i] = -p33 + p43 / w;
            r.sun_depth[i] = marked ? -r.depth[i] : r.depth[i];
            const uint32_t face = floor ? oct16(0, 1, 0) : oct16(0, 0, 1);
            if (!marked) {   // (a character's pixel has no surface of its own there)
                std::memcpy(&r.surface[2 * i], &w, 4);
                r.surface[2 * i + 1] = face;
            }
            r.lamps[2 * i] = bytes(half, 230), r.lamps[2 * i + 1] = face;
        }
}
struct LookQuad { Vertex v[4]; uint32_t i[6]; };
// A quad from its corners, counter-clockwise as seen from its front (the side our raster draws: look_scene.cpp), white.
LookQuad look_quad(const float (&p)[4][3]) {
    LookQuad q{};
    const uint32_t white = 0xFFFFFFFFu, order[6] = {0, 1, 2, 0, 2, 3};
    for (unsigned k = 0; k < 4; ++k) {
        std::memcpy(q.v[k].p, p[k], sizeof p[k]);
        std::memcpy(&q.v[k].rest[3], &white, 4);
    }
    std::memcpy(q.i, order, sizeof order);
    return q;
}
// One case of test 27: what its slot has on.
struct LookOn {
    const char *name;
    bool sun = true, soft = true, lamps = true, lamp_soft = true, balls = false, ao = true, ao_view = false, shafts = true,
         bodies = true;
    uint32_t view = 0;   // Slot::sun_view
};
void whole_look_test(Gpu &gpu) {
    LookLink link;
    gpu.link = &link;
    if (g_nvidia_dir.empty())   // (as a PC without Ray Reconstruction's DLL: path tracing that cannot start, at the end)
        SetEnvironmentVariableW(L"XI12_NO_RR", L"1");
    check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug, g_nvidia_dir) && wait_ready(link, 15000), "whole look: helper Ready");
    SetEnvironmentVariableW(L"XI12_NO_RR", nullptr);
    long state = 0;
    unsigned result = 0, casters = 0, assets = 0;
    for (const double t0 = now_ms(); now_ms() - t0 < 5000 && !state; Sleep(5)) {
        link.poll();
        link.sun_status(state, result, casters, assets);
    }
    xi12::rt::Control *scene = link.scene();
    check(state == look::PartReady && scene && link.bounce_light() && link.bounce_reach(), "whole look: ray tracing and the meters' pictures");
    if (state != look::PartReady || !scene || !link.bounce_light()) {
        link.stop();
        gpu.link = nullptr;
        return;
    }
    Casters sender(gpu, link);
    InterlockedExchange64(&scene->scene_epoch, 1);
    // The shapes (their colour for the meters from bit 8 of their part's flags) and the cut-out: its texture's columns 0
    // to 3 clear, 4 to 7 opaque.
    const uint32_t grey = 110u << 24 | 110u << 16 | 110u << 8;
    const struct { float corners[4][3]; uint32_t flags; } quads[] = {
        {{{-15, -3, -10}, {15, -3, -10}, {15, 5, -10}, {-15, 5, -10}}, 150u << 24 | 135u << 16 | 120u << 8},   // the wall
        {{{-15, -3, -1}, {15, -3, -1}, {15, -3, -10}, {-15, -3, -10}}, 120u << 24 | 115u << 16 | 100u << 8},   // the floor
        {{{kX0, kY0, -5}, {kX1, kY0, -5}, {kX1, kY1, -5}, {kX0, kY1, -5}}, grey},                             // test 12's square
        {{{-3, -3, -9}, {-1, -3, -9}, {-1, -1, -9}, {-3, -1, -9}}, grey},                                     // the block
        {{{4.85f, -3, -2.5f}, {5.15f, -3, -2.5f}, {5.15f, 8, -2.5f}, {4.85f, 8, -2.5f}}, grey},              // the post
    };
    bool built = true;
    for (uint32_t k = 0; k < 5; ++k) {
        const LookQuad q = look_quad(quads[k].corners);
        built = built && sender.shape(k + 1, &q, sizeof q, 4, uint32_t(offsetof(LookQuad, i)), 6, quads[k].flags);
    }
    struct Cut { xi12::rt::Record r; Vertex v[4]; uint32_t i[6]; };
    Cut cut{};
    {
        const float corners[4][3] = {{-6, 0, -5}, {-3, 0, -5}, {-3, 3, -5}, {-6, 3, -5}}, uv[4][2] = {{1 / 16.f, 15 / 16.f}, {15 / 16.f, 15 / 16.f},
                                                                                                    {15 / 16.f, 1 / 16.f}, {1 / 16.f, 1 / 16.f}};
        const LookQuad q = look_quad(corners);
        std::memcpy(cut.v, q.v, sizeof q.v);
        std::memcpy(cut.i, q.i, sizeof q.i);
        for (unsigned k = 0; k < 4; ++k)
            cut.v[k].rest[4] = uv[k][0], cut.v[k].rest[5] = uv[k][1];
        cut.r = {uint32_t(offsetof(Cut, v)), uint32_t(offsetof(Cut, i)), uint32_t(sizeof(Vertex)), 0, 8 * (14 / 16.f) / 3, {}};
    }
    built = built && sender.texture(6, 0, 8, 8, {[](uint32_t x, uint32_t, uint8_t *px) { px[0] = px[1] = px[2] = 255, px[3] = x < 4 ? 0 : 255; }}) &&
            sender.alpha(6, &cut, sizeof cut, [&](xi12::rt::AssetSlot &a) {
                a.geometry_count = 1, a.pose_count = 1, a.texture_count = 1;
                a.geometry[0] = {cut.r.vertex_offset, 4, uint32_t(sizeof(Vertex)), cut.r.index_offset, 6, grey, DXGI_FORMAT_R8G8B8A8_UNORM,
                                 D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, 0, 0};
            });
    // The frames: 1 empty (the meters' pictures emptied first), 2 the scene, each piece with some of the game's own light.
    std::vector<xi12::rt::Placement> placements;
    for (uint32_t k = 1; k <= 6; ++k) {
        placements.push_back(placed(k));
        placements.back().fill = 0x404040;
    }
    built = built && sender.frame(1, {}) && sender.frame(2, placements);
    // The body: a square 1.5 x 2 at view z -6.5, right of the post, in the bodies' pool as the renderer fills it.
    constexpr uint64_t kPool = 77;
    ComPtr<ID3D12Resource> pool;
    {
        float positions[4][3];
        const float corners[4][2] = {{6, -1}, {7.5f, -1}, {7.5f, 1}, {6, 1}};
        for (unsigned k = 0; k < 4; ++k)
            world(corners[k][0], corners[k][1], -6.5f, positions[k]);
        const uint32_t order[6] = {0, 1, 2, 0, 2, 3};
        std::vector<uint8_t> bytes(4096 + sizeof order);
        std::memcpy(bytes.data(), positions, sizeof positions);
        std::memcpy(bytes.data() + 4096, order, sizeof order);
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = 64 << 10;
        d.Height = d.DepthOrArraySize = d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
        wchar_t name[128];
        look::object_name(name, link.mapping(), L"bodies", kPool);
        built = built && SUCCEEDED(gpu.dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &d, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                                    IID_PPV_ARGS(&pool))) && sender.share(pool.Get(), name);
        if (pool) {
            ComPtr<ID3D12Resource> up = buffer(gpu.dev.Get(), D3D12_HEAP_TYPE_UPLOAD, bytes.size());
            uint8_t *p = nullptr;
            up->Map(0, nullptr, reinterpret_cast<void **>(&p));
            std::memcpy(p, bytes.data(), bytes.size());
            up->Unmap(0, nullptr);
            ID3D12GraphicsCommandList *l = gpu.open();
            barrier(l, pool.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyBufferRegion(pool.Get(), 0, up.Get(), 0, bytes.size());
            barrier(l, pool.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
            gpu.wait(gpu.submit());
        }
    }
    check(built, "whole look: the scene's shapes, the cut-out, its frames and the body sent and built");
    // The lamps (view space, then the world): where, their reach, colour times power, width, kind.
    const struct { float at[3], reach, colour[3], size; uint32_t kind; } lamps[] = {
        {{2.25f, 2.f, -3.f}, 12, {22, 18, 12}, 0.6f, 1},   // behind test 12's square, from the camera's side
        {{3.f, 0.5f, -3.5f}, 10, {10, 16, 26}, 0.5f, 2},   // ... and another
        {{-5.f, 1.5f, -8.5f}, 6, {14, 10, 6}, 0.4f, 0},
        {{6.f, -1.5f, -7.f}, 7, {8, 14, 10}, 0.8f, 2},     // beside the body
        {{-6.75f, 3.5f, -8.8f}, 4, {12, 8, 8}, 0.3f, 1},   // at the marked patch
        {{0.f, -2.2f, -5.f}, 6, {16, 14, 10}, 0.6f, 2},    // over the floor
    };
    float l[3];
    look_light(l);
    const float p33 = kFar / (kNear - kFar), p43 = kNear * kFar / (kNear - kFar);
    // The meters' grids around the floor's middle, one cell above it, as the renderer places them (look_helper.inl).
    float middle[3];
    world(0, -3, -6, middle);
    const auto slot_of = [&](const LookOn &on, uint64_t scene_frame, const float (&shift)[2][2], uint64_t generation, uint32_t sr, bool reset) {
        look::Slot s{};
        s.mode = look::ModeCopy;
        s.generation = generation;
        s.render_width = kLookW;
        s.render_height = kLookH;
        s.sr = sr, s.reset = reset ? 1 : 0;
        s.motion_valid = 1;
        float view[2][16], projection[16]{};
        projection[0] = kLookP11, projection[5] = kLookP22, projection[10] = p33, projection[11] = -1, projection[14] = p43;
        for (unsigned e = 0; e < 2; ++e) {
            std::memcpy(view[e], kView, sizeof kView);
            view[e][12] -= kLookEye[e];   // (the view's last row: the eye moved along its own x)
        }
        std::memcpy(s.view, view[0], sizeof s.view);
        std::memcpy(s.previous_view, view[0], sizeof s.view);
        projection[8] = kLookSkew[0];
        std::memcpy(s.projection, projection, sizeof s.projection);
        std::memcpy(s.previous_projection, projection, sizeof s.projection);
        std::memcpy(s.jitter, shift[0], sizeof s.jitter);
        std::memcpy(s.sun_jitter, shift[0], sizeof s.sun_jitter);
        for (unsigned k = 0; k < 3; ++k)
            s.sun_light[k] = -(l[0] * kCamera[0 + k] + l[1] * kCamera[4 + k] + l[2] * kCamera[8 + k]);
        s.sun = on.sun;
        s.depth_step = 1.f / 16777216.f;
        s.scene_frame = scene_frame;
        s.sun_strength = 1;
        if (on.bodies) {
            s.bodies_pool = kPool, s.bodies = 1;
            s.body[0] = {1, 0, 4, 4096, 6, 255};
        }
        s.sun_view = on.view;
        s.sun_own = 1;
        s.bounce = 1, s.bounce_spacing = 1;
        float grid = 1;
        for (unsigned g = 0; g < look::bounce_grids; ++g, grid *= float(look::bounce_step))
            for (unsigned k = 0; k < 3; ++k)
                s.bounce_first[g][k] = int(std::floor((middle[k] - (k == 1 ? grid : 0.f)) / grid - look::bounce_at[k])) -
                                       int(look::bounce_count[g][k] / 2) + 1;
        const float sun_colour[3] = {0.9f, 0.85f, 0.75f}, sky[3] = {0.25f, 0.3f, 0.4f}, shaft[3] = {0.9f, 0.85f, 0.7f};
        std::memcpy(s.bounce_sun, sun_colour, sizeof s.bounce_sun);
        std::memcpy(s.bounce_sky, sky, sizeof s.bounce_sky);
        s.bounce_back = 0.6f, s.bounce_colour = 1, s.bounce_fill = 1, s.bounce_fill_edge = 0.3f;
        s.bounce_middle[0] = middle[0], s.bounce_middle[1] = middle[1], s.bounce_middle[2] = middle[2], s.bounce_middle[3] = -1;
        s.sun_soft = on.soft ? 0.53f : 0.f;
        s.lamp_count = 6, s.lamp_gain = 1, s.lamp_direct = on.lamps ? 1.f : 0.f, s.lamp_marked = 1;
        s.ao_strength = on.ao ? 1.f : 0.f, s.ao_radius = 2.5f, s.ao_view = on.ao_view;
        s.shaft_strength = on.shafts ? 0.5f : 0.f;
        std::memcpy(s.shaft_colour, shaft, sizeof s.shaft_colour);
        look::Slot::Eye &r = s.right;
        std::memcpy(r.view, view[1], sizeof r.view);
        std::memcpy(r.previous_view, view[1], sizeof r.view);
        projection[8] = kLookSkew[1];
        std::memcpy(r.projection, projection, sizeof r.projection);
        std::memcpy(r.previous_projection, projection, sizeof r.projection);
        std::memcpy(r.jitter, shift[1], sizeof r.jitter);
        std::memcpy(r.sun_jitter, shift[1], sizeof r.sun_jitter);
        r.reset = s.reset, r.motion_valid = 1, r.sun = s.sun, r.sun_own = 1, r.lamp_direct = s.lamp_direct, r.present = 1;
        s.lamp_show = on.balls;
        for (unsigned i = 0; i < 6; ++i) {
            float at[3];
            world(lamps[i].at[0], lamps[i].at[1], lamps[i].at[2], at);
            s.lamp[i] = {{at[0], at[1], at[2]}, lamps[i].reach, {lamps[i].colour[0], lamps[i].colour[1], lamps[i].colour[2]},
                         on.lamp_soft ? lamps[i].size : 0.f};
            s.lamp_kinds[0] |= lamps[i].kind << (2 * i);
        }
        return s;
    };
    // The eyes' pictures uploaded (the colour times `dark`), and one job's two results read back.
    const auto upload = [&](const LookLink::Textures &t, const float (&shift)[2][2], float dark) {
        LookRaster r;
        const std::vector<uint32_t> still(size_t(kLookW) * kLookH, 0);   // no motion (the camera and the scene stand still)
        for (unsigned e = 0; e < 2; ++e) {
            const LookLink::Textures &x = e ? *t.right : t;
            look_raster(e, shift[e], dark, r);
            upload_pixels(gpu, x.colour.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, kLookW, kLookH, r.colour.data());
            upload_pixels(gpu, x.depth.Get(), DXGI_FORMAT_R32_FLOAT, kLookW, kLookH, r.depth.data());
            // (The sun pass's four inputs: one texture of two slices each, the eye's slice; version 29.)
            upload_pixels(gpu, x.sun_term.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, kLookW, kLookH, r.term.data(), 4, e);
            upload_pixels(gpu, x.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, kLookW, kLookH, r.sun_depth.data(), 4, e);
            upload_pixels(gpu, x.sun_surface.Get(), DXGI_FORMAT_R32G32_UINT, kLookW, kLookH, r.surface.data(), 8, e);
            upload_pixels(gpu, x.sun_lamps.Get(), DXGI_FORMAT_R32G32_UINT, kLookW, kLookH, r.lamps.data(), 8, e);
            if (x.paint) {   // the painted colours (version 39: a slice per eye), the lamp surface's own colour, as our scenery writes them
                std::vector<uint32_t> paint(size_t(kLookW) * kLookH);
                for (size_t i = 0; i < paint.size(); ++i)
                    paint[i] = (r.lamps[2 * i] & 0xFFFFFFu) | 0xFF000000u;
                upload_pixels(gpu, x.paint.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, kLookW, kLookH, paint.data(), 4, e);
            }
            upload_pixels(gpu, x.motion.Get(), DXGI_FORMAT_R16G16_FLOAT, kLookW, kLookH, still.data());
        }
    };
    std::vector<uint8_t> out[2];
    unsigned jobs = 0, refused = 0;
    const auto job = [&](const LookLink::Textures &t, look::Slot slot) {
        const char *why = nullptr;
        link.poll();
        ++jobs;
        if (!link.usable(t.generation, why) || !link.hand_off(gpu.queue.Get(), slot, gpu.value + 1)) {
            ++refused;
            return false;
        }
        for (unsigned e = 0; e < 2; ++e)
            read_back(gpu, (e ? *t.right : t).result.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, kLookW, 0, kLookH, 4, out[e]);
        return true;
    };
    const auto generation = [&](uint32_t dlss, LookLink::Textures &t, uint32_t before = 0) {
        look::Generation g{};
        g.colour_format = DXGI_FORMAT_B8G8R8A8_UNORM;
        g.render_width = g.result_width = kLookW;
        g.render_height = g.result_height = kLookH;
        g.result_format = DXGI_FORMAT_R8G8B8A8_UNORM;
        g.sun = 1, g.views = 2, g.dlss = dlss, g.before = before;
        const char *why = nullptr;
        bool made = link.publish(g, t) && t.right && t.sun_lamps && t.right->sun_lamps;
        for (const double t0 = now_ms(); made && now_ms() - t0 < 15000 && !link.usable(t.generation, why); Sleep(1))
            link.poll();
        return made && link.usable(t.generation, why);
    };
    // The start every run shares: 8 jobs on pictures uploaded dark without the sun, then the bright picture, those jobs
    // 30 ms apart. `frame_shift(n)`: job n's shifts (with DLSS each job's own, its pictures uploaded for it).
    const LookOn all{"everything"};
    LookOn dark = all;
    dark.sun = false;
    const auto start = [&](const LookLink::Textures &t, uint32_t sr, auto frame_shift, unsigned &n) {
        bool ok = true;
        for (unsigned k = 0; k < 14; ++k, ++n) {
            float shift[2][2];
            frame_shift(n, shift);
            if (k == 8 || sr)
                upload(t, shift, k < 8 ? 0.07f : 1.f);
            const LookOn &on = k < 8 ? dark : all;
            if (k >= 8)
                Sleep(30);
            ok = job(t, slot_of(on, 2, shift, t.generation, sr, n == 0 && sr)) && ok;
        }
        return ok;
    };
    const auto fixed = [](unsigned, float (&shift)[2][2]) {
        const float eyes[2][2] = {{0.31f, -0.17f}, {-0.23f, 0.29f}};
        std::memcpy(shift, eyes, sizeof eyes);
    };
    LookLink::Textures t;
    const bool made = generation(0, t);
    check(made, "whole look: two eyes' pictures with the sun's inputs acknowledged");
    if (!made) {
        link.stop();
        gpu.link = nullptr;
        return;
    }
    // Job 1 on the empty frame (the meters' pictures emptied), then the start and 26 more jobs of everything: 40 jobs
    // with the scene, and the meters' two pictures then.
    float shift[2][2];
    fixed(0, shift);
    upload(t, shift, 0.07f);
    bool ok = job(t, slot_of(dark, 1, shift, t.generation, 0, false));
    unsigned n = 1;
    ok = start(t, 0, fixed, n) && ok;
    for (; n < 41; ++n)
        ok = job(t, slot_of(all, 2, shift, t.generation, 0, false)) && ok;
    uint64_t lit[2] = {}, texels[2] = {};
    for (unsigned k = 0; k < 2; ++k) {
        ID3D12Resource *picture = k ? link.bounce_reach() : link.bounce_light();
        const uint32_t w = k ? look::bounce_reach_width : look::bounce_light_width, h = k ? look::bounce_reach_height : look::bounce_light_height;
        const UINT texel = k ? 4 : 8;
        Golden file(k ? L"look-meters-reach.bin" : L"look-meters-light.bin", texel, w);
        std::vector<uint8_t> rows;
        const uint32_t chunk = (16u << 20) / (w * texel);
        for (uint32_t y = 0; y < h; y += chunk) {
            const uint32_t count = (std::min)(chunk, h - y);
            read_back(gpu, picture, k ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT, w, y, count, texel, rows);
            file.add(rows.data(), rows.size());
            for (size_t i = 0; i < rows.size(); i += texel) {
                uint32_t any = 0;
                for (UINT b = 0; b < texel; ++b)
                    any |= rows[i + b];
                lit[k] += any != 0;
            }
            texels[k] += uint64_t(w) * count;
        }
    }
    printf("whole look: after 40 jobs with the scene the meters' light picture has %llu of %llu texels written (%.1f %%), the reach "
           "picture %llu of %llu (%.1f %%)\n", static_cast<unsigned long long>(lit[0]), static_cast<unsigned long long>(texels[0]),
           100.0 * double(lit[0]) / double(texels[0]), static_cast<unsigned long long>(lit[1]), static_cast<unsigned long long>(texels[1]),
           100.0 * double(lit[1]) / double(texels[1]));
    check(lit[0] * 4 > texels[0] && lit[1] * 4 > texels[1], "whole look: the light meters change their two pictures from the emptied ones");
    // The cases, each one job: everything, then each feature off or in its other form, then the views.
    std::vector<LookOn> cases(12, all);
    cases[1].name = "lamps-hard", cases[1].lamp_soft = false;
    cases[2].name = "lamp-balls", cases[2].balls = true;
    cases[3].name = "ao-view", cases[3].ao_view = true;
    cases[4].name = "soft-off", cases[4].soft = false;
    cases[5].name = "ao-off", cases[5].ao = false;
    cases[6].name = "shafts-off", cases[6].shafts = false;
    cases[7].name = "lamps-off", cases[7].lamps = false;
    cases[8].name = "bodies-off", cases[8].bodies = false;
    for (uint32_t v = 1; v <= 3; ++v)
        cases[8 + v].name = v == 1 ? "sun-view-1" : v == 2 ? "sun-view-2" : "sun-view-3", cases[8 + v].view = v;
    std::vector<std::vector<uint8_t>> pictures[2];
    for (const LookOn &c : cases) {
        ok = job(t, slot_of(c, 2, shift, t.generation, 0, false)) && ok;
        for (unsigned e = 0; e < 2; ++e) {
            const std::string name = std::string("look-") + c.name + (e ? "-right.rgba" : "-left.rgba");
            Golden(std::wstring(name.begin(), name.end()), 4, kLookW).add(out[e].data(), out[e].size());
            pictures[e].push_back(out[e]);
        }
    }
    check(ok && !refused, "whole look: every job handed off");
    // Coverage: the two eyes differ, and each feature's case differs from everything's, in both eyes together.
    const auto apart = [](const std::vector<uint8_t> &a, const std::vector<uint8_t> &b) {
        unsigned d = 0;
        for (size_t i = 0; i < a.size() && a.size() == b.size(); i += 4)
            d += std::memcmp(a.data() + i, b.data() + i, 4) != 0;
        return a.size() == b.size() ? d : ~0u;
    };
    const unsigned eyes = apart(pictures[0][0], pictures[1][0]);
    printf("whole look: the two eyes' pictures of everything differ in %u of %u pixels\n", eyes, kLookW * kLookH);
    check(eyes > 1000 && eyes != ~0u, "whole look: the two eyes see different pictures (two cameras)");
    const char *covers[12] = {nullptr, "soft lamp shadows (hard lamps)", "lamp balls", "contact shading's check view", "soft sun edges (off)",
                              "contact shading (off)", "light shafts (off)", "lamps (off)", "the bodies (off)",
                              "the sun check view (sun view 1)", "sun only (sun view 2)", "no sun (sun view 3)"};
    for (unsigned k = 1; k < cases.size(); ++k) {
        const unsigned left = apart(pictures[0][k], pictures[0][0]), right = apart(pictures[1][k], pictures[1][0]);
        printf("whole look: %s: %u and %u pixels differ from everything's (left, right eye)\n", cases[k].name, left, right);
        check(left > 0 && right > 0 && left != ~0u && right != ~0u, (std::string("whole look: the case changes the picture: ") + covers[k]).c_str());
    }
    const auto halton = [](uint32_t i, uint32_t b) { float f = 1, r = 0; for (; i; i /= b) { f /= float(b); r += f * float(i % b); } return r; };
    const auto halton_shift = [&](unsigned j, float (&s)[2][2]) {
        for (unsigned e = 0; e < 2; ++e)
            s[e][0] = halton(j % 32 + 1 + 3 * e, 2) - 0.5f, s[e][1] = halton(j % 32 + 1 + 3 * e, 3) - 0.5f;
    };
    // With --nvidia: the same start through DLAA for both eyes (each job its own Halton (2, 3) shift, the right eye's a
    // little further along it), then 8 frames of everything, each a pair of reference pictures.
    if (!g_nvidia_dir.empty()) {
        LookLink::Textures d;
        const bool dlaa = generation(look::SrDlaa, d);
        long sr_state = 0;
        unsigned code = 0;
        link.sr_status(sr_state, code);
        check(dlaa && sr_state == look::PartReady, "whole look + dlaa: two eyes' pictures with DLAA made and acknowledged");
        if (dlaa) {
            unsigned j = 0;
            bool fine = start(d, 1, halton_shift, j);
            unsigned changed = 0, eyes_apart = 0;
            for (unsigned f = 0; f < 8; ++f, ++j) {
                halton_shift(j, shift);
                upload(d, shift, 1.f);
                fine = job(d, slot_of(all, 2, shift, d.generation, 1, false)) && fine;
                eyes_apart += apart(out[0], out[1]);
                for (unsigned e = 0; e < 2; ++e) {
                    char name[48];
                    snprintf(name, sizeof name, "look-dlaa-%u-%s.rgba", f, e ? "right" : "left");
                    Golden(std::wstring(name, name + std::strlen(name)), 4, kLookW).add(out[e].data(), out[e].size());
                    changed += apart(out[e], pictures[e][0]);
                }
            }
            // Then 4 frames more: DLAA's picture is the result itself (the direct path), against the reference's final
            // copy of it.
            for (unsigned f = 0; f < 4; ++f, ++j) {
                halton_shift(j, shift);
                upload(d, shift, 1.f);
                fine = job(d, slot_of(all, 2, shift, d.generation, 1, false)) && fine;
                for (unsigned e = 0; e < 2; ++e) {
                    char name[48];
                    snprintf(name, sizeof name, "look-dlaa-still-%u-%s.rgba", f, e ? "right" : "left");
                    Golden(std::wstring(name, name + std::strlen(name)), 4, kLookW).add(out[e].data(), out[e].size());
                    changed += apart(out[e], pictures[e][0]);
                }
            }
            link.sr_status(sr_state, code);
            printf("whole look + dlaa: 8 frames through DLAA and 4 more, %u pixels apart from the pictures "
                   "without it, the eyes %u apart\n", changed, eyes_apart);
            check(fine && changed > 0 && eyes_apart > 0 && sr_state == look::PartReady, "whole look + dlaa: DLAA ran on both eyes in every frame");
        }
    }
    // Path tracing: Ray Reconstruction's picture (--nvidia), or FSR's after our
    // own grain remover (AMD's DLLs beside the helper), is the result itself, with no final copy of it (the direct path).
    // Eight frames: four with the colour as the picture before effects (look::TracedBefore unset, "before" never
    // written), four with an effect over a darker "before". Path tracing lays the effect over its own light, so those
    // four are brighter; today's light never reads "before". Ray Reconstruction's are reference pictures (the same from
    // run to run, so a helper that copied its picture and one that does not must agree to the byte); FSR's after our
    // grain remover are not (they differ by a few thousand bytes from one run of the same helper to the next).
    const auto traced = [&](const char *name, uint32_t before) {
        LookLink::Textures d;
        const bool made = generation(look::SrDlaa, d, before) && d.before && d.right->before;
        check(made, (std::string(name) + ": two eyes' pictures for path tracing acknowledged").c_str());
        if (!made)
            return;
        const LookOn &still = all;
        bool fine = true;
        uint64_t bright[2] = {};
        for (unsigned f = 0; f < 8; ++f) {
            halton_shift(f, shift);
            upload(d, shift, 1.f);
            for (unsigned e = 0; f >= 4 && e < 2; ++e) {
                LookRaster r;
                look_raster(e, shift[e], 0.6f, r);
                upload_pixels(gpu, (e ? *d.right : d).before.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, kLookW, kLookH, r.colour.data());
            }
            look::Slot s = slot_of(still, 2, shift, d.generation, 1, f == 0);
            s.traced = 1, s.traced_flags = f >= 4 ? uint32_t(look::TracedBefore) : 0u;
            s.traced_set[look::TracedBounce] = 1, s.traced_set[look::TracedBounces] = 1;
            fine = job(d, s) && fine;
            for (unsigned e = 0; e < 2; ++e) {
                char file[64];
                snprintf(file, sizeof file, "look-%s-%u-%s.rgba", name, f, e ? "right" : "left");
                if (!(before & look::GenerationFsr))
                    Golden(std::wstring(file, file + std::strlen(file)), 4, kLookW).add(out[e].data(), out[e].size());
                for (size_t i = 0; i < out[e].size(); ++i)
                    bright[f / 4] += i % 4 == 3 ? 0u : out[e][i];
            }
        }
        printf("%s: 8 frames straight into the result; the four with an effect over a darker \"before\" are %.1f %% brighter\n", name,
               bright[0] ? 100.0 * (double(bright[1]) / double(bright[0]) - 1) : 0.0);
        check(fine && bright[1] > bright[0] + bright[0] / 20,
              (std::string(name) + ": path tracing ran in every frame (the effect laid over its light)").c_str());
    };
    // Path tracing that cannot start: without --nvidia the helper runs as without Ray Reconstruction's DLL (XI12_NO_RR=1;
    // NVIDIA's driver can hold a copy of its own). It says so, and the renderer reads it (it went unread: the panel said
    // path tracing was on).
    if (g_nvidia_dir.empty()) {
        LookLink::Textures d;
        check(generation(look::SrDlaa, d, 1 | 2) && d.before, "path tracing without Ray Reconstruction: pictures acknowledged");
        long traced_state = look::PartOff;
        unsigned traced_code = 0;
        link.traced_status(traced_state, traced_code);
        printf("path tracing without Ray Reconstruction: state %ld, code 0x%08X\n", traced_state, traced_code);
        check(traced_state == look::PartFailed, "path tracing without Ray Reconstruction: the renderer reads that it could not start");
    }
    if (!g_nvidia_dir.empty())
        traced("traced", 1 | 2);
    if (fsr_beside_helper())
        traced("traced-fsr", 1 | 2 | look::GenerationFsr);
    gpu.wait(gpu.value);
    link.poll();
    link.stop();
    check(link.state() == LookLink::Off, "whole look: stopped");
    gpu.link = nullptr;
}

// The run's end: the debug layer's errors, the reference's summary (every picture written or compared, none differing or
// missing, and none of the reference's left unreached; with --whole-look only test 27's part of it), the counts.
int finish(Gpu &gpu) {
    gpu.wait(gpu.value);
    if (g_debug) {
        const UINT64 errors = gpu.errors();
        check(errors == 0, "debug layer: no errors in the test process");
        check(xi12::g_debug_lines == 0, "debug layer: no errors reported by the helpers");
        printf("debug layer: %llu errors in the test process (the helper's are in its log line above)\n",
               static_cast<unsigned long long>(errors));
    }
    if (!g_golden.empty()) {
        unsigned unreached = 0;
        WIN32_FIND_DATAW f;
        const HANDLE h = g_golden_write ? INVALID_HANDLE_VALUE : FindFirstFileW((g_golden + L"\\*").c_str(), &f);
        for (BOOL more = h != INVALID_HANDLE_VALUE; more; more = FindNextFileW(h, &f)) {
            const std::wstring name = f.cFileName;
            if ((f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (g_whole_look && name.rfind(L"look-", 0)))
                continue;
            if (std::find(g_golden_names.begin(), g_golden_names.end(), name) == g_golden_names.end() && unreached++ < 8)
                printf("  golden: the reference's %ls was not reached\n", name.c_str());
        }
        if (h != INVALID_HANDLE_VALUE)
            FindClose(h);
        printf("golden: %u pictures %s, %u differ (%llu bytes), %u missing, %u of the reference's not reached\n", g_golden_frames,
               g_golden_write ? "written" : "compared with the reference's", g_golden_differ,
               static_cast<unsigned long long>(g_golden_bytes), g_golden_missing, unreached);
        check(g_golden_frames > 0 && !g_golden_differ && !g_golden_missing && !unreached,
              g_golden_write ? "golden: every reference picture written" : "golden: every reference picture bit-identical to the reference's");
    }
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) {
        printf("usage: look-helper-tests <xiris-helper.exe> [--debug | --gbv] [--nvidia <folder>] [--golden[-write] <folder>] "
               "[--whole-look]\n");
        return 2;
    }
    if (!wcsncmp(argv[1], L"Local\\XI12-LOOK-", 16))
        return stand_in(argv[1]);
    g_exe = argv[1];
    for (int i = 2; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--nvidia") && i + 1 < argc)
            g_nvidia_dir = argv[++i];
        if (!wcscmp(argv[i], L"--debug"))
            g_debug = 1;
        if (!wcscmp(argv[i], L"--gbv"))   // the debug layer with GPU-based validation in the helper (Control::debug 2)
            g_debug = 2;
        if ((!wcscmp(argv[i], L"--golden") || !wcscmp(argv[i], L"--golden-write")) && i + 1 < argc) {
            g_golden_write = !wcscmp(argv[i], L"--golden-write");
            g_golden = argv[++i];
            if (g_golden_write)
                CreateDirectoryW(g_golden.c_str(), nullptr);
        }
        if (!wcscmp(argv[i], L"--whole-look"))
            g_whole_look = true;
        if (!wcscmp(argv[i], L"--light") && i + 1 < argc)
            g_light_early = uint32_t(wcstoul(argv[++i], nullptr, 10));
        if (!wcscmp(argv[i], L"--owner-child"))
            return owner_child();
    }
    // 0. The present throttle: whatever mix of frames with and without a hand-off (one extra submission each), the CPU
    // waits for the end of the frame two back, as it does today with the helper off.
    {
        bool right = true;
        const char *patterns[] = {"0000000000", "1111111111", "0101010101", "1100100111", "0001110000"};
        for (const char *p : patterns) {
            uint64_t value = 0, ends[16]{};
            for (int f = 0; p[f]; ++f) {
                const unsigned now = p[f] == '1', last = f ? p[f - 1] == '1' : 0;
                value += 1 + now;   // a frame: its present's submission, plus the hand-off's
                ends[f] = value;
                const uint64_t want = f >= 2 ? ends[f - 2] : 0;
                right = right && LookLink::throttle(value, now + last) == want;
            }
        }
        check(right, "the throttle waits for the end of the frame two back, with and without hand-offs");
    }

    Gpu gpu;
    if (!gpu.init(g_debug != 0)) {
        printf("no D3D12 device\n");
        return 2;
    }
    if (g_whole_look) {   // test 27 alone: the quick check after a change that must leave the picture alone
        whole_look_test(gpu);
        return finish(gpu);
    }
    LookLink link;
    gpu.link = &link;

    // 0b. Opening by name the way the helper does under Wine, where OpenSharedHandleByName is missing (look_open.hpp: gdi32's
    // D3DKMT calls, which Windows has too): a named buffer opens as the same buffer.
    {
        wchar_t buffer_name[64];
        swprintf_s(buffer_name, L"XI12-OPEN-%lu-buffer", GetCurrentProcessId());
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = 4096;
        d.Height = d.DepthOrArraySize = d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
        ComPtr<ID3D12Resource> shared, shared_again;
        HANDLE made = nullptr, opened = nullptr;
        const bool built = SUCCEEDED(gpu.dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &d, D3D12_RESOURCE_STATE_COMMON,
                                                                      nullptr, IID_PPV_ARGS(&shared))) &&
                           SUCCEEDED(gpu.dev->CreateSharedHandle(shared.Get(), nullptr, GENERIC_ALL, buffer_name, &made));
        const bool buffer_open = built && SUCCEEDED(look::open_kmt_name(buffer_name, &opened)) &&
                                 SUCCEEDED(gpu.dev->OpenSharedHandle(opened, IID_PPV_ARGS(&shared_again))) &&
                                 shared_again->GetDesc().Width == 4096;
        for (HANDLE h : {made, opened})
            if (h)
                CloseHandle(h);
        check(built, "by name, Wine's way: a named shared buffer");
        check(buffer_open, "by name, Wine's way: the buffer opens");
    }

    // 0c. A graphics DLL that cannot load (#8): a copy of the helper in a folder of its own, beside a d3d12.dll that is not a
    // DLL, ends with look::exit_dll_missing, and its log (beside it) names the DLL and the copy the loader tried. Linked to
    // load at start, the helper never ran a line and Windows ended it with 0xC000007B.
    {
        wchar_t temp[MAX_PATH], dir[MAX_PATH];
        GetTempPathW(MAX_PATH, temp);
        swprintf_s(dir, L"%lsxiris-dll-test-%lu", temp, GetCurrentProcessId());
        CreateDirectoryW(dir, nullptr);
        const std::wstring exe = std::wstring(dir) + L"\\xiris-helper.exe", dll = std::wstring(dir) + L"\\d3d12.dll",
                           log = std::wstring(dir) + L"\\xiris-helper.log";
        bool ready = CopyFileW(g_exe.c_str(), exe.c_str(), FALSE);
        if (FILE *f = _wfopen(dll.c_str(), L"wb")) {
            fputs("not a DLL", f);
            fclose(f);
        } else {
            ready = false;
        }
        DWORD code = 0;
        if (ready) {
            std::wstring command = L"\"" + exe + L"\" Local\\XI12-NO-BLOCK";
            STARTUPINFOW si{sizeof si};
            PROCESS_INFORMATION pi{};
            // Windows' default error mode, not this test's: the helper itself must keep the "Bad Image" box away.
            if (CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_DEFAULT_ERROR_MODE,
                               nullptr, dir, &si, &pi)) {
                if (WaitForSingleObject(pi.hProcess, 30000) != WAIT_OBJECT_0)
                    TerminateProcess(pi.hProcess, 1);
                GetExitCodeProcess(pi.hProcess, &code);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
        }
        std::string text;
        if (FILE *f = _wfopen(log.c_str(), L"rb")) {
            char part[4096];
            for (size_t n; (n = fread(part, 1, sizeof part, f)) > 0;)
                text.append(part, n);
            fclose(f);
        }
        if (code != look::exit_dll_missing)
            printf("  the helper beside a broken d3d12.dll ended with exit code 0x%08lX\n", code);
        check(ready && code == look::exit_dll_missing, "a d3d12.dll that is not a DLL: the helper ends with exit code 6");
        check(text.find("start: d3d12.dll could not be loaded (error 193)") != std::string::npos &&
                  text.find("\\d3d12.dll: 9 bytes, not a DLL") != std::string::npos,
              "a d3d12.dll that is not a DLL: xiris-helper.log names it and the copy tried");
        for (const std::wstring &file : {exe, dll, log})
            DeleteFileW(file.c_str());
        RemoveDirectoryW(dir);
    }

    // 1. Start, Ready, a generation acknowledged; 300 checked round trips with up to three in flight.
    check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug), "start");
    check(wait_ready(link, 15000), "Ready");
    {
        Trips trips(gpu, link);
        check(trips.generation(203, 117), "generation acknowledged");
        bool all = true;
        const double t0 = now_ms();
        for (uint32_t f = 1; f <= 300 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        all = trips.drain() && all;
        check(all, "300 round trips, every pixel exact");
        printf("300 round trips in %.0f ms; hand-offs %llu\n", now_ms() - t0, static_cast<unsigned long long>(link.handed()));
        // 2. Mark mode: the copy with a 64-pixel magenta corner.
        all = true;
        for (uint32_t f = 301; f <= 320 && all; ++f)
            all = trips.frame(f, look::ModeMark);
        check(trips.drain() && all, "mark mode: the corner and the rest exact");
        // 3. A new generation (a new size), and back.
        check(trips.generation(150, 90), "second generation acknowledged");
        all = true;
        for (uint32_t f = 321; f <= 360 && all; ++f)
            all = trips.frame(f, f & 1 ? look::ModeCopy : look::ModeMark);
        check(trips.drain() && all, "round trips on the second generation");
        check(trips.generation(203, 117), "third generation acknowledged");
        for (uint32_t f = 361; f <= 400 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all, "round trips on the third generation");
        uint64_t jobs = 0;
        double mean = 0, max = 0;
        for (const double t = now_ms(); link.job_stats(jobs, mean, max), jobs < 400 && now_ms() - t < 2000;)
            Sleep(10);   // the helper collects job times between its passes
        check(jobs == 400, "the helper timed every hand-off's job, and only those (not the warm-ups)");
        printf("helper jobs %llu, GPU %.3f ms mean, %.3f ms max\n", static_cast<unsigned long long>(jobs), mean, max);

        // 4. An idle helper that holds its answers is not rescued: nothing is owed.
        link.test_hold(true);
        const double t1 = now_ms();
        while (now_ms() - t1 < 2000) {
            link.poll();
            Sleep(10);
        }
        check(link.state() == LookLink::Ready, "an idle, holding helper stays in use");
        link.test_hold(false);
        check(trips.frame(401, look::ModeCopy) && trips.drain(), "round trip after the hold");

        // 5. The helper killed with a wait queued: the queue runs on within the rescue time, one log line.
        link.test_hold(true);
        Sleep(50);
        const int before = xi12::g_stopped_lines;
        check(trips.frame(402, look::ModeCopy), "hand-off queued before the kill");
        TerminateProcess(link.process(), 7);
        const double t2 = now_ms();
        gpu.wait(gpu.value);
        const double rescue = now_ms() - t2;
        printf("killed: queue ran on after %.0f ms (done fence now %llu)\n", rescue,
               static_cast<unsigned long long>(link.done_value()));
        check(rescue < 2500, "killed helper: the queue runs on within the rescue time");
        link.poll();   // the next frame's check (Windows may have released the wait itself as the helper ended)
        check(link.state() == LookLink::Dead && std::strstr(link.why(), "ended"), "killed helper: stopped, and why");
        check(xi12::g_stopped_lines == before + 1, "killed helper: one log line");
        trips.frame_value[402 % kRing] = 0;   // that frame's result is stale by design
        const char *why = nullptr;
        check(!link.usable(trips.tex.generation, why), "no hand-offs after the rescue");
        check(trips.frame(403, look::ModeCopy, false), "a frame after the rescue takes the plain path");
        check(trips.drain(), "the plain frame completes");
        for (int i = 0; i < 20; ++i)
            link.poll();
        check(xi12::g_stopped_lines == before + 1, "no retries after the rescue");
    }

    // 6. A helper that stops answering with a wait queued: rescued after the 1-second limit.
    link.poll();
    check(link.rearm(), "re-arm after the rescue");
    check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug) && wait_ready(link, 15000), "second helper Ready");
    {
        Trips trips(gpu, link);
        check(trips.generation(96, 64), "second helper: generation acknowledged");
        check(trips.frame(1, look::ModeCopy) && trips.drain(), "second helper: round trip");
        link.test_hold(true);
        Sleep(50);
        check(trips.frame(2, look::ModeCopy), "hand-off queued before the stall");
        const double t0 = now_ms();
        gpu.wait(gpu.value);
        const double rescue = now_ms() - t0;
        printf("stalled: queue ran on after %.0f ms\n", rescue);
        check(rescue >= 950 && rescue < 3500, "stalled helper: rescued after about a second");
        check(link.state() == LookLink::Dead && std::strstr(link.why(), "no answer"), "stalled helper: stopped, and why");
        trips.frame_value[2 % kRing] = 0;
    }

    // 7. A stand-in that never opens the fences: the link's own CPU signal releases the queue.
    link.poll();
    check(link.rearm(), "re-arm after the stall");
    {
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        check(link.start(gpu.dev.Get(), gpu.fence.Get(), self, 0) && wait_ready(link, 15000), "stand-in Ready");
        Trips trips(gpu, link);
        check(trips.generation(64, 32), "stand-in: generation acknowledged");
        const int before = xi12::g_stopped_lines;
        check(trips.frame(1, look::ModeCopy), "stand-in: hand-off queued");
        const double t0 = now_ms();
        gpu.wait(gpu.value);
        const double rescue = now_ms() - t0;
        printf("stand-in: queue ran on after %.0f ms (done fence now %llu)\n", rescue, static_cast<unsigned long long>(link.done_value()));
        check(rescue >= 950 && rescue < 3500, "stand-in: rescued after about a second");
        check(link.done_value() == 1, "stand-in: the done fence was raised by the link to the hand-off, not by Windows");
        check(xi12::g_stopped_lines == before + 1 && link.state() == LookLink::Dead, "stand-in: stopped, one log line");
        trips.frame_value[1 % kRing] = 0;
    }

    // 8. A clean stop.
    link.poll();
    check(link.rearm(), "re-arm after the stand-in (its queued wait passed)");
    check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug) && wait_ready(link, 15000), "third helper Ready");
    {
        Trips trips(gpu, link);
        check(trips.generation(64, 64) && trips.frame(1, look::ModeMark) && trips.drain(), "third helper: round trip");
        HANDLE process = nullptr;
        DuplicateHandle(GetCurrentProcess(), link.process(), GetCurrentProcess(), &process, SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, 0);
        gpu.wait(gpu.value);
        Sleep(200);
        link.poll();   // the helper's debug-layer count, if any
        link.stop();
        DWORD code = 99;
        check(process && WaitForSingleObject(process, 2000) == WAIT_OBJECT_0 && GetExitCodeProcess(process, &code) && code == 0,
              "stop: the helper exits with code 0");
        if (process)
            CloseHandle(process);
        check(link.state() == LookLink::Off, "stop: the link is off");
    }

    // 8b. No shared fences, as under Wine (look_relay.hpp; XIRIS_HELPER_FENCES=cpu here): checked round trips, a new
    // generation, a killed helper rescued with a wait queued, and a clean stop.
    SetEnvironmentVariableW(L"XIRIS_HELPER_FENCES", L"cpu");
    check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug) && wait_ready(link, 15000), "no shared fences: helper Ready");
    check(link.cpu_fences(), "no shared fences: the link hands over through the processor");
    {
        Trips trips(gpu, link);
        check(trips.generation(203, 117), "no shared fences: generation acknowledged");
        bool all = true;
        const double t0 = now_ms();
        for (uint32_t f = 1; f <= 300 && all; ++f)
            all = trips.frame(f, f & 1 ? look::ModeCopy : look::ModeMark);
        check(trips.drain() && all, "no shared fences: 300 round trips, every pixel exact");
        printf("no shared fences: 300 round trips in %.0f ms\n", now_ms() - t0);
        check(trips.generation(150, 90), "no shared fences: second generation acknowledged");
        all = true;
        for (uint32_t f = 301; f <= 340 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all, "no shared fences: round trips on the second generation");
        link.test_hold(true);
        Sleep(50);
        const int before = xi12::g_stopped_lines;
        check(trips.frame(341, look::ModeCopy), "no shared fences: hand-off queued before the kill");
        TerminateProcess(link.process(), 7);
        const double t1 = now_ms();
        gpu.wait(gpu.value);
        const double rescue = now_ms() - t1;
        printf("no shared fences, killed: queue ran on after %.0f ms\n", rescue);
        check(rescue < 2500, "no shared fences, killed helper: the queue runs on within the rescue time");
        link.poll();
        check(link.state() == LookLink::Dead && xi12::g_stopped_lines == before + 1, "no shared fences, killed helper: stopped, one log line");
        trips.frame_value[341 % kRing] = 0;
    }
    link.poll();
    check(link.rearm(), "no shared fences: re-arm after the kill");
    check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug) && wait_ready(link, 15000), "no shared fences: second helper Ready");
    {
        Trips trips(gpu, link);
        check(trips.generation(64, 64) && trips.frame(1, look::ModeMark) && trips.drain(), "no shared fences: second helper's round trip");
        gpu.wait(gpu.value);
        link.stop();
        check(link.state() == LookLink::Off && !link.cpu_fences(), "no shared fences: a clean stop");
    }
    SetEnvironmentVariableW(L"XIRIS_HELPER_FENCES", nullptr);

    // 9. A missing file: one failure, no retries.
    {
        const int before = xi12::g_stopped_lines;
        check(!link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe + L".missing", 0), "missing file: start fails");
        check(link.state() == LookLink::Dead && link.missing() && std::strstr(link.why(), "not in the xiris folder"), "missing file: stopped, named as missing");
        for (int i = 0; i < 20; ++i)
            link.poll();
        check(xi12::g_stopped_lines == before + 1, "missing file: one log line, no retries");
        check(link.rearm(), "missing file: re-arm");
    }

    // 10. A wrong version: the helper refuses at once.
    {
        const double t0 = now_ms();
        check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, 0, {}, look::version + 98), "wrong version: launched");
        check(!wait_ready(link, 15000) && link.state() == LookLink::Dead && std::strstr(link.why(), "exit code 4") &&
              link.other_version(), "wrong version: refused (exit code 4), named as another version");
        check(now_ms() - t0 < 5000, "wrong version: refused fast");
        check(link.rearm(), "wrong version: re-arm");
    }

    // 10b. The start-up steps in xiris-helper.log, each written before it is taken: a control block that is not there
    // ends the helper with code 2 and a line naming it; a good start names its steps through to "ready".
    {
        const std::wstring log_path = g_exe.substr(0, g_exe.find_last_of(L"\\/") + 1) + L"xiris-helper.log";
        const auto log_from = [&](long from) {
            std::string text;
            if (FILE *f = _wfsopen(log_path.c_str(), L"rb", _SH_DENYNO)) {
                if (!std::fseek(f, from, SEEK_SET)) {
                    char chunk[4096];
                    for (size_t n; (n = std::fread(chunk, 1, sizeof chunk, f)) > 0;)
                        text.append(chunk, n);
                }
                std::fclose(f);
            }
            return text;
        };
        const auto log_end = [&] { return long(log_from(0).size()); };
        long from = log_end();
        std::wstring command = L"\"" + g_exe + L"\" \"Local\\XI12-LOOK-not-there\"";
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        DWORD code = 99;
        if (CreateProcessW(g_exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 10000);
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        const std::string missing = log_from(from);
        check(code == 2 && missing.find("start: the control block Local\\XI12-LOOK-not-there") != std::string::npos &&
                  missing.find("start: the control block could not be opened (error 2)") != std::string::npos,
              "start-up steps: a missing control block ends with code 2, named in xiris-helper.log");
        from = log_end();
        check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug) && wait_ready(link, 15000), "start-up steps: helper Ready");
        const std::string good = log_from(from);
        const size_t device = good.find("start: the device"), fence = good.find("start: the renderer's inputs"),
                     ready = good.find("start: ready");
        check(device != std::string::npos && fence != std::string::npos && ready != std::string::npos && device < fence && fence < ready,
              "start-up steps: the device, the renderer's fence, then ready, in order");
        link.stop();
        check(link.state() == LookLink::Off, "start-up steps: the link is off");
    }

    // DLSS, DLAA (only with --nvidia): made before its pictures are acknowledged, then 20 frames through it with a frame
    // without it in between (the exact copy); then Performance.
    if (!g_nvidia_dir.empty()) {
        check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug, g_nvidia_dir) && wait_ready(link, 15000), "dlss: helper Ready");
        Trips trips(gpu, link);
        const double t0 = now_ms();
        check(trips.generation(640, 360, look::SrDlaa), "dlss: pictures acknowledged, DLSS made first");
        long state = 0;
        unsigned result = 0;
        link.sr_status(state, result);
        printf("dlss: made in %.0f ms, state %ld, result 0x%08X\n", now_ms() - t0, state, result);
        check(state == look::PartReady, "dlss: the helper made DLSS (DLAA)");
        trips.sr = 1;
        bool all = true;
        for (uint32_t f = 1; f <= 20 && all; ++f) {
            trips.sr = f == 8 ? 0 : 1;   // one frame without it in between
            all = trips.frame(f, look::ModeCopy);
        }
        check(trips.drain() && all, "dlss: 20 frames through DLAA (the frame without it exact)");
        link.sr_status(state, result);
        check(state == look::PartReady, "dlss: still in use");
        printf("dlss: %zu pixel changes, the largest mean change %.1f of 765 a pixel\n", trips.ngx_changed, trips.ngx_mean_max);
        check(trips.ngx_changed > 0, "dlss: it wrote every frame, and the picture is still the input");
        // Performance, the picture at 320 x 180 rebuilt at 640 x 360.
        check(trips.generation(320, 180, look::SrPerformance, 640, 360), "dlss performance: pictures acknowledged");
        link.sr_status(state, result);
        check(state == look::PartReady, "dlss performance: made");
        trips.ngx_mean_max = 0;
        trips.sr = 1;
        all = true;
        for (uint32_t f = 31; f <= 42 && all; ++f) {
            trips.sr = f == 36 ? 0 : 1;   // one frame without it: the helper's copy is the whole picture enlarged, exactly
            all = trips.frame(f, look::ModeCopy);
        }
        check(trips.drain() && all, "dlss performance: 12 frames rebuilt at twice the size (the frame without it exact)");
        link.sr_status(state, result);
        check(state == look::PartReady, "dlss performance: still in use");
        printf("dlss performance: the largest mean change from the picture enlarged %.1f of 765 a pixel\n", trips.ngx_mean_max);
        gpu.wait(gpu.value);
        link.poll();
        link.stop();
        check(link.state() == LookLink::Off, "dlss: stopped");
    }

    // A helper started with the game, ahead of any look (LookLink::stop(0)): one nothing was ever handed to is let go
    // without waiting for its goodbye, and its process ends.
    {
        check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug, g_nvidia_dir) && wait_ready(link, 15000), "unused: helper Ready");
        const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, link.pid());
        const double t0 = now_ms();
        link.stop(0);
        const double took = now_ms() - t0;
        printf("unused: let go in %.0f ms\n", took);
        check(link.state() == LookLink::Off && took < 500, "unused: stopped without a wait");
        check(process && WaitForSingleObject(process, 5000) == WAIT_OBJECT_0, "unused: its process ended");
        if (process)
            CloseHandle(process);
    }

    // The light's parts at their first use (version 54): a helper told to open none at its start has neither the sun nor
    // bounce light; pictures that ask for the sun open it before they are acknowledged; then bounce light (its pictures
    // made by the link when first wanted), its check views and path tracing's program the same way; the hand-offs after
    // are answered as ever.
    {
        const std::wstring log_path = g_exe.substr(0, g_exe.find_last_of(L"\\/") + 1) + L"xiris-helper.log";
        long from = 0;
        if (FILE *f = _wfsopen(log_path.c_str(), L"rb", _SH_DENYNO)) {
            if (!std::fseek(f, 0, SEEK_END))
                from = std::ftell(f);
            std::fclose(f);
        }
        const auto said = [&](const char *line) {
            std::string text;
            if (FILE *f = _wfsopen(log_path.c_str(), L"rb", _SH_DENYNO)) {
                if (!std::fseek(f, from, SEEK_SET)) {
                    char part[4096];
                    for (size_t n; (n = std::fread(part, 1, sizeof part, f)) > 0;)
                        text.append(part, n);
                }
                std::fclose(f);
            }
            return text.find(line) != std::string::npos;
        };
        link.light_early(0);
        check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug, g_nvidia_dir) && wait_ready(link, 15000), "first use: helper Ready");
        link.light_early(look::EarlyAll);
        long sun = -1, bounce = -1;
        unsigned result = 0, casters = 0, assets = 0;
        link.poll();
        link.sun_status(sun, result, casters, assets);
        link.bounce_status(bounce, result);
        check(sun == look::PartOff && bounce == look::PartOff && !link.bounce_light() && !link.sun_features(),
              "first use: neither the sun nor bounce light at the start");
        Trips trips(gpu, link);
        check(trips.generation(320, 180), "first use: pictures without the light acknowledged");
        link.sun_status(sun, result, casters, assets);
        check(sun == look::PartOff, "first use: the sun still not opened (not asked for)");
        trips.sun = 1;
        double t0 = now_ms();
        check(trips.generation(320, 180), "first use: pictures with the sun's inputs acknowledged");
        link.sun_status(sun, result, casters, assets);
        printf("first use: the sun opened with its pictures in %.0f ms (state %ld, features %u)\n", now_ms() - t0, sun, link.sun_features());
        check(sun == look::PartReady && link.sun_features(), "first use: the sun opened before its pictures were acknowledged");
        if (link.sun_features() & look::SunRays) {
            check(link.make_bounce() && link.bounce_light() && link.bounce_reach(), "first use: the link made bounce light's pictures");
            t0 = now_ms();
            check(trips.generation(320, 180, 0, 0, 0, look::GenerationBounce | look::GenerationViews | 2),
                  "first use: pictures for bounce light, its views and path tracing acknowledged");
            link.bounce_status(bounce, result);
            printf("first use: bounce light, its check views and path tracing opened in %.0f ms (state %ld)\n", now_ms() - t0, bounce);
            check(bounce == look::PartReady, "first use: bounce light opened for them");
            check(said("traced: its program made") && said("bounce: check views"), "first use: path tracing's program and the check views made for them");
        }
        bool all = true;
        for (uint32_t f = 1; f <= 6 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all, "first use: 6 frames after, each result the exact copy");
        gpu.wait(gpu.value);
        link.poll();
        // (its process gone before the next test's helper starts: that one opens the same log, which this one holds)
        const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, link.pid());
        link.stop();
        check(link.state() == LookLink::Off, "first use: stopped");
        check(process && WaitForSingleObject(process, 5000) == WAIT_OBJECT_0, "first use: its process ended");
        if (process)
            CloseHandle(process);
    }

    // ... and NVIDIA's own part started ahead with it (LookLink::nvidia_early; only with --nvidia): right after Ready,
    // before any pictures; DLSS is then made as ever.
    if (!g_nvidia_dir.empty()) {
        const std::wstring log_path = g_exe.substr(0, g_exe.find_last_of(L"\\/") + 1) + L"xiris-helper.log";
        const auto said = [&](long from) {
            std::string text;
            if (FILE *f = _wfsopen(log_path.c_str(), L"rb", _SH_DENYNO)) {
                if (!std::fseek(f, from, SEEK_SET)) {
                    char part[4096];
                    for (size_t n; (n = std::fread(part, 1, sizeof part, f)) > 0;)
                        text.append(part, n);
                }
                std::fclose(f);
            }
            return text.find("ngx: started ahead of the first pictures") != std::string::npos;
        };
        long from = 0;
        if (FILE *f = _wfsopen(log_path.c_str(), L"rb", _SH_DENYNO)) {
            if (!std::fseek(f, 0, SEEK_END))
                from = std::ftell(f);
            std::fclose(f);
        }
        link.nvidia_early(true);
        check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug, g_nvidia_dir) && wait_ready(link, 15000), "ahead: helper Ready");
        link.nvidia_early(false);
        bool ahead = false;
        for (const double t0 = now_ms(); !(ahead = said(from)) && now_ms() - t0 < 30000;)
            Sleep(50);
        check(ahead, "ahead: NVIDIA's own start ran before any pictures");
        Trips trips(gpu, link);
        const double t0 = now_ms();
        check(trips.generation(640, 360, look::SrDlaa), "ahead: pictures acknowledged, DLSS made");
        long state = 0;
        unsigned result = 0;
        link.sr_status(state, result);
        printf("ahead: DLSS made in %.0f ms\n", now_ms() - t0);
        check(state == look::PartReady, "ahead: the helper made DLSS (DLAA)");
        gpu.wait(gpu.value);
        link.poll();
        link.stop();
        check(link.state() == LookLink::Off, "ahead: stopped");
    }

    // Frame generation (only with --nvidia): made before its pictures are acknowledged, then 12 frames through it with the
    // results still the exact copy; every evaluate taken, and the made frame written (it was made black).
    if (!g_nvidia_dir.empty()) {
        check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug, g_nvidia_dir) && wait_ready(link, 15000), "fg: helper Ready");
        Trips trips(gpu, link);
        const double t0 = now_ms();
        check(trips.generation(640, 360, 0, 0, 0, look::GenerationBetween) && trips.tex.between,
              "fg: pictures acknowledged (with the made frame's texture), frame generation made first");
        long state = 0;
        unsigned result = 0;
        link.between_status(state, result);
        printf("fg: made in %.0f ms, state %ld, result 0x%08X\n", now_ms() - t0, state, result);
        check(state == look::PartReady, "fg: the helper made frame generation");
        trips.between = 1;
        bool all = true;
        for (uint32_t f = 1; f <= 12 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all, "fg: 12 frames, each result the exact copy");
        link.between_status(state, result);
        printf("fg: after 12 frames state %ld, result 0x%08X\n", state, result);
        check(state == look::PartReady, "fg: every evaluate taken");
        double mean = 0;
        check(trips.read_between(mean) && mean > 1, "fg: the made frame written");
        printf("fg: the made frame's mean %.1f of 765 a pixel\n", mean);
        uint32_t skip[2]{9, 9};
        check(trips.read_skip(skip) && skip[1] == 0, "fg: the skip buffer says the last job's evaluate ran");
        printf("fg: skip buffer %u %u (NVIDIA's word, no evaluate)\n", skip[0], skip[1]);
        // 3x and 4x, as far as the card allows: a made frame's picture each, an evaluate each, every one written.
        const unsigned most = link.between_most();
        printf("fg: this card makes %u frames between two at most\n", most);
        check(most >= 1, "fg: the helper said how many frames between two this card makes");
        if (most >= 3) {
            check(trips.generation(640, 360, 0, 0, 0, look::GenerationBetween | 2u << look::GenerationBetweenShift) &&
                  trips.tex.between_count() == 3, "fg 4x: pictures for three made frames acknowledged");
            trips.between = 3;
            all = true;
            for (uint32_t f = 1; f <= 12 && all; ++f)
                all = trips.frame(f, look::ModeCopy);
            check(trips.drain() && all, "fg 4x: 12 frames, each result the exact copy");
            link.between_status(state, result);
            check(state == look::PartReady, "fg 4x: every evaluate taken");
            for (unsigned i = 0; i < 3; ++i) {
                check(trips.read_between(mean, i) && mean > 1, "fg 4x: each made frame written");
                printf("fg 4x: made frame %u's mean %.1f of 765 a pixel\n", i + 1, mean);
            }
            check(trips.read_skip(skip) && skip[1] == 0, "fg 4x: the skip buffer says every evaluate ran");
        }
        gpu.wait(gpu.value);
        link.poll();
        link.stop();
        check(link.state() == LookLink::Off, "fg: stopped");
    }
    // FSR (where AMD's DLLs are beside the helper): its Native AA made before its pictures are acknowledged, then 20 frames
    // through it with a frame without it in between (the exact copy); then Performance, rebuilt at twice the size.
    if (fsr_beside_helper()) {
        check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug, {}) && wait_ready(link, 15000), "fsr: helper Ready");
        Trips trips(gpu, link);
        trips.upscaler = look::UpscalerFsr;
        const double t0 = now_ms();
        check(trips.generation(640, 360, look::SrDlaa), "fsr: pictures acknowledged, FSR made first");
        long state = 0;
        unsigned result = 0;
        link.sr_status(state, result);
        printf("fsr: made in %.0f ms, state %ld, result %u\n", now_ms() - t0, state, result);
        check(state == look::PartReady, "fsr: the helper made FSR (Native AA)");
        bool all = true;
        for (uint32_t f = 1; f <= 20 && all; ++f) {
            trips.sr = f == 8 ? 0 : 1;   // one frame without it in between
            all = trips.frame(f, look::ModeCopy);
        }
        check(trips.drain() && all, "fsr: 20 frames through Native AA (the frame without it exact)");
        link.sr_status(state, result);
        check(state == look::PartReady, "fsr: still in use");
        printf("fsr: %zu pixel changes, the largest mean change %.1f of 765 a pixel\n", trips.ngx_changed, trips.ngx_mean_max);
        check(trips.ngx_changed > 0, "fsr: it wrote every frame, and the picture is still the input");
        check(trips.generation(320, 180, look::SrPerformance, 640, 360), "fsr performance: pictures acknowledged");
        link.sr_status(state, result);
        check(state == look::PartReady, "fsr performance: made");
        trips.ngx_mean_max = 0;
        all = true;
        for (uint32_t f = 31; f <= 42 && all; ++f) {
            trips.sr = f == 36 ? 0 : 1;   // one frame without it: the helper's copy is the whole picture enlarged, exactly
            all = trips.frame(f, look::ModeCopy);
        }
        check(trips.drain() && all, "fsr performance: 12 frames rebuilt at twice the size (the frame without it exact)");
        link.sr_status(state, result);
        check(state == look::PartReady, "fsr performance: still in use");
        printf("fsr performance: the largest mean change from the picture enlarged %.1f of 765 a pixel\n", trips.ngx_mean_max);
        gpu.wait(gpu.value);
        link.poll();
        link.stop();
        check(link.state() == LookLink::Off, "fsr: stopped");
    } else
        printf("fsr: not tested (AMD's DLLs are not beside the helper)\n");

    // AMD's frame generation (where its DLL is beside the helper too), run without AMD's swap chain: made before its
    // pictures are acknowledged, 12 frames through it with the results still the exact copy, every evaluate taken, the
    // made frame written (it was made black), the skip buffer's second word cleared, and one frame between two at most.
    if (fsr_beside_helper() && GetFileAttributesW((g_exe.substr(0, g_exe.find_last_of(L"\\/") + 1) +
                                                   L"amd_fidelityfx_framegeneration_dx12.dll").c_str()) != INVALID_FILE_ATTRIBUTES) {
        check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug, {}) && wait_ready(link, 15000), "fsr fg: helper Ready");
        Trips trips(gpu, link);
        const double t0 = now_ms();
        check(trips.generation(640, 360, 0, 0, 0, look::GenerationBetween | look::GenerationBetweenFsr) && trips.tex.between,
              "fsr fg: pictures acknowledged (with the made frame's texture), AMD's frame generation made first");
        long state = 0;
        unsigned result = 0;
        link.between_status(state, result);
        printf("fsr fg: made in %.0f ms, state %ld, result %u\n", now_ms() - t0, state, result);
        check(state == look::PartReady && link.between_most() == 1, "fsr fg: the helper made AMD's, one frame between two");
        trips.between = 1;
        bool all = true;
        for (uint32_t f = 1; f <= 12 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all, "fsr fg: 12 frames, each result the exact copy");
        link.between_status(state, result);
        printf("fsr fg: after 12 frames state %ld, result %u\n", state, result);
        check(state == look::PartReady, "fsr fg: every evaluate taken");
        double mean = 0;
        check(trips.read_between(mean) && mean > 1, "fsr fg: the made frame written");
        printf("fsr fg: the made frame's mean %.1f of 765 a pixel\n", mean);
        uint32_t skip[2]{9, 9};
        check(trips.read_skip(skip) && skip[0] == 0 && skip[1] == 0, "fsr fg: the skip buffer says the evaluate ran, and nothing withheld");
        gpu.wait(gpu.value);
        link.poll();
        link.stop();
        check(link.state() == LookLink::Off, "fsr fg: stopped");
    } else
        printf("fsr fg: not tested (AMD's frame generation DLL is not beside the helper)\n");

    // DLSS 5 (only with --nvidia, and only where NVIDIA's nvngx_dlssnr.dll is in that folder: it is in none of NVIDIA's SDKs,
    // so a developer adds it by hand): made before its pictures are acknowledged; 6 frames that do not ask for it are the
    // exact copy; 12 that do are changed pictures still the input's, every evaluate taken; pictures that do not ask let it go.
    if (!g_nvidia_dir.empty() && GetFileAttributesW((g_nvidia_dir + L"\\nvngx_dlssnr.dll").c_str()) != INVALID_FILE_ATTRIBUTES) {
        check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug, g_nvidia_dir) && wait_ready(link, 15000), "dlss5: helper Ready");
        Trips trips(gpu, link);
        const double t0 = now_ms();
        check(trips.generation(1280, 720, 0, 0, 0, look::GenerationNr), "dlss5: pictures acknowledged, DLSS 5 made first");
        long state = 0;
        unsigned result = 0;
        link.nr_status(state, result);
        printf("dlss5: made in %.0f ms, state %ld, result 0x%08X\n", now_ms() - t0, state, result);
        check(state == look::PartReady, "dlss5: the helper made DLSS 5");
        bool all = true;
        for (uint32_t f = 1; f <= 6 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all && trips.ngx_changed == 0, "dlss5: 6 frames that do not ask for it, each result the exact copy");
        trips.nr = 1;
        for (uint32_t f = 7; f <= 18 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all, "dlss5: 12 frames through it, each still the input's picture");
        printf("dlss5: %zu pixels changed over 12 frames, the largest mean change %.1f of 765\n", trips.ngx_changed, trips.ngx_mean_max);
        check(trips.ngx_changed > 0, "dlss5: it changed the picture");
        link.nr_status(state, result);
        check(state == look::PartReady, "dlss5: every evaluate taken");
        // Our own mix of its change. The compare view: the left half stays our picture, the right half changes.
        trips.nr_flags = 3, trips.ngx_changed = trips.ngx_left = 0;
        for (uint32_t f = 19; f <= 22 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all && trips.ngx_changed > 0 && trips.ngx_left == 0, "dlss5: the compare view keeps the left half ours");
        printf("dlss5: the compare view: %zu pixels changed over 4 frames, %zu of them in the left half\n", trips.ngx_changed, trips.ngx_left);
        // ... and with our own mixing off (what the renderer sends then: nothing held back, no lights kept): the same split.
        trips.nr_flags = 2, trips.nr_keep = 0.f, trips.nr_sky = trips.nr_effects = 1.f, trips.ngx_changed = trips.ngx_left = 0;
        for (uint32_t f = 79; f <= 82 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all && trips.ngx_changed > 0 && trips.ngx_left == 0, "dlss5: the compare view keeps the left half ours, our mixing off");
        trips.nr_keep = 0.5f, trips.nr_sky = trips.nr_effects = 0.5f;
        // No spot brighter or darker, and our colours: our picture (within a step of rounding).
        trips.nr_flags = 1, trips.nr_limit = 1.f, trips.nr_colours = 0.f, trips.ngx_changed = 0;
        for (uint32_t f = 23; f <= 26 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all && trips.ngx_changed == 0, "dlss5: with no change of brightness or colour allowed, our picture");
        // An amount past 100 %: NVIDIA's own still gets 100 % (every evaluate taken), and our mix lays its change on again,
        // on every pixel, with or without pictures that tell characters (this generation has no sun pass).
        trips.nr_limit = 1e6f, trips.nr_colours = 1.f, trips.ngx_changed = 0, trips.ngx_mean_max = 0;
        for (uint32_t f = 47; f <= 50 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all, "dlss5: 4 more frames at 100 %");
        const double mean_whole = trips.ngx_mean_max;
        trips.nr_amount = 2.f, trips.ngx_mean_max = 0;
        for (uint32_t f = 51; f <= 54 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        const bool drained = trips.drain();
        link.nr_status(state, result);
        printf("dlss5: the largest mean change at 100 %% %.1f of 765, at 200 %% %.1f\n", mean_whole, trips.ngx_mean_max);
        check(drained && all && state == look::PartReady && trips.ngx_mean_max > mean_whole * 1.5,
              "dlss5: 200 % lays its change on again without character marks too, every evaluate taken");
        // Our own mixing off, as the renderer sends it (nothing kept, every share whole, near-white lights not kept), and
        // NVIDIA's own skin mask off: every evaluate taken, the picture changed.
        trips.nr_amount = 1.f, trips.nr_keep = 0.f, trips.nr_sky = trips.nr_effects = 1.f, trips.nr_flags = 4, trips.ngx_changed = 0;
        for (uint32_t f = 63; f <= 66 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        {
            const bool drained_open = trips.drain();
            link.nr_status(state, result);
            check(drained_open && all && state == look::PartReady && trips.ngx_changed > 0,
                  "dlss5: our mixing off and NVIDIA's skin mask off: its own picture, every evaluate taken");
        }
        trips.nr_keep = 0.5f, trips.nr_sky = trips.nr_effects = 0.5f, trips.nr_flags = 1;
        trips.nr_amount = 1.f, trips.ngx_changed = 0;
        // The share each kind of pixel takes. A picture that is all sky (nothing wrote the depth) with the sky's share at 0:
        // our picture. The same for a picture all effects (the mask full) with the effects' share at 0.
        trips.nr_limit = 1e6f, trips.nr_colours = 1.f;
        const float far_depth = 1.f, near_depth = 0.f;
        const uint8_t full_mask = 255, empty_mask = 0;
        trips.fill(trips.tex.depth.Get(), DXGI_FORMAT_R32_FLOAT, &far_depth, 4);
        trips.nr_sky = 0.f;
        for (uint32_t f = 27; f <= 30 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all && trips.ngx_changed == 0, "dlss5: the sky's share at 0, a picture all sky stays ours");
        trips.nr_sky = 1.f;
        for (uint32_t f = 31; f <= 34 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all && trips.ngx_changed > 0, "dlss5: the sky's share whole, it changes");
        trips.fill(trips.tex.depth.Get(), DXGI_FORMAT_R32_FLOAT, &near_depth, 4);
        if (trips.tex.effects) {
            trips.fill(trips.tex.effects.Get(), DXGI_FORMAT_R8_UNORM, &full_mask, 1);
            trips.nr_effects = 0.f, trips.ngx_changed = 0;
            for (uint32_t f = 35; f <= 38 && all; ++f)
                all = trips.frame(f, look::ModeCopy);
            check(trips.drain() && all && trips.ngx_changed == 0, "dlss5: the effects' share at 0, a picture all effects stays ours");
            trips.fill(trips.tex.effects.Get(), DXGI_FORMAT_R8_UNORM, &empty_mask, 1);
            trips.nr_effects = 0.5f;
        }
        trips.nr_sky = 0.5f;
        // Its model at half the size each way: made at 640 x 360, its change laid on the full-size picture.
        trips.ngx_changed = 0, trips.ngx_mean_max = 0;
        check(trips.generation(1280, 720, 0, 0, 0, look::GenerationNr | 3u << look::GenerationNrSizeShift), "dlss5: pictures at half size acknowledged");
        link.nr_status(state, result);
        check(state == look::PartReady, "dlss5: made again at half size");
        for (uint32_t f = 39; f <= 46 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all && trips.ngx_changed > 0, "dlss5: 8 frames through it at half size, each changed and still the input's picture");
        printf("dlss5: at half size %zu pixels changed over 8 frames, the largest mean change %.1f of 765\n", trips.ngx_changed, trips.ngx_mean_max);
        link.nr_status(state, result);
        check(state == look::PartReady, "dlss5: every evaluate taken at half size");
        // Its first model (A), asked for with the pictures: made again, and it changes the picture.
        trips.ngx_changed = 0;
        check(trips.generation(1280, 720, 0, 0, 0, look::GenerationNr | 1u << look::GenerationNrModelShift), "dlss5: pictures for its first model acknowledged");
        link.nr_status(state, result);
        check(state == look::PartReady, "dlss5: made again with its first model");
        for (uint32_t f = 67; f <= 70 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all && trips.ngx_changed > 0, "dlss5: 4 frames through its first model, each changed");
        // Two passes, asked for with the pictures: two features made, the second run on the first one's picture.
        trips.ngx_changed = 0, trips.ngx_mean_max = 0;
        check(trips.generation(1280, 720, 0, 0, 0, look::GenerationNr | 1u << look::GenerationNrPassesShift), "dlss5: pictures for two passes acknowledged");
        link.nr_status(state, result);
        check(state == look::PartReady, "dlss5: made again with two passes");
        for (uint32_t f = 75; f <= 78 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        {
            const bool drained_two = trips.drain();
            link.nr_status(state, result);
            printf("dlss5: two passes: %zu pixels changed over 4 frames, the largest mean change %.1f of 765\n", trips.ngx_changed, trips.ngx_mean_max);
            check(drained_two && all && state == look::PartReady && trips.ngx_changed > 0, "dlss5: 4 frames through two passes, each changed, every evaluate taken");
        }
        // HDR: the light above white goes through it (the pattern's values to 4 times white).
        trips.wide = true, trips.ngx_changed = 0, trips.ngx_mean_max = 0;
        check(trips.generation(1280, 720, 0, 0, 0, look::GenerationNr), "dlss5: HDR pictures acknowledged");
        link.nr_status(state, result);
        check(state == look::PartReady, "dlss5: made again for HDR pictures");
        for (uint32_t f = 55; f <= 62 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all && trips.ngx_changed > 0, "dlss5: 8 HDR frames through it, each changed and still the input's picture");
        printf("dlss5: HDR: %zu pixels changed over 8 frames, the largest mean change %.1f of 765; %zu of %zu above white still above it\n",
               trips.ngx_changed, trips.ngx_mean_max, trips.bright_out, trips.bright_in);
        check(trips.bright_in > 0 && trips.bright_out * 100 >= trips.bright_in * 99, "dlss5: HDR: the light above white kept above it");
        // ... and with our own mixing off (nothing kept back, near-white lights not kept): changed, and still above it.
        trips.nr_keep = 0.f, trips.nr_sky = trips.nr_effects = 1.f, trips.nr_flags = 0, trips.ngx_changed = 0, trips.bright_in = trips.bright_out = 0;
        for (uint32_t f = 71; f <= 74 && all; ++f)
            all = trips.frame(f, look::ModeCopy);
        check(trips.drain() && all && trips.ngx_changed > 0 && trips.bright_in > 0 && trips.bright_out * 100 >= trips.bright_in * 99,
              "dlss5: HDR with our mixing off: changed, the light above white kept above it");
        printf("dlss5: HDR, our mixing off: %zu of %zu above white still above it\n", trips.bright_out, trips.bright_in);
        trips.nr_keep = 0.5f, trips.nr_sky = trips.nr_effects = 0.5f, trips.nr_flags = 1;
        trips.wide = false;
        trips.nr = 0;
        check(trips.generation(1280, 720), "dlss5: pictures that do not ask for it acknowledged");
        link.nr_status(state, result);
        check(state == look::PartOff, "dlss5: let go with pictures that do not ask for it");
        gpu.wait(gpu.value);
        link.poll();
        link.stop();
        check(link.state() == LookLink::Off, "dlss5: stopped");
    } else if (!g_nvidia_dir.empty())
        printf("dlss5: left out (no nvngx_dlssnr.dll in the NVIDIA folder)\n");
    // A folder without NVIDIA's DLL (only with --nvidia, the run that has DLSS): DLSS fails, the frames get the exact copy,
    // and a second try (a new generation, as the renderer publishes when it is asked for again) fails the same way
    // without harm.
    if (!g_nvidia_dir.empty()) {
        wchar_t temp[MAX_PATH];
        GetTempPathW(MAX_PATH, temp);
        check(link.start(gpu.dev.Get(), gpu.fence.Get(), g_exe, g_debug, temp) && wait_ready(link, 15000), "no DLL: helper Ready");
        Trips none(gpu, link);
        none.ngx_expected = false;
        none.sr = 1;
        for (int attempt = 1; attempt <= 2; ++attempt) {
            check(none.generation(320, 180, look::SrDlaa), attempt == 1 ? "no DLL: pictures acknowledged" : "no DLL: a second try acknowledged");
            long sr_state = 0;
            unsigned sr_result = 0;
            link.sr_status(sr_state, sr_result);
            printf("no DLL, try %d: DLSS state %ld, result 0x%08X\n", attempt, sr_state, sr_result);
            check(sr_state == look::PartFailed, "no DLL: DLSS failed");
            bool all = true;
            for (uint32_t f = 1; f <= 6 && all; ++f)
                all = none.frame(f, look::ModeCopy);
            check(none.drain() && all, "no DLL: the frames are the exact copy");
        }
        // ... and DLSS 5 the same way: asked for where NVIDIA's file is not, it fails and its frames are the exact copy.
        none.sr = 0, none.nr = 1;
        check(none.generation(320, 180, 0, 0, 0, look::GenerationNr), "no DLL: DLSS 5's pictures acknowledged");
        long nr_state = 0;
        unsigned nr_result = 0;
        link.nr_status(nr_state, nr_result);
        printf("no DLL: DLSS 5 state %ld, result 0x%08X\n", nr_state, nr_result);
        check(nr_state == look::PartFailed, "no DLL: DLSS 5 failed");
        bool plain = true;
        for (uint32_t f = 1; f <= 6 && plain; ++f)
            plain = none.frame(f, look::ModeCopy);
        check(none.drain() && plain, "no DLL: DLSS 5's frames are the exact copy");
        gpu.wait(gpu.value);
        link.poll();
        link.stop();
        check(link.state() == LookLink::Off, "no DLL: stopped");
    }

    // 12 to 26. The ray-traced sun (below the owner test's number for history's sake: it runs first).
    sun_test(gpu);

    // 27. The whole look.
    whole_look_test(gpu);

    // 11. The owner ending without a goodbye ends its helper, even a frozen one.
    owner_test(argv[0]);
    return finish(gpu);
}
