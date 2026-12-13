// Our scenery as the sun's rays see it (look_scene.hpp).
#include "look_scene.hpp"
#include "look_open.hpp"
#include "mirror.hpp"
#include "look_protocol.hpp"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace xi12::look {
namespace {
constexpr uint32_t kViews = 1u << 18;   // the heap's: room for tens of thousands of alpha-tested shapes
// Triangles (times poses) built per pass after its first shape: a zone's arrival spread over frames, so the builds
// queued ahead of a hand-off's trace stay small.
constexpr uint64_t kBuildBudget = 1u << 18;
constexpr uint64_t kRetry = 120;   // renderer frames before a shape built short of memory is tried again
// Renderer frames a shape (or one waiting for memory) is kept with no placement naming it; the renderer lets go of its
// copies on the same rule.
constexpr uint64_t kUnused = 1800;
constexpr UINT64 kAlign = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;
UINT64 aligned(UINT64 size) { return (size + kAlign - 1) & ~(kAlign - 1); }
}

bool LookScene::fail(const char *what, HRESULT hr) {
    why_ = what;
    result_ = unsigned(hr);
    return false;
}

HRESULT LookScene::failed(HRESULT hr, const char *format, ...) {
    if (++failures_said_ > kSaid)
        return hr;
    char text[256];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    char line[320];
    snprintf(line, sizeof line, "%s (0x%08X)%s", text, unsigned(hr),
             failures_said_ == kSaid ? "; later failures are only counted" : "");
    failures_.emplace_back(line);
    return hr;
}

bool LookScene::open(const wchar_t *mapping, ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence,
                     uint64_t *fence_value) {
    close();
    wchar_t name[128];
    object_name(name, mapping, L"scene");
    mapping_ = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
    if (!mapping_)
        return fail("no scene ring", HRESULT_FROM_WIN32(GetLastError()));
    c_ = static_cast<rt::Control *>(MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(rt::Control)));
    if (!c_)
        return fail("the scene ring could not be mapped", HRESULT_FROM_WIN32(GetLastError()));
    if (c_->magic_value != rt::magic || c_->version_value != rt::version)
        return fail("the scene ring is another version", E_INVALIDARG);
    HRESULT hr = device->QueryInterface(IID_PPV_ARGS(&dev_));
    if (FAILED(hr))
        return fail("no ID3D12Device5", hr);
    // Without ray tracing tier 1.1 the shapes and placements are kept for the shadow maps alone.
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5{};
    rays_ = SUCCEEDED(dev_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof o5)) &&
            o5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1;
    wchar_t no_rays[4];   // XI12_NO_RAYS=1 at our start: as a card without it, to try that path on one with it
    if (GetEnvironmentVariableW(L"XI12_NO_RAYS", no_rays, 4) == 1 && no_rays[0] == L'1')
        rays_ = false;
    maps_wanted_ = !rays_;
    const D3D12_DESCRIPTOR_HEAP_DESC views{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kViews, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(hr = dev_->CreateDescriptorHeap(&views, IID_PPV_ARGS(&heap_))))
        return fail("the scene's views could not be made", hr);
    view_size_ = dev_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    if (FAILED(hr = buffer(UINT64(kViews) * 16, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, parts_)) ||
        FAILED(hr = parts_->Map(0, nullptr, reinterpret_cast<void **>(&part_values_))))
        return fail("the shapes' parts table could not be made", hr);
    last_.reserve(rt::max_placements);
    next_.reserve(rt::max_placements);
    memo_.assign(4096, Memo{});
    queue_ = queue;
    fence_ = fence;
    fence_value_ = fence_value;
    why_ = "open, no scene yet";
    result_ = 0;
    return true;
}

HRESULT LookScene::buffer(UINT64 size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource> &out) {
    const D3D12_HEAP_PROPERTIES heap{type};
    D3D12_RESOURCE_DESC r{};
    r.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    r.Width = size;
    r.Height = r.DepthOrArraySize = r.MipLevels = r.SampleDesc.Count = 1;
    r.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    r.Flags = type == D3D12_HEAP_TYPE_DEFAULT ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    return dev_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &r, state, nullptr, IID_PPV_ARGS(&out));
}

// One list on our queue (what it uses is retired after it: retire() takes the value signalled here).
HRESULT LookScene::submit(ID3D12GraphicsCommandList4 *list) {
    HRESULT hr = list->Close();
    if (FAILED(hr))
        return hr;
    ID3D12CommandList *lists[] = {list};
    queue_->ExecuteCommandLists(1, lists);
    return queue_->Signal(fence_, ++*fence_value_);
}

