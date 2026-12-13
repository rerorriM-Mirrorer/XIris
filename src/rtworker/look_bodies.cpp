// The bodies that cast in a hand-off's picture (look_bodies.hpp).
#include "look_bodies.hpp"
#include "look_open.hpp"
#include "mirror.hpp"
#include <algorithm>
#include <cstring>

namespace xi12::look {
namespace {
constexpr UINT64 kAlign = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;
UINT64 aligned(UINT64 size) { return (size + kAlign - 1) & ~(kAlign - 1); }
static_assert(max_bodies == 128, "look_bounce.hlsl's truth_body reads a body's colour 128 entries after its fade");
constexpr UINT64 kFadeBytes = 2 * max_bodies * sizeof(uint32_t);   // a job slot's fades, then its bodies' colours (look_bounce.hlsl)
constexpr unsigned kLogJobs = 600;
}

HRESULT LookBodies::buffer(UINT64 size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource> &out) {
    const D3D12_HEAP_PROPERTIES heap{type};
    D3D12_RESOURCE_DESC r{};
    r.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    r.Width = size;
    r.Height = 1;
    r.DepthOrArraySize = r.MipLevels = 1;
    r.SampleDesc.Count = 1;
    r.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    r.Flags = type == D3D12_HEAP_TYPE_DEFAULT ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    return dev_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &r, state, nullptr, IID_PPV_ARGS(&out));
}

HRESULT LookBodies::open(ID3D12Device *device, ID3D12Fence *fence, const uint64_t *fence_value, Control *control) {
    close();
    HRESULT hr = device->QueryInterface(IID_PPV_ARGS(&dev_));
    fence_ = fence;
    fence_value_ = fence_value;
    c_ = control;
    // The top structure: one instance, the same size every job.
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS top{};
    top.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    top.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    top.NumDescs = 1;
    top.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO sizes{};
    if (SUCCEEDED(hr)) {
        dev_->GetRaytracingAccelerationStructurePrebuildInfo(&top, &sizes);
        if (!sizes.ResultDataMaxSizeInBytes)
            hr = E_INVALIDARG;
    }
    tlas_each_ = aligned(sizes.ResultDataMaxSizeInBytes);
    tlas_scratch_each_ = aligned(sizes.ScratchDataSizeInBytes ? sizes.ScratchDataSizeInBytes : 1);
    if (SUCCEEDED(hr))
        hr = buffer(kRing * kFadeBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, fades_);
    if (SUCCEEDED(hr))
        hr = fades_->Map(0, nullptr, reinterpret_cast<void **>(&fade_values_));
    if (SUCCEEDED(hr))
        hr = buffer(kRing * sizeof(D3D12_RAYTRACING_INSTANCE_DESC), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, instances_);
    if (SUCCEEDED(hr))
        hr = instances_->Map(0, nullptr, reinterpret_cast<void **>(&instance_values_));
    if (SUCCEEDED(hr))
        hr = buffer(kRing * tlas_each_, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, tlas_);
    if (SUCCEEDED(hr))
        hr = buffer(kRing * tlas_scratch_each_, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, tlas_scratch_);   // promoted on use
    if (SUCCEEDED(hr)) {
        D3D12_QUERY_HEAP_DESC qd{};
        qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        qd.Count = 2 * kRing;
        hr = dev_->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries_));
    }
    if (SUCCEEDED(hr))
        hr = buffer(2 * kRing * sizeof(uint64_t), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, readback_);
    if (SUCCEEDED(hr))
        hr = readback_->Map(0, nullptr, reinterpret_cast<void **>(const_cast<uint64_t **>(&ticks_)));
    if (FAILED(hr)) {
        close();
        return hr;
    }
    std::memset(fade_values_, 0, size_t(kRing * kFadeBytes));
    std::memset(instance_values_, 0, kRing * sizeof(D3D12_RAYTRACING_INSTANCE_DESC));
    geometry_.reserve(max_bodies);
    return S_OK;
}

void LookBodies::retire_later(ComPtr<ID3D12Resource> object) {
    if (object)   // not used by the job being recorded: only by those already submitted
        retired_.push_back({*fence_value_, std::move(object)});
}

