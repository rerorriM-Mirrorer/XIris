// This frame's bodies to the look helper (sun_body_pool.hpp).
#include "sun_body_pool.hpp"
#include "look_link.hpp"
#include "owned_actor_renderer.hpp"
#include "rt_pack.hpp"
#include "../rtworker/mirror.hpp"
#include <algorithm>
#include <cstring>

namespace xi12 {
void log(const char *fmt, ...);
}

namespace xi12::native {
static_assert(kSunBodyCap <= look::max_bodies, "a slot holds every body that casts");
namespace {
uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 1099511628211ull; }
D3D12_RESOURCE_BARRIER transition(ID3D12Resource *res, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    return b;
}
}

SunBodyPool::~SunBodyPool() {
    if (handle_)
        CloseHandle(handle_);
}

void SunBodyPool::drop_pool(Renderer &r) {
    ledger_.forget();
    if (pool_)
        r.release_later(pool_.Detach());
    if (mirror_)
        r.release_later(mirror_.Detach());
    rows_.clear();
    if (handle_)
        CloseHandle(handle_);
    handle_ = nullptr;
    serial_ = 0;
}

void SunBodyPool::release(Renderer &r) {
    drop_pool(r);
    link_ = 0;
    failed_ = false;
}

// A new link's pool (the old one goes once the GPU is past it): a shared buffer the helper opens by its name. Under Wine
// our own buffer, and the helper opens its mirror (mirror.hpp), into which each frame's written rows are copied.
bool SunBodyPool::make(Renderer &r, LookLink &link) {
    release(r);
    link_ = link.serial();
    static uint64_t counter = 0;   // process-wide, so a new pool never takes an old one's name
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = kSunBodyPoolBytes;
    d.Height = 1;
    d.DepthOrArraySize = d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    const bool mirrored = link.cpu_fences();
    HRESULT hr = r.dev->CreateCommittedResource(&heap, mirrored ? D3D12_HEAP_FLAG_NONE : D3D12_HEAP_FLAG_SHARED, &d,
                                                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&pool_));
    uint32_t width = 0, height = 0;
    mirror::size(kSunBodyPoolBytes, width, height);
    if (SUCCEEDED(hr) && mirrored)
        hr = mirror::make(r.dev, width, height, D3D12_RESOURCE_STATE_COMMON, IID_PPV_ARGS(&mirror_));
    wchar_t name[128];
    look::object_name(name, link.mapping(), L"bodies", ++counter);
    if (SUCCEEDED(hr))
        hr = r.dev->CreateSharedHandle(mirrored ? mirror_.Get() : pool_.Get(), nullptr, GENERIC_ALL, name, &handle_);
    rows_.assign(mirrored ? height : 0, false);
    if (FAILED(hr)) {
        if (pool_)
            r.release_later(pool_.Detach());
        if (mirror_)
            r.release_later(mirror_.Detach());
        failed_ = true;   // for this link: no bodies cast, and no retry every frame
        log("native: sun: characters cannot cast: the bodies' pool could not be made (0x%08X)", unsigned(hr));
        return false;
    }
    serial_ = counter;
    ledger_.reset(kSunBodyPoolBytes, kSunBodyBlockBytes);
    log("native: sun: characters cast through a %u MB pool (serial %llu)", kSunBodyPoolBytes >> 20, static_cast<unsigned long long>(serial_));
    return true;
}

// A body's colour as rays see it (path tracing): its parts' textures' average colours, each by the triangles drawn
// with it; the grey rays saw before (45 %) where none can be read (texture_colour, as rt_assets.cpp's surfaces).
uint32_t SunBodyPool::colour(const SunBodySource &b) {
    constexpr uint32_t grey = 0x737373;
    double sum[3]{}, weight = 0;
    for (const ActorPartDraw &draw : *b.parts)
        for (const ActorPass &pass : draw.passes) {
            if (!pass.texture || !pass.count || pass.texture->GetType() != D3DRTYPE_TEXTURE)
                continue;
            const uint32_t c = texture_colour(static_cast<Texture8 *>(pass.texture)->img, false, grey);
            sum[0] += double(pass.count) * (c >> 16 & 255), sum[1] += double(pass.count) * (c >> 8 & 255), sum[2] += double(pass.count) * (c & 255);
            weight += pass.count;
        }
    if (!(weight > 0))
        return grey;
    return uint32_t(sum[0] / weight + .5) << 16 | uint32_t(sum[1] / weight + .5) << 8 | uint32_t(sum[2] / weight + .5);
}