// What is let go waits until everything already submitted on our queue (any job that may read it) is done.
LookScene::Retired &LookScene::retiring() {
    if (retired_.empty() || retired_.back().value != *fence_value_) {
        retired_.emplace_back();
        retired_.back().value = *fence_value_;
    }
    return retired_.back();
}

void LookScene::retire(ComPtr<ID3D12DeviceChild> object) {
    if (object)
        retiring().objects.push_back(std::move(object));
}

void LookScene::retire(Shape &&s) {
    retire(std::move(s.blas));
    retire(std::move(s.source));
    for (auto &t : s.textures)
        retire(std::move(t));
    give_back(s.views);
}

// A block of at least `count` views: a freed one of its size, else new room (first UINT32_MAX: the heap is full).
LookScene::Views LookScene::take_views(uint32_t count) {
    Views v;
    while ((1u << v.size_class) < count)
        ++v.size_class;
    std::vector<uint32_t> &free = free_views_[v.size_class];
    if (!free.empty()) {
        v.first = free.back();
        free.pop_back();
    } else if (kViews - views_top_ >= (1u << v.size_class)) {
        v.first = views_top_;
        views_top_ += 1u << v.size_class;
    }
    return v;
}

void LookScene::give_back(const Views &v) {
    if (v.first != UINT32_MAX)
        retiring().views.push_back(v);
}

// Under Wine the renderer's bytes come as a texture (mirror.hpp): copied into a buffer of our own on our queue, ahead of
// the build and of every job that draws the shape.
HRESULT LookScene::unmirror(Pending &asset) {
    ComPtr<ID3D12Resource> own;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList4> list;
    HRESULT hr = buffer(mirror::bytes(asset.mirror.Get()), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, own);
    if (SUCCEEDED(hr))
        hr = dev_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
    if (SUCCEEDED(hr))
        hr = dev_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list));
    if (SUCCEEDED(hr)) {
        std::vector<bool> rows(asset.mirror->GetDesc().Height, true);
        mirror::copy_rows(list.Get(), asset.mirror.Get(), own.Get(), rows, false);
        hr = submit(list.Get());
    }
    retire(std::move(allocator));
    retire(std::move(list));
    retire(std::move(asset.mirror));
    if (FAILED(hr))
        return failed(hr, "shape %u's copy from its texture could not be made", asset.slot.serial);
    asset.source = std::move(own);
    return S_OK;
}