void LookBodies::retire(uint64_t completed) {
    retired_.erase(std::remove_if(retired_.begin(), retired_.end(), [&](const Retired &r) { return r.value <= completed; }),
                   retired_.end());
}

// At least `need` bytes: the arena kept, or one twice as large (or as large as needed) made and the old one retired.
HRESULT LookBodies::grow(ComPtr<ID3D12Resource> &arena, UINT64 &size, UINT64 need, D3D12_RESOURCE_STATES state) {
    if (arena && size >= need)
        return S_OK;
    const UINT64 bigger = std::max(aligned(need), 2 * size);
    ComPtr<ID3D12Resource> made;
    const HRESULT hr = buffer(bigger, D3D12_HEAP_TYPE_DEFAULT, state, made);
    if (FAILED(hr))
        return hr;
    retire_later(std::move(arena));
    arena = std::move(made);
    size = bigger;
    return S_OK;
}

D3D12_GPU_VIRTUAL_ADDRESS LookBodies::fades(unsigned r) const {
    return fades_ ? fades_->GetGPUVirtualAddress() + (r % kRing) * kFadeBytes : 0;
}

D3D12_GPU_VIRTUAL_ADDRESS LookBodies::build(ID3D12GraphicsCommandList4 *list, const Slot &slot, unsigned r, const wchar_t *mapping,
                                            FILE *log) {
    if (!dev_ || r >= kRing)
        return 0;
    std::memset(numbers_, 255, sizeof numbers_);
    const D3D12_GPU_VIRTUAL_ADDRESS top = record(list, slot, r, mapping, log);
    if (slot.bodies_pool && ++jobs_ % kLogJobs == 0 && log) {   // (only jobs whose hand-off names a pool: the switch on)
        // The builds timed so far (their times come in once each job has run), since the last line.
        const uint64_t builds = read64(c_->body_builds), ticks = read64(c_->body_build_ticks), rays = read64(c_->sun_body_rays);
        const double frequency = double(read64(c_->gpu_frequency)), max_ms = frequency > 0 ? double(read64(c_->body_build_ticks_max)) * 1000.0 / frequency : 0;
        const uint64_t timed = builds - logged_builds_;
        const double ms = timed && frequency > 0 ? double(ticks - logged_ticks_) * 1000.0 / frequency / double(timed) : 0;
        fprintf(log, "sun: bodies: %llu jobs with the sun and a pool so far; the last %u: %llu with bodies, %.1f bodies and %.0f triangles a "
                     "build on average, %.3f ms of GPU time a build (the bottom and top structures; %.3f ms the longest so far), "
                     "%llu bodies' rays, %llu bodies left out (outside the pool or no triangles); pool %llu\n",
                static_cast<unsigned long long>(jobs_), kLogJobs, static_cast<unsigned long long>(recorded_),
                recorded_ ? double(recorded_bodies_) / double(recorded_) : 0.0,
                recorded_ ? double(recorded_triangles_) / double(recorded_) : 0.0, ms, max_ms,
                static_cast<unsigned long long>(rays - logged_rays_), static_cast<unsigned long long>(refused_),
                static_cast<unsigned long long>(serial_));
        fflush(log);
        logged_builds_ = builds, logged_ticks_ = ticks, logged_rays_ = rays;
        recorded_ = recorded_bodies_ = recorded_triangles_ = refused_ = 0;
    }
    return top;
}