// A body's parts as the main view drew them, into parts_ (the game's index lists from their CPU copies, each mirror's
// place among its positions, the passes that drew), and what its triangle list is made from: 0 when they cannot be read
// here (a list without a CPU copy, a mirror's streams not where they should be).
uint64_t SunBodyPool::describe(const SunBodySource &b) {
    const auto &draws = *b.parts;
    const auto &assets = b.assets->parts;
    uint64_t topology = mix(14695981039346656037ull, uint64_t(uintptr_t(b.assets.get())));
    parts_.clear();
    passes_.clear();
    pass_start_.clear();
    if (draws.size() != assets.size())
        return 0;
    for (size_t p = 0; p < draws.size(); ++p) {
        const ActorPartDraw &draw = draws[p];
        SunBodyPart part;
        pass_start_.push_back(uint32_t(passes_.size()));
        for (const ActorPass &pass : draw.passes)
            if (pass.type == D3DPT_TRIANGLELIST || pass.type == D3DPT_TRIANGLESTRIP) {
                passes_.push_back({pass.first, pass.count, pass.type == D3DPT_TRIANGLESTRIP, pass.mirror});
                topology = mix(mix(mix(topology, pass.first), pass.count), uint64_t(pass.type) << 8 | pass.mirror);
            }
        part.pass_count = uint32_t(passes_.size()) - pass_start_.back();
        const IndexBuffer8 *ib = draw.indices;
        if (!part.pass_count) {
            parts_.push_back(part);
            continue;
        }
        if (!ib || !ib->buf.size || ib->buf.shadow.size() < ib->buf.size)
            return 0;
        part.wide = ib->format == D3DFMT_INDEX32;
        part.indices = ib->buf.shadow.data();
        part.index_count = ib->buf.size / (part.wide ? 4 : 2);
        part.vertices = assets[p].vertices;
        part.mirrors = assets[p].mirrors < 2 ? assets[p].mirrors : 2;
        for (uint32_t m = 0; m < part.mirrors; ++m) {
            const D3D12_GPU_VIRTUAL_ADDRESS at = draw.streams[m][0].BufferLocation;
            const uint64_t offset = at - b.base;
            if (at < b.base || offset % 12 || offset + uint64_t(part.vertices) * 12 > b.bytes)
                return 0;
            part.base[m] = uint32_t(offset / 12);
        }
        topology = mix(mix(mix(topology, uint64_t(uintptr_t(ib))), ib->buf.content_version), part.base[0] | uint64_t(part.base[1]) << 32);
        parts_.push_back(part);
    }
    for (size_t p = 0; p < parts_.size(); ++p)
        parts_[p].passes = passes_.data() + pass_start_[p];
    return topology ? topology : 1;
}