HRESULT LookScene::build_asset(Pending &asset) {
    const rt::AssetSlot &slot = asset.slot;
    const bool alpha = slot.alpha_test != 0;
    const UINT64 width = asset.source->GetDesc().Width;
    // Every part inside the buffer, its pose blocks too (a bad slot must not send the build outside it). In an
    // alpha-tested shape each part's texture is one of the shape's, and each of those is sampled by a part whose format
    // and swizzle make its view.
    std::vector<const rt::Geometry *> sampled(slot.texture_count, nullptr);
    for (uint32_t i = 0; i < slot.geometry_count; ++i) {
        const rt::Geometry &s = slot.geometry[i];
        const UINT64 vertices = UINT64(s.vertex_offset) + UINT64(s.vertex_count) * s.vertex_stride,
                     indices = UINT64(s.index_offset) + UINT64(s.index_count) * 4,
                     poses = s.pose_offset ? UINT64(s.pose_offset) + UINT64(slot.pose_count) * s.vertex_count * 12 : 0;
        if (vertices > width || indices > width || poses > width)
            return failed(E_INVALIDARG, "shape %u's part %u lies outside its buffer of %llu bytes (vertices to %llu, indices to %llu, poses to %llu)",
                          slot.serial, i, (unsigned long long)width, (unsigned long long)vertices, (unsigned long long)indices,
                          (unsigned long long)poses);
        if (s.texture != rt::no_texture && s.texture >= slot.texture_count)
            return failed(E_INVALIDARG, "shape %u's part %u names texture %u of %u", slot.serial, i, s.texture, slot.texture_count);
        if (s.texture != rt::no_texture && !sampled[s.texture])
            sampled[s.texture] = &s;
    }
    // (an opaque shape's textures are path tracing's mirror ray's: one that is not sound goes without them)
    const bool textured = width % 4 == 0 && asset.textures.size() == slot.texture_count &&
                          std::none_of(sampled.begin(), sampled.end(), [](const rt::Geometry *g) { return !g || !g->texture_format; });
    if (alpha && !textured)
        return failed(E_INVALIDARG, "cut-out shape %u's textures are not all usable (%zu of %u opened, a buffer of %llu bytes)",
                      slot.serial, asset.textures.size(), slot.texture_count, (unsigned long long)width);
    Shape shape;
    shape.alpha = alpha;
    shape.textured = textured;
    shape.pose_count = slot.pose_count;
    std::memcpy(shape.bounds, slot.bounds, sizeof shape.bounds);
    shape.parts.assign(slot.geometry, slot.geometry + slot.geometry_count);
    ComPtr<ID3D12Resource> scratch;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList4> list;
    HRESULT hr = S_OK;
    if (rays_) {   // (without rays the shape is kept for the shadow maps alone: no structure)
        // Alpha-tested parts are the ray's candidates (its own cut-out test); the rest is solid.
        std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometry(slot.geometry_count);
        const D3D12_GPU_VIRTUAL_ADDRESS base = asset.source->GetGPUVirtualAddress();
        for (uint32_t i = 0; i < slot.geometry_count; ++i) {
            const rt::Geometry &s = slot.geometry[i];
            D3D12_RAYTRACING_GEOMETRY_DESC &g = geometry[i];
            g.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
            g.Flags = alpha ? D3D12_RAYTRACING_GEOMETRY_FLAG_NONE : D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
            g.Triangles.VertexBuffer = s.pose_offset ? D3D12_GPU_VIRTUAL_ADDRESS_AND_STRIDE{base + s.pose_offset, 12}
                                                     : D3D12_GPU_VIRTUAL_ADDRESS_AND_STRIDE{base + s.vertex_offset, s.vertex_stride};
            g.Triangles.VertexCount = s.vertex_count;
            g.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
            g.Triangles.IndexBuffer = base + s.index_offset;
            g.Triangles.IndexCount = s.index_count;
            g.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
        }
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
        build.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        build.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        build.Inputs.NumDescs = slot.geometry_count;
        build.Inputs.pGeometryDescs = geometry.data();
        build.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        // One structure per pose, the same size each (only the positions differ), side by side in one buffer; built at
        // once, each with its own share of one scratch buffer.
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO sizes{};
        dev_->GetRaytracingAccelerationStructurePrebuildInfo(&build.Inputs, &sizes);
        if (!sizes.ResultDataMaxSizeInBytes)
            return failed(E_INVALIDARG, "the driver gave shape %u's structure no size (%u parts)", slot.serial, slot.geometry_count);
        const UINT64 each = aligned(sizes.ResultDataMaxSizeInBytes),
                     each_scratch = aligned(sizes.ScratchDataSizeInBytes ? sizes.ScratchDataSizeInBytes : 1);
        hr = buffer(each * slot.pose_count, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                    shape.blas);
        if (SUCCEEDED(hr))
            hr = buffer(each_scratch * slot.pose_count, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, scratch);   // promoted on use
        if (SUCCEEDED(hr))
            hr = dev_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
        if (SUCCEEDED(hr))
            hr = dev_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list));
        if (FAILED(hr))
            return failed(hr, "shape %u's structure (%llu bytes for %u poses) or its command list could not be made", slot.serial,
                          (unsigned long long)(each * slot.pose_count), slot.pose_count);
        D3D12_RESOURCE_BARRIER t{};
        t.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        t.Transition = {asset.source.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        list->ResourceBarrier(1, &t);
        shape.poses.resize(slot.pose_count);
        for (uint32_t k = 0; k < slot.pose_count; ++k) {   // pose k: the parts with poses read its block
            for (uint32_t i = 0; i < slot.geometry_count; ++i)
                if (const rt::Geometry &s = slot.geometry[i]; s.pose_offset)
                    geometry[i].Triangles.VertexBuffer.StartAddress = base + s.pose_offset + UINT64(k) * s.vertex_count * 12;
            build.DestAccelerationStructureData = shape.poses[k] = shape.blas->GetGPUVirtualAddress() + k * each;
            build.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress() + k * each_scratch;
            list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
        }
        D3D12_RESOURCE_BARRIER u{};
        u.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        u.UAV.pResource = shape.blas.Get();
        list->ResourceBarrier(1, &u);
        std::swap(t.Transition.StateBefore, t.Transition.StateAfter);
        list->ResourceBarrier(1, &t);
    }
    // What a ray reads of a surface: the buffer (raw), then an alpha-tested shape's textures (its cut-out test), and each
    // part's place in the buffer (as many views as parts, so a part's entry is the first view's plus its index). An
    // opaque shape without them (the heap full, or a buffer that is no whole number of words) still blocks.
    if (alpha || width % 4 == 0)
        shape.views = take_views(std::max<uint32_t>(1 + (textured ? slot.texture_count : 0), slot.geometry_count));
    if (alpha && shape.views.first == UINT32_MAX)
        return failed(E_OUTOFMEMORY, "no room for cut-out shape %u's views (the heap is full)", slot.serial);
    if (shape.views.first != UINT32_MAX) {
        for (uint32_t i = 0; i < slot.geometry_count; ++i) {
            const rt::Geometry &s = slot.geometry[i];
            // (flags: bit 0 two-sided, from bit 8 its average colour; between them its texture among the shape's, plus 1)
            const uint32_t image = textured && s.texture != rt::no_texture && s.texture < 127 ? (s.texture + 1) << 1 : 0;
            const uint32_t entry[4] = {s.vertex_offset, s.index_offset, s.vertex_stride, (s.flags & ~0xFEu) | image};
            std::memcpy(part_values_ + size_t(shape.views.first + i) * 4, entry, sizeof entry);
        }
        D3D12_CPU_DESCRIPTOR_HANDLE at = heap_->GetCPUDescriptorHandleForHeapStart();
        at.ptr += SIZE_T(shape.views.first) * view_size_;
        D3D12_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format = DXGI_FORMAT_R32_TYPELESS;
        v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        v.Buffer.NumElements = UINT(width / 4);
        v.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        dev_->CreateShaderResourceView(asset.source.Get(), &v, at);
        for (uint32_t k = 0; textured && k < slot.texture_count; ++k) {
            v = {};
            v.Format = DXGI_FORMAT(sampled[k]->texture_format);
            v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            v.Shader4ComponentMapping = sampled[k]->texture_mapping;
            v.Texture2D.MipLevels = UINT(-1);
            at.ptr += view_size_;
            dev_->CreateShaderResourceView(asset.textures[k].Get(), &v, at);
        }
    }
    shape.source = asset.source;   // (the shadow maps draw from it, a view or not)
    shape.textures = std::move(asset.textures);
    if (list) {
        hr = submit(list.Get());
        retire(std::move(scratch));   // only the build reads these
        retire(std::move(allocator));
        retire(std::move(list));
    }
    retire(std::move(asset.source));
    if (FAILED(hr)) {
        retire(std::move(shape));
        return failed(hr, "shape %u's build could not be submitted", slot.serial);
    }
    shape.used = newest_frame_;
    if (alpha)
        InterlockedIncrement(&c_->alpha_built);
    shapes_[slot.serial] = std::move(shape);
    return S_OK;
}