D3D12_GPU_VIRTUAL_ADDRESS LookBodies::record(ID3D12GraphicsCommandList4 *list, const Slot &slot, unsigned r, const wchar_t *mapping,
                                             FILE *log) {
    const uint32_t count = slot.bodies < max_bodies ? slot.bodies : max_bodies;
    if (!slot.bodies_pool || !count)
        return 0;
    if (slot.bodies_pool != serial_) {   // a new pool (a new link's, or the first): opened once, or never again if it fails
        if (slot.bodies_pool == failed_serial_)
            return 0;
        wchar_t name[128];
        object_name(name, mapping, L"bodies", slot.bodies_pool);
        ComPtr<ID3D12Resource> opened, own;
        HRESULT hr = open_shared_name(dev_.Get(), name, IID_PPV_ARGS(&opened));
        const bool mirrored = SUCCEEDED(hr) && opened->GetDesc().Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D;   // (Wine)
        if (mirrored)
            hr = buffer(mirror::bytes(opened.Get()), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, own);
        else if (SUCCEEDED(hr) && opened->GetDesc().Dimension != D3D12_RESOURCE_DIMENSION_BUFFER)
            hr = E_INVALIDARG;
        if (FAILED(hr)) {   // the pool open so far stays (its serial may still come); the renderer is told
            failed_serial_ = slot.bodies_pool;
            write64(c_->bodies_refused, slot.bodies_pool);
            if (log)
                fprintf(log, "sun: bodies: pool %llu could not be opened (0x%08X); its bodies cast nothing\n",
                        static_cast<unsigned long long>(slot.bodies_pool), unsigned(hr)), fflush(log);
            return 0;
        }
        retire_later(std::move(pool_));
        retire_later(std::move(mirror_));
        pool_ = mirrored ? std::move(own) : std::move(opened);
        mirror_ = mirrored ? std::move(opened) : nullptr;
        serial_ = slot.bodies_pool;
        pool_size_ = pool_->GetDesc().Width;
        if (log)
            fprintf(log, "sun: bodies: pool %llu open (%.1f MB)\n", static_cast<unsigned long long>(serial_), double(pool_size_) / 1048576.0),
                fflush(log);
    }
    if (mirror_)   // this job's bodies' rows from the mirror, ahead of the build
        mirror::copy_bodies(list, mirror_.Get(), pool_.Get(), slot);
    // One geometry per body that casts: solid, or a candidate the pass keeps by its fade; each inside the pool.
    geometry_.clear();
    const D3D12_GPU_VIRTUAL_ADDRESS base = pool_->GetGPUVirtualAddress();
    uint32_t *fades = fade_values_ + size_t(r) * 2 * max_bodies;
    uint64_t triangles = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const Body &b = slot.body[i];
        const uint32_t fade = b.fade & 255;   // (its colour sits above)
        if (!fade)
            continue;   // casts nothing
        if (!b.vertices || !b.index_count || b.index_count % 3 || b.positions % 4 || b.indices % 4 ||
            UINT64(b.positions) + UINT64(b.vertices) * 12 > pool_size_ || UINT64(b.indices) + UINT64(b.index_count) * 4 > pool_size_) {
            ++refused_;
            continue;
        }
        D3D12_RAYTRACING_GEOMETRY_DESC g{};
        g.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        g.Flags = fade >= 255 ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
        g.Triangles.VertexBuffer = {base + b.positions, 12};
        g.Triangles.VertexCount = b.vertices;
        g.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        g.Triangles.IndexBuffer = base + b.indices;
        g.Triangles.IndexCount = b.index_count;
        g.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
        numbers_[i] = uint8_t(geometry_.size());
        fades[geometry_.size()] = fade;
        fades[max_bodies + geometry_.size()] = b.fade >> 8;
        geometry_.push_back(g);
        triangles += b.index_count / 3;
    }
    if (geometry_.empty())
        return 0;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bottom{};
    bottom.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    bottom.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    bottom.Inputs.NumDescs = UINT(geometry_.size());
    bottom.Inputs.pGeometryDescs = geometry_.data();
    bottom.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO sizes{};
    dev_->GetRaytracingAccelerationStructurePrebuildInfo(&bottom.Inputs, &sizes);
    if (!sizes.ResultDataMaxSizeInBytes ||
        FAILED(grow(blas_, blas_size_, sizes.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE)) ||
        FAILED(grow(scratch_, scratch_size_, sizes.ScratchDataSizeInBytes ? sizes.ScratchDataSizeInBytes : 1, D3D12_RESOURCE_STATE_COMMON)))
        return 0;   // short of memory: nothing casts this time, the next job tries again
    // Every earlier job's work on the arenas (its build, its traces) first, and only that (the job's other work, the
    // light meters, goes on beside the build); the pool readable for the build.
    D3D12_RESOURCE_BARRIER b[5]{};
    ID3D12Resource *arenas[4] = {blas_.Get(), scratch_.Get(), tlas_.Get(), tlas_scratch_.Get()};
    for (unsigned i = 0; i < 4; ++i) {
        b[i].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        b[i].UAV.pResource = arenas[i];
    }
    b[4].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b[4].Transition = {pool_.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    list->ResourceBarrier(5, b);
    list->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * r);
    bottom.DestAccelerationStructureData = blas_->GetGPUVirtualAddress();
    bottom.ScratchAccelerationStructureData = scratch_->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&bottom, 0, nullptr);
    D3D12_RESOURCE_BARRIER u{};
    u.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    u.UAV.pResource = blas_.Get();
    list->ResourceBarrier(1, &u);
    // The top structure: the bodies where they are (their positions are the world's), seen from both sides.
    D3D12_RAYTRACING_INSTANCE_DESC &instance = instance_values_[r];
    instance = {};
    instance.Transform[0][0] = instance.Transform[1][1] = instance.Transform[2][2] = 1;
    instance.InstanceMask = 0xFF;
    instance.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE;
    instance.AccelerationStructure = blas_->GetGPUVirtualAddress();
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC over{};
    over.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    over.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    over.Inputs.NumDescs = 1;
    over.Inputs.InstanceDescs = instances_->GetGPUVirtualAddress() + r * sizeof(D3D12_RAYTRACING_INSTANCE_DESC);
    over.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    const D3D12_GPU_VIRTUAL_ADDRESS address = tlas_->GetGPUVirtualAddress() + r * tlas_each_;
    over.DestAccelerationStructureData = address;
    over.ScratchAccelerationStructureData = tlas_scratch_->GetGPUVirtualAddress() + r * tlas_scratch_each_;
    list->BuildRaytracingAccelerationStructure(&over, 0, nullptr);
    u.UAV.pResource = tlas_.Get();
    list->ResourceBarrier(1, &u);
    list->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * r + 1);
    list->ResolveQueryData(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * r, 2, readback_.Get(), 2 * r * sizeof(uint64_t));
    std::swap(b[4].Transition.StateBefore, b[4].Transition.StateAfter);   // the pool back for the renderer's next copies
    list->ResourceBarrier(1, &b[4]);
    timed_[r] = true;
    InterlockedExchange(&c_->body_count, LONG(geometry_.size()));
    InterlockedExchange(&c_->body_triangles, LONG(triangles));
    ++recorded_;
    recorded_bodies_ += geometry_.size();
    recorded_triangles_ += triangles;
    return address;
}