// The ledger's sink: lists made and uploaded, positions copies gathered, the slot's table written.
struct SunBodyPool::Sink {
    SunBodyPool &pool;
    Renderer &r;
    look::Slot &slot;
    uint32_t make(uint32_t i) {
        if (!pool.describe(pool.sources_[i]))
            return 0;
        pool.stats_.list_triangles += sun_body_triangles(pool.parts_.data(), pool.parts_.size(), pool.list_).triangles;
        return uint32_t(pool.list_.size());
    }
    // The list through the upload ring and into its block at once, with its own barriers: an upload that has to submit
    // the open list never leaves a copy behind it reading ring memory handed out again.
    bool place(uint32_t, uint32_t at) {
        const uint32_t bytes = uint32_t(pool.list_.size() * 4);
        const UploadAlloc up = r.upload(bytes, 16);
        if (!up.cpu)
            return false;
        std::memcpy(up.cpu, pool.list_.data(), bytes);
        r.ensure_open();
        D3D12_RESOURCE_BARRIER b = transition(pool.pool_.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        r.list->ResourceBarrier(1, &b);
        r.list->CopyBufferRegion(pool.pool_.Get(), at, up.res, up.offset, bytes);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        r.list->ResourceBarrier(1, &b);
        mirror::mark(pool.rows_, mirror::row_texels * 4, at, bytes);
        return true;
    }
    void copy(uint32_t i, uint32_t at) {
        const SunBodySource &b = pool.sources_[i];
        mirror::mark(pool.rows_, mirror::row_texels * 4, at, b.bytes);
        pool.copies_.push_back({b.buffer, b.offset, at, b.bytes, b.state});
    }
    void cast(uint32_t i, uint32_t positions, uint32_t indices, uint32_t index_count) {
        const SunBodySource &b = pool.sources_[i];
        pool.cast_.push_back({b.actor, b.position});
        slot.body[slot.bodies++] = {uint32_t(b.key), positions, b.bytes / 12, indices, index_count,
                                    (sun_body_fade(b.alpha) & 255) | pool.colour(b) << 8};
    }
};

void SunBodyPool::frame(Renderer &r, LookLink &link, OwnedActorRenderer &actors, const SceneRegistry &scene,
                        const DirectX::XMFLOAT3 &eye, look::Slot &slot) {
    static const double tick_ms = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1000.0 / double(f.QuadPart); }();
    LARGE_INTEGER started, ended;
    QueryPerformanceCounter(&started);
    ++stats_.frames;
    slot.bodies_pool = 0;
    slot.bodies = 0;
    cast_.clear();
    if (link.serial() != link_)
        make(r, link);
    if (!failed_ && pool_ && link.bodies_refused(serial_)) {   // the helper could not open it: no work for this link
        log("native: sun: characters cannot cast: the look helper could not open the bodies' pool (serial %llu)",
            static_cast<unsigned long long>(serial_));
        drop_pool(r);
        failed_ = true;
    }
    if (!failed_ && pool_) {
        unsigned reposed = 0;
        stats_.stale += actors.sun_casters(scene, sources_, reposed);
        stats_.reposed += reposed;
        ins_.resize(sources_.size());
        for (size_t i = 0; i < sources_.size(); ++i) {
            const SunBodySource &b = sources_[i];
            SunBodyIn &in = ins_[i];
            const float dx = b.position.x - eye.x, dy = b.position.y - eye.y, dz = b.position.z - eye.z;
            in.key = b.key, in.generation = b.generation, in.distance = dx * dx + dy * dy + dz * dz, in.bytes = b.bytes;
            in.topology = describe(b);
            in.deformation = b.deformation;
            in.assets = b.assets;
        }
        slot.bodies_pool = serial_;
        copies_.clear();
        Sink sink{*this, r, slot};
        ledger_.frame(r.frame + 1, ins_, sink);   // (frame numbers from 1: a new record holds 0)
        // The positions copies, on the open list (after any submission the uploads made): the pool and each skin output
        // ready for them, and back.
        if (!copies_.empty()) {
            r.ensure_open();
            barriers_.clear();
            barriers_.push_back(transition(pool_.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST));
            for (const Copy &c : copies_)
                if (c.state && *c.state != D3D12_RESOURCE_STATE_COPY_SOURCE)
                    barriers_.push_back(transition(c.from, *c.state, D3D12_RESOURCE_STATE_COPY_SOURCE));
            r.list->ResourceBarrier(UINT(barriers_.size()), barriers_.data());
            for (const Copy &c : copies_)
                r.list->CopyBufferRegion(pool_.Get(), c.to, c.from, c.offset, c.bytes);
            for (D3D12_RESOURCE_BARRIER &b : barriers_)   // the pool back to common, as the helper takes it
                std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
            r.list->ResourceBarrier(UINT(barriers_.size()), barriers_.data());
        }
        if (mirror_) {   // under Wine: this frame's written rows into the mirror, before the hand-off's inputs too
            r.ensure_open();
            D3D12_RESOURCE_BARRIER b = transition(mirror_.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            r.list->ResourceBarrier(1, &b);
            mirror::copy_rows(r.list, mirror_.Get(), pool_.Get(), rows_, true);
            std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
            r.list->ResourceBarrier(1, &b);
        }
        sources_.clear();   // nothing of this frame's bodies kept past the cut
        ins_.clear();
    }
    QueryPerformanceCounter(&ended);
    const double ms = double(ended.QuadPart - started.QuadPart) * tick_ms;
    stats_.ms += ms;
    stats_.most_ms = ms > stats_.most_ms ? ms : stats_.most_ms;
}
}