// One ring structure, sized for the most placements a frame sends, its input mapped for good.
HRESULT LookScene::make_top(Top &out) {
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.NumDescs = rt::max_placements;
    inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO sizes{};
    dev_->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &sizes);
    if (!sizes.ResultDataMaxSizeInBytes)
        return E_INVALIDARG;
    Top t;
    HRESULT hr = buffer(UINT64(rt::max_placements) * sizeof(D3D12_RAYTRACING_INSTANCE_DESC), D3D12_HEAP_TYPE_UPLOAD,
                        D3D12_RESOURCE_STATE_GENERIC_READ, t.input);
    if (SUCCEEDED(hr))
        hr = t.input->Map(0, nullptr, reinterpret_cast<void **>(&t.instances));
    if (SUCCEEDED(hr))
        hr = buffer(UINT64(rt::max_placements) * 2 * 8, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, t.fill_input);
    if (SUCCEEDED(hr))
        hr = t.fill_input->Map(0, nullptr, reinterpret_cast<void **>(&t.fills));
    if (SUCCEEDED(hr))
        hr = buffer(sizes.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                    t.result);
    if (SUCCEEDED(hr))
        hr = buffer(sizes.ScratchDataSizeInBytes ? sizes.ScratchDataSizeInBytes : 256, D3D12_HEAP_TYPE_DEFAULT,
                    D3D12_RESOURCE_STATE_COMMON, t.scratch);   // promoted on use
    if (SUCCEEDED(hr))
        hr = dev_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&t.allocator));
    if (SUCCEEDED(hr))   // made closed: each build resets it
        hr = dev_->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_FLAG_NONE, IID_PPV_ARGS(&t.list));
    if (FAILED(hr))
        return hr;
    t.address = t.result->GetGPUVirtualAddress();
    out = std::move(t);
    return S_OK;
}