void LookBodies::collect(unsigned r) {
    if (r >= kRing || !timed_[r])
        return;
    timed_[r] = false;
    const uint64_t begin = ticks_[2 * r], end = ticks_[2 * r + 1];
    if (end < begin)
        return;
    const uint64_t ticks = end - begin;
    InterlockedAdd64(&c_->body_build_ticks, LONG64(ticks));
    if (ticks > read64(c_->body_build_ticks_max))
        write64(c_->body_build_ticks_max, ticks);
    InterlockedIncrement64(&c_->body_builds);   // last: a reader that sees the build sees its time
}

void LookBodies::close() {
    // The helper waits for its queue before it closes this (look_role.cpp), so nothing here is still in use.
    retired_.clear();
    pool_.Reset();
    mirror_.Reset();
    serial_ = failed_serial_ = 0;
    pool_size_ = 0;
    blas_.Reset();
    scratch_.Reset();
    blas_size_ = scratch_size_ = 0;
    fade_values_ = nullptr;
    instance_values_ = nullptr;
    ticks_ = nullptr;
    fades_.Reset();
    instances_.Reset();
    tlas_.Reset();
    tlas_scratch_.Reset();
    queries_.Reset();
    readback_.Reset();
    for (bool &t : timed_)
        t = false;
    dev_.Reset();
}
}