// The shape a placement names, looked up once a frame (and its use stamped then).
LookScene::Shape *LookScene::shape(uint32_t serial, uint64_t frame) {
    Memo &m = memo_[serial & (memo_.size() - 1)];
    if (m.pass == pass_ && m.serial == serial)
        return m.shape;
    const auto found = shapes_.find(serial);
    Shape *s = found == shapes_.end() ? nullptr : &found->second;
    if (s)
        s->used = frame;
    else   // not built yet: a shape waiting for memory is still wanted
        for (Pending &p : pending_)
            if (p.slot.serial == serial) {
                p.named = frame;
                break;
            }
    m = {pass_, serial, s};
    return s;
}

HRESULT LookScene::build_tlas(const rt::FrameSlot &frame, uint64_t completed) {
    ++pass_;
    next_.clear();
    next_fills_.clear();
    const uint32_t count = frame.count < rt::max_placements ? frame.count : rt::max_placements;
    for (uint32_t n = 0; n < count; ++n) {
        const rt::Placement &p = frame.placements[n];
        const Shape *s = shape(p.asset_serial, frame.frame);
        if (!s || p.pose >= s->poses.size())
            continue;   // its shape (that pose) is not built yet: its shadow comes once it is
        D3D12_RAYTRACING_INSTANCE_DESC d{};
        for (unsigned row = 0; row < 3; ++row)   // the world matrix (row vectors) as DXR's 3 x 4 (column vectors)
            for (unsigned col = 0; col < 4; ++col)
                d.Transform[row][col] = p.world[col * 4 + row];
        // A swaying shape (a plant in the wind: more poses than one) stands in the structure twice: as the picture draws
        // it this frame, for the picture's rays (shadows, lamps, contact shading: mask 1), and in its first pose for
        // the light meters' rays (mask 2). A meter's rays are measured once in sixteen turns and kept, so a meter among
        // a bush's twigs kept whichever pose its turn fell on, and the ground beside that bush brightened and dimmed
        // by 4 to 7 % in slow swells while everything stood still (Sauromugue). A still shape answers both.
        const bool sways = s->poses.size() > 1;
        if (next_.size() + (sways ? 2 : 1) > rt::max_placements)
            break;   // (the structures are made for max_placements)
        d.InstanceMask = sways ? 1 : 0xFF;
        d.AccelerationStructure = s->poses[p.pose];
        // Which side of a triangle is its front, for bounce light (the sun's rays take either side): the side our raster
        // draws. The game's faces are wound counter-clockwise in their own space as seen from outside (first seen in
        // Lower Jeuno: every visible face came back as a back face by the default rule); a placement that
        // mirrors its piece draws with the culling reversed (Placement::flags bit 0), which keeps that true, and a
        // placement with only one of the two has its other side drawn.
        const float *w = p.world;
        const float det = w[0] * (w[5] * w[10] - w[6] * w[9]) - w[1] * (w[4] * w[10] - w[6] * w[8]) + w[2] * (w[4] * w[9] - w[5] * w[8]);
        const UINT front = ((p.flags & 1) != 0) == (det < 0) ? D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE : 0;
        if (s->alpha) {   // the ray's cut-out test finds its shape's views by InstanceID, and fades it
            d.InstanceID = s->views.first;
            d.InstanceContributionToHitGroupIndex = p.fade < 255 ? p.fade : 255;
            d.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE | front;
        } else {   // (bounce light finds its parts by InstanceID)
            d.InstanceID = s->views.first != UINT32_MAX ? s->views.first : no_parts;
            d.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE | D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE | front;
        }
        next_.push_back(d);
        const uint64_t fill = p.fill | uint64_t(p.fill_light) << 32;
        next_fills_.push_back(fill);
        if (sways) {
            d.InstanceMask = 2;
            d.AccelerationStructure = s->poses[0];
            next_.push_back(d);
            next_fills_.push_back(fill);
        }
    }
    if (next_.size() == last_.size() && (newest_ >= 0 || next_.empty()) &&
        !std::memcmp(next_.data(), last_.data(), next_.size() * sizeof(D3D12_RAYTRACING_INSTANCE_DESC)) &&
        !std::memcmp(next_fills_.data(), last_fills_.data(), next_fills_.size() * sizeof(uint64_t))) {
        instances_ = unsigned(last_.size());
        return S_OK;   // unchanged: the same structure serves this frame
    }
    if (next_.empty()) {   // nothing to cast: no structure, and the pass is skipped
        newest_ = -1;
        last_.clear();
        last_fills_.clear();
        instances_ = 0;
        return S_OK;
    }
    // A ring structure no kept frame names and the GPU is past; another made only while none is (at most kRing).
    int at = -1;
    for (unsigned i = 0; i < made_ && at < 0; ++i)
        if (!ring_[i].kept && ring_[i].free_after <= completed)
            at = int(i);
    if (at < 0 && made_ < kRing) {
        const HRESULT hr = make_top(ring_[made_]);
        if (FAILED(hr))
            return hr;
        at = int(made_++);
        InterlockedExchange(&c_->tlas_live, LONG(made_));
    }
    if (at < 0) {   // all still in use: this frame is traced with the newest, and the next tries again
        InterlockedIncrement(&c_->tlas_incomplete);
        return S_FALSE;
    }
    Top &t = ring_[at];
    std::memcpy(t.instances, next_.data(), next_.size() * sizeof(D3D12_RAYTRACING_INSTANCE_DESC));
    std::memcpy(t.fills, next_fills_.data(), next_fills_.size() * sizeof(uint64_t));
    HRESULT hr = t.allocator->Reset();
    if (SUCCEEDED(hr))
        hr = t.list->Reset(t.allocator.Get(), nullptr);
    if (FAILED(hr))
        return hr;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
    build.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    build.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    build.Inputs.NumDescs = UINT(next_.size());
    build.Inputs.InstanceDescs = t.input->GetGPUVirtualAddress();
    build.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    build.DestAccelerationStructureData = t.address;
    build.ScratchAccelerationStructureData = t.scratch->GetGPUVirtualAddress();
    t.list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    D3D12_RESOURCE_BARRIER u{};
    u.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    u.UAV.pResource = t.result.Get();
    t.list->ResourceBarrier(1, &u);
    hr = submit(t.list.Get());
    if (FAILED(hr))
        return hr;
    t.frame = frame.frame;
    newest_ = at;
    last_.swap(next_);   // only once built: a failed build is tried again next frame
    last_fills_.swap(next_fills_);
    instances_ = unsigned(last_.size());
    InterlockedIncrement(&c_->tlas_built);
    return S_OK;
}

void LookScene::keep(const Built &b) {
    built_.push_back(b);
    if (b.top >= 0)
        ++ring_[b.top].kept;
    if (built_.size() > kFramesKept) {
        let_go(built_.front());
        built_.erase(built_.begin());
    }
}

// A frame let go of: its structure, once no kept frame names it, waits for what is already submitted (sun_pass binds it
// as it records, look_role.cpp), then is rebuilt.
void LookScene::let_go(const Built &b) {
    if (b.top >= 0 && !--ring_[b.top].kept)
        ring_[b.top].free_after = *fence_value_;
}

D3D12_GPU_VIRTUAL_ADDRESS LookScene::tlas(uint64_t frame, float &mip_bias) const {
    const Built *best = nullptr;
    for (const Built &b : built_)   // the newest at or before the frame; else the oldest kept (the nearest after it)
        if (b.frame <= frame && (!best || b.frame > best->frame))
            best = &b;
    if (!best && !built_.empty())
        best = &built_.front();
    mip_bias = best ? best->mip_bias : 0.f;
    return best && best->top >= 0 ? ring_[best->top].address : 0;
}

LookScene::MapCasters LookScene::casters(uint64_t frame) const {
    const Built *best = nullptr;   // (as tlas())
    for (const Built &b : built_)
        if (b.frame <= frame && (!best || b.frame > best->frame))
            best = &b;
    if (!best && !built_.empty())
        best = &built_.front();
    return best ? best->maps : nullptr;
}

// A frame's placements for the shadow maps: those whose shape (that pose) is built, sorted by shape and pose so each
// shape's placements are drawn together.
LookScene::MapCasters LookScene::map_casters(const rt::FrameSlot &frame) {
    auto out = std::make_shared<std::vector<MapCaster>>();
    const uint32_t count = frame.count < rt::max_placements ? frame.count : rt::max_placements;
    out->reserve(count);
    for (uint32_t n = 0; n < count; ++n) {
        const rt::Placement &p = frame.placements[n];
        const Shape *s = shape(p.asset_serial, frame.frame);
        if (!s || !s->source || p.pose >= s->pose_count || (s->alpha && !p.fade))
            continue;
        MapCaster c{p.asset_serial, p.pose, s->alpha ? (p.fade < 255 ? p.fade : 255u) : 255u, p.flags, {}};
        for (unsigned row = 0; row < 3; ++row)   // the world matrix (row vectors) as three rows (column vectors)
            for (unsigned col = 0; col < 4; ++col)
                c.world[row * 4 + col] = p.world[col * 4 + row];
        out->push_back(c);
    }
    std::sort(out->begin(), out->end(),
              [](const MapCaster &a, const MapCaster &b) { return a.serial != b.serial ? a.serial < b.serial : a.pose < b.pose; });
    return out;
}

D3D12_GPU_VIRTUAL_ADDRESS LookScene::fills(uint64_t frame) const {
    const Built *best = nullptr;   // (as tlas())
    for (const Built &b : built_)
        if (b.frame <= frame && (!best || b.frame > best->frame))
            best = &b;
    if (!best && !built_.empty())
        best = &built_.front();
    return best && best->top >= 0 ? ring_[best->top].fill_input->GetGPUVirtualAddress() : 0;
}

void LookScene::drop_scene() {
    for (auto &s : shapes_)
        retire(std::move(s.second));
    shapes_.clear();
    for (const Built &b : built_)
        let_go(b);
    built_.clear();
    pending_.clear();   // nothing of theirs is on the GPU yet
    newest_ = -1;
    last_.clear();
    last_fills_.clear();
    instances_ = 0;
}

void LookScene::update(uint64_t completed) {
    if (!c_ || !queue_)
        return;
    for (size_t i = 0; i < retired_.size();)
        if (retired_[i].value <= completed) {
            for (const Views &v : retired_[i].views)
                free_views_[v.size_class].push_back(v.first);
            retired_.erase(retired_.begin() + ptrdiff_t(i));
        } else
            ++i;
    // A new zone (the renderer's scene epoch): every structure goes (once the GPU is past them).
    const uint64_t epoch = uint64_t(InterlockedCompareExchange64(&c_->scene_epoch, 0, 0));
    if (epoch != epoch_) {
        drop_scene();
        epoch_ = epoch;
    }
    // New assets: their buffer, upload fence and (alpha-tested) textures opened, the slot handed back at once.
    for (rt::AssetSlot &slot : c_->assets) {
        if (InterlockedCompareExchange(&slot.state, rt::SlotReading, rt::SlotReady) != rt::SlotReady)
            continue;
        // A slot of the zone the renderer has moved on to since the epoch was read: that zone starts now.
        if (slot.epoch != epoch_ && slot.epoch == uint64_t(InterlockedCompareExchange64(&c_->scene_epoch, 0, 0))) {
            drop_scene();
            epoch_ = slot.epoch;
        }
        if (slot.epoch == epoch_ && slot.geometry_count && slot.geometry_count <= rt::max_geometry && slot.pose_count &&
            slot.texture_count <= rt::max_geometry && !shapes_.count(slot.serial)) {
            Pending p;
            p.slot = slot;
            p.named = newest_frame_;
            HRESULT hr = S_OK;
            const auto open = [&](const wchar_t *name, auto &out, const char *what) {
                if (SUCCEEDED(hr) && FAILED(hr = open_shared_name(dev_.Get(), name, IID_PPV_ARGS(&out))))
                    failed(hr, "shape %u's %s could not be opened", slot.serial, what);
            };
            wchar_t name[128];
            rt::asset_name(name, c_->owner_pid, slot.serial, L'b');
            open(name, p.source, "buffer");
            if (SUCCEEDED(hr) && p.source->GetDesc().Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D)
                p.mirror = std::move(p.source);   // (under Wine: mirror.hpp)
            rt::asset_name(name, c_->owner_pid, slot.serial, L'f');
            if (!slot.ready_after)   // (else no fence is shared: the renderer's own fence's value, rt::Control::owner_done)
                open(name, p.upload, "upload fence");
            p.textures.resize(slot.texture_count);   // (a cut-out's for its test; an opaque shape's for the mirror ray)
            for (uint32_t k = 0; k < p.textures.size(); ++k) {
                rt::asset_texture_name(name, c_->owner_pid, slot.serial, k);
                open(name, p.textures[k], "texture");
            }
            if (SUCCEEDED(hr)) {
                InterlockedExchangeAdd(&c_->alpha_textures_opened, LONG(p.textures.size()));
                pending_.push_back(std::move(p));
            } else {
                why_ = "an asset could not be opened";
                result_ = unsigned(hr);
                InterlockedIncrement(&c_->asset_failures);
            }
        }
        InterlockedExchange(&slot.state, rt::SlotFree);
    }
    // Shapes whose upload the renderer's GPU has finished: built now, opaque ones first (the casters a zone starts with),
    // the first always, then within the pass's budget (the others wait for a later pass).
    uint64_t spent = 0;
    for (int alpha = 0; alpha < 2; ++alpha)
        for (size_t i = 0; i < pending_.size() && spent < kBuildBudget;) {
            Pending &p = pending_[i];
            const bool uploaded = p.slot.ready_after ? uint64_t(InterlockedCompareExchange64(&c_->owner_done, 0, 0)) >= p.slot.ready_after
                                                     : p.upload->GetCompletedValue() >= 1;
            if ((p.slot.alpha_test != 0) != (alpha != 0) || p.retry > newest_frame_ || !uploaded) {
                ++i;
                continue;
            }
            for (uint32_t g = 0; g < p.slot.geometry_count; ++g)
                spent += uint64_t(p.slot.geometry[g].index_count / 3) * p.slot.pose_count;
            HRESULT hr = p.mirror ? unmirror(p) : S_OK;
            if (SUCCEEDED(hr))
                hr = build_asset(p);
            if (FAILED(hr)) {
                why_ = "an asset could not be built";
                result_ = unsigned(hr);
                InterlockedIncrement(&c_->asset_failures);
                // Short of memory (graphics memory, the view heap) before anything was submitted (its buffer still
                // held): tried again about a second later while the renderer still names it. Refused: dropped.
                if (hr == E_OUTOFMEMORY && p.source && p.named + kUnused >= newest_frame_) {
                    p.retry = newest_frame_ + kRetry;
                    ++i;
                    continue;
                }
            } else
                InterlockedIncrement(&c_->assets_built);
            pending_.erase(pending_.begin() + ptrdiff_t(i));
        }
    // Every frame of placements this zone, oldest first: its structure (or the previous one, unchanged), kept a while.
    for (;;) {
        rt::FrameSlot *oldest = nullptr;
        for (rt::FrameSlot &frame : c_->frames)
            if (InterlockedCompareExchange(&frame.state, 0, 0) == rt::SlotReady && (!oldest || frame.frame < oldest->frame))
                oldest = &frame;
        if (!oldest || InterlockedCompareExchange(&oldest->state, rt::SlotReading, rt::SlotReady) != rt::SlotReady)
            break;
        if (oldest->epoch == epoch_) {
            const bool trace = rays_ && !maps_wanted_;
            if (!trace)
                ++pass_;   // (build_tlas's: each frame looks its shapes up afresh)
            const HRESULT hr = trace ? build_tlas(*oldest, completed) : S_OK;
            if (FAILED(hr)) {
                failed(hr, "frame %llu's scene could not be built", (unsigned long long)oldest->frame);
                why_ = "the scene could not be built";
                result_ = unsigned(hr);
            } else {
                MapCasters maps = maps_wanted_ ? map_casters(*oldest) : nullptr;
                if (!trace)
                    instances_ = maps ? unsigned(maps->size()) : 0u;
                why_ = instances_ ? "in use" : "no casters yet";
                // The frame's texture-level bias travels in its sampler (0 until the renderer fills it).
                D3D12_SAMPLER_DESC sampler;
                static_assert(sizeof sampler == sizeof oldest->sampler);
                std::memcpy(&sampler, oldest->sampler, sizeof sampler);
                const float bias = sampler.MipLODBias;
                keep({oldest->frame, trace ? newest_ : -1, bias >= -16.f && bias <= 16.f ? bias : 0.f, std::move(maps)});
                InterlockedExchange(&c_->tlas_instances, LONG(instances_));
            }
        }
        newest_frame_ = oldest->frame > newest_frame_ ? oldest->frame : newest_frame_;
        InterlockedExchange(&oldest->state, rt::SlotFree);
    }
    // Shapes no placement has named for kUnused renderer frames and no kept structure names (each names only shapes
    // used at or after the frame it was built for).
    uint64_t named = UINT64_MAX;
    for (const Built &b : built_)
        if (b.top >= 0)
            named = std::min(named, ring_[b.top].frame);
    for (auto it = shapes_.begin(); it != shapes_.end();) {
        if (it->second.used + kUnused >= newest_frame_ || it->second.used >= named) {
            ++it;
            continue;
        }
        retire(std::move(it->second));
        it = shapes_.erase(it);
    }
}

void LookScene::close() {
    if (c_)
        UnmapViewOfFile(c_);
    if (mapping_)
        CloseHandle(mapping_);
    c_ = nullptr;
    mapping_ = nullptr;
    // The structures go with their last references (the helper waits for its GPU before it ends).
    shapes_.clear();
    built_.clear();
    pending_.clear();
    retired_.clear();
    for (Top &t : ring_)
        t = Top{};
    made_ = 0;
    newest_ = -1;
    last_.clear();
    next_.clear();
    memo_.clear();
    heap_.Reset();
    parts_.Reset();   // (unmapped with its last reference)
    part_values_ = nullptr;
    views_top_ = 0;
    for (auto &f : free_views_)
        f.clear();
    instances_ = 0;
    queue_ = nullptr;
}
}
