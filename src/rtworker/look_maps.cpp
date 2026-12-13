// The sun's and moon's shadow maps (look_maps.hpp).
#include "look_maps.hpp"
#include "look_map_axes.hpp"
#include "look_open.hpp"
#include "mirror.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include "look_maps_solid_vs.h"
#include "look_maps_card_vs.h"
#include "look_maps_cut_ps.h"
#include "look_maps_body_vs.h"
#include "look_maps_body_cut_ps.h"

namespace xi12::look {
namespace {
// Each cascade's half width in world units, round a point ahead of the camera. The second and third stay small so the
// handover from the near map's fine texels is a short step (2048-texel maps: 3.9 cm and 15.6 cm squares, not 6.3
// and 25), and the near map reaches about 20 units past a character in third person.
constexpr float kReach[LookMaps::kCascades] = {16.f, 40.f, 160.f, 1024.f};
constexpr float kAhead = 0.75f;    // the cascade's middle this share of its half width ahead of the camera
constexpr float kAbove = 1500.f;   // casters this far toward the light from the middle keep their depth (farther: 0, still casting)
constexpr float kBelow = 300.f;    // receivers this far past the cascade's own depth
constexpr UINT kInstance = 52;     // a placement's three rows and its fade
constexpr UINT64 kInfoStride = 512;
constexpr uint64_t kLogJobs = 600;
static_assert(sizeof(LookMaps::Cascade) == 64 && sizeof(LookMaps::Info) == 16 + 64 * LookMaps::kCascades &&
              sizeof(LookMaps::Info) <= kInfoStride, "look_sun.hlsl reads the Info as laid out here");

float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
}

HRESULT LookMaps::upload(UINT64 size, ComPtr<ID3D12Resource> &out, void **mapped) {
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_UPLOAD};
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = d.DepthOrArraySize = d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    HRESULT hr = dev_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&out));
    if (SUCCEEDED(hr))
        hr = out->Map(0, nullptr, mapped);
    return hr;
}

HRESULT LookMaps::open(ID3D12Device *device, LookScene &scene) {
    close();
    dev_ = device;
    scene_ = &scene;
    // b0: the cascade's rows and the part's two words; t0: a cut-out's texture; s0: linear, wrapped.
    D3D12_DESCRIPTOR_RANGE texture{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.Num32BitValues = 14;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &texture};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC wrap{};
    wrap.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    wrap.AddressU = wrap.AddressV = wrap.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    wrap.MaxLOD = D3D12_FLOAT32_MAX;
    wrap.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rd{2, params, 1, &wrap, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    ComPtr<ID3DBlob> blob, errors;
    HRESULT hr = D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors);
    if (SUCCEEDED(hr))
        hr = dev_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_));
    // Positions in slot 0 (a part's own or its pose's), the placement's rows and fade in slot 1, a cut-out's colour and uv
    // in slot 2. Both sides of every triangle cast (as the rays take them); depth clamped, not clipped, so casters
    // beyond the light's end of the range still cast.
    const D3D12_INPUT_ELEMENT_DESC position{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0};
    const D3D12_INPUT_ELEMENT_DESC rows[4] = {
        {"WORLD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
        {"WORLD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
        {"WORLD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
        {"FADE", 0, DXGI_FORMAT_R32_UINT, 1, 48, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = root_.Get();
    pd.SampleMask = UINT_MAX;
    pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pd.RasterizerState.SlopeScaledDepthBias = 2.f;
    pd.RasterizerState.DepthClipEnable = FALSE;
    pd.DepthStencilState.DepthEnable = TRUE;
    pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    pd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    pd.SampleDesc.Count = 1;
    if (SUCCEEDED(hr)) {
        const D3D12_INPUT_ELEMENT_DESC layout[4] = {position, rows[0], rows[1], rows[2]};
        pd.InputLayout = {layout, 4};
        pd.VS = {kLookMaps_solid, sizeof kLookMaps_solid};
        hr = dev_->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&solid_));
    }
    if (SUCCEEDED(hr)) {
        const D3D12_INPUT_ELEMENT_DESC layout[7] = {
            position, rows[0], rows[1], rows[2], rows[3],
            {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 2, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 2, 28, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
        pd.InputLayout = {layout, 7};
        pd.VS = {kLookMaps_card, sizeof kLookMaps_card};
        pd.PS = {kLookMaps_cut, sizeof kLookMaps_cut};
        hr = dev_->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&card_));
    }
    if (SUCCEEDED(hr)) {
        pd.InputLayout = {&position, 1};
        pd.VS = {kLookMaps_body, sizeof kLookMaps_body};
        pd.PS = {kLookMaps_body_cut, sizeof kLookMaps_body_cut};
        hr = dev_->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&body_));
    }
    // The maps (depth, readable as R32_FLOAT), their depth views and their views in the scene's heap.
    const D3D12_DESCRIPTOR_HEAP_DESC dsv{D3D12_DESCRIPTOR_HEAP_TYPE_DSV, kCascades, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (SUCCEEDED(hr))
        hr = dev_->CreateDescriptorHeap(&dsv, IID_PPV_ARGS(&dsv_));
    if (SUCCEEDED(hr)) {
        dsv_size_ = dev_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
        views_ = scene.take_views(kCascades + 1);   // the maps', then an empty one (a cut-out part without a texture)
        if (views_.first == UINT32_MAX)
            hr = E_OUTOFMEMORY;
    }
    if (SUCCEEDED(hr)) {
        D3D12_SHADER_RESOURCE_VIEW_DESC none{};
        none.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        none.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        none.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        none.Texture2D.MipLevels = 1;
        D3D12_CPU_DESCRIPTOR_HANDLE at = scene.heap()->GetCPUDescriptorHandleForHeapStart();
        at.ptr += SIZE_T(views_.first + kCascades) * dev_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        dev_->CreateShaderResourceView(nullptr, &none, at);
    }
    for (unsigned c = 0; c < kCascades && SUCCEEDED(hr); ++c) {
        const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = d.Height = kSizes[c];
        d.DepthOrArraySize = d.MipLevels = 1;
        d.Format = DXGI_FORMAT_R32_TYPELESS;
        d.SampleDesc.Count = 1;
        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        D3D12_CLEAR_VALUE clear{};
        clear.Format = DXGI_FORMAT_D32_FLOAT;
        clear.DepthStencil.Depth = 1.f;
        hr = dev_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear,
                                           IID_PPV_ARGS(&maps_[c]));
        if (FAILED(hr))
            break;
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format = DXGI_FORMAT_D32_FLOAT;
        dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        D3D12_CPU_DESCRIPTOR_HANDLE at = dsv_->GetCPUDescriptorHandleForHeapStart();
        at.ptr += SIZE_T(c) * dsv_size_;
        dev_->CreateDepthStencilView(maps_[c].Get(), &dv, at);
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = DXGI_FORMAT_R32_FLOAT;
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture2D.MipLevels = 1;
        at = scene.heap()->GetCPUDescriptorHandleForHeapStart();
        at.ptr += SIZE_T(views_.first + c) * dev_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        dev_->CreateShaderResourceView(maps_[c].Get(), &sv, at);
    }
    if (SUCCEEDED(hr))
        hr = upload(kRing * kInfoStride, info_, reinterpret_cast<void **>(&info_values_));
    if (FAILED(hr))
        close();
    return hr;
}

void LookMaps::close() {
    // The helper waits for its queue before it closes this (look_role.cpp), so nothing here is still in use.
    if (scene_ && views_.first != UINT32_MAX)
        scene_->give_back(views_);
    views_ = {};
    scene_ = nullptr;
    root_.Reset();
    solid_.Reset();
    card_.Reset();
    body_.Reset();
    for (auto &m : maps_)
        m.Reset();
    dsv_.Reset();
    reading_ = false;
    info_.Reset();
    info_values_ = nullptr;
    for (unsigned r = 0; r < kRing; ++r) {
        instances_[r].Reset();
        instance_values_[r] = nullptr;
        instance_size_[r] = 0;
    }
    pool_.Reset();
    mirror_.Reset();
    old_pools_.clear();
    serial_ = failed_serial_ = 0;
    pool_size_ = 0;
    dev_.Reset();
}

// The bodies pool `slot` names, opened the first time its serial comes (as LookBodies does); null: none to draw.
ID3D12Resource *LookMaps::pool(const Slot &slot, const wchar_t *mapping, FILE *log) {
    if (!slot.bodies_pool || slot.bodies_pool == failed_serial_)
        return nullptr;
    if (slot.bodies_pool != serial_) {
        wchar_t name[128];
        object_name(name, mapping, L"bodies", slot.bodies_pool);
        ComPtr<ID3D12Resource> opened, own;
        HRESULT hr = open_shared_name(dev_.Get(), name, IID_PPV_ARGS(&opened));   // (look_open.hpp: Wine's way too)
        const bool mirrored = SUCCEEDED(hr) && opened->GetDesc().Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D;   // (Wine)
        if (mirrored) {   // our own copy of it, filled from the mirror by each draw (mirror.hpp)
            const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
            D3D12_RESOURCE_DESC d{};
            d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            d.Width = mirror::bytes(opened.Get());
            d.Height = d.DepthOrArraySize = d.MipLevels = d.SampleDesc.Count = 1;
            d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            hr = dev_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&own));
        } else if (SUCCEEDED(hr) && opened->GetDesc().Dimension != D3D12_RESOURCE_DIMENSION_BUFFER)
            hr = E_INVALIDARG;
        if (FAILED(hr)) {
            failed_serial_ = slot.bodies_pool;
            if (log)
                fprintf(log, "sun: shadow maps: bodies pool %llu could not be opened (0x%08X); its bodies cast nothing\n",
                        static_cast<unsigned long long>(slot.bodies_pool), unsigned(hr)), fflush(log);
            return nullptr;
        }
        // The one it replaces may still be read by a job in flight: kept until kRing more have come (a pool changes only
        // with a new link, so this list stays short).
        if (pool_)
            old_pools_.push_back(std::move(pool_));
        if (mirror_)
            old_pools_.push_back(std::move(mirror_));
        while (old_pools_.size() > 2 * kRing)
            old_pools_.erase(old_pools_.begin());
        pool_ = mirrored ? std::move(own) : std::move(opened);
        mirror_ = mirrored ? std::move(opened) : nullptr;
        serial_ = slot.bodies_pool;
        pool_size_ = pool_->GetDesc().Width;
    }
    return pool_.Get();
}

D3D12_GPU_VIRTUAL_ADDRESS LookMaps::draw(ID3D12GraphicsCommandList *list, const Slot &slot, unsigned r, const wchar_t *mapping,
                                         FILE *log) {
    if (!ready() || r >= kRing)
        return 0;
    // Toward the light, and the camera (look_map_axes.hpp).
    float toward[3] = {-slot.sun_light[0], -slot.sun_light[1], -slot.sun_light[2]};
    const float length = std::sqrt(dot3(toward, toward));
    if (!(length > 1e-6f))
        return 0;
    for (float &t : toward)
        t /= length;
    float eye[3], ahead[3];
    map_camera(slot.view, slot.projection, eye, ahead);
    // The light's own axes: across (x, the axis of the light's path), up (y), toward the light (z).
    float across[3], up[3];
    map_axes(toward, across, up);
    // Each placement's bounds in the light's space, once for every cascade (radius below 0: its shape is gone).
    const LookScene::MapCasters casters = scene_->casters(slot.scene_frame);
    const size_t count = casters ? casters->size() : 0;
    reach_.resize(count * 4);
    for (size_t i = 0; i < count; ++i) {
        const LookScene::MapCaster &c = (*casters)[i];
        const LookScene::Shape *s = scene_->find(c.serial);
        float *out = &reach_[i * 4];
        if (!s) {
            out[3] = -1.f;
            continue;
        }
        float centre[3], scale = 0.f;
        for (int row = 0; row < 3; ++row)
            centre[row] = c.world[row * 4] * s->bounds[0] + c.world[row * 4 + 1] * s->bounds[1] + c.world[row * 4 + 2] * s->bounds[2] +
                          c.world[row * 4 + 3];
        for (int col = 0; col < 3; ++col)
            scale = std::max(scale, c.world[col] * c.world[col] + c.world[4 + col] * c.world[4 + col] + c.world[8 + col] * c.world[8 + col]);
        out[0] = dot3(centre, across);
        out[1] = dot3(centre, up);
        out[2] = dot3(centre, toward);
        out[3] = s->bounds[3] * std::sqrt(scale);
    }
    // Room for every placement in every map (the most it can take).
    const uint32_t bodies = slot.bodies < max_bodies ? slot.bodies : max_bodies;
    const UINT64 need = UINT64(count) * kCascades * kInstance + kInstance;
    if (need > instance_size_[r]) {
        UINT64 size = std::max<UINT64>(instance_size_[r] * 2, 1u << 20);
        while (size < need)
            size *= 2;
        ComPtr<ID3D12Resource> grown;
        void *mapped = nullptr;
        if (FAILED(upload(size, grown, &mapped)))
            return 0;   // short of memory: no maps this job, the sun pass is skipped
        instances_[r] = std::move(grown);   // (this job slot's last job is done: the ring waits for it)
        instance_values_[r] = static_cast<uint8_t *>(mapped);
        instance_size_[r] = size;
    }
    uint8_t *const instances = instance_values_[r];
    const D3D12_GPU_VIRTUAL_ADDRESS instance_base = instances_[r]->GetGPUVirtualAddress();
    UINT64 used = 0;
    // A body placement: the identity rows, solid (the bodies' own fade goes in the constants).
    const float identity[13] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0};
    std::memcpy(instances, identity, kInstance);
    used = kInstance;
    ID3D12Resource *const bodies_pool = bodies ? pool(slot, mapping, log) : nullptr;
    if (bodies_pool && mirror_)   // this job's bodies' rows from the mirror, ahead of the draws
        mirror::copy_bodies(list, mirror_.Get(), bodies_pool, slot);

    D3D12_RESOURCE_BARRIER b[kCascades]{};
    for (unsigned c = 0; c < kCascades; ++c) {
        b[c].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[c].Transition = {maps_[c].Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                           D3D12_RESOURCE_STATE_DEPTH_WRITE};
    }
    if (reading_)
        list->ResourceBarrier(kCascades, b);
    D3D12_RESOURCE_BARRIER pool_read{};
    if (bodies_pool) {
        pool_read.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        pool_read.Transition = {bodies_pool, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
                                D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER};
        list->ResourceBarrier(1, &pool_read);
    }
    ID3D12DescriptorHeap *heaps[] = {scene_->heap()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(root_.Get());
    const D3D12_GPU_DESCRIPTOR_HANDLE heap_start = scene_->heap()->GetGPUDescriptorHandleForHeapStart();
    const UINT view_size = dev_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const D3D12_GPU_DESCRIPTOR_HANDLE no_texture{heap_start.ptr + UINT64(views_.first + kCascades) * view_size};   // (never sampled)
    list->SetGraphicsRootDescriptorTable(1, no_texture);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    Info info{};
    info.count = kCascades;
    info.first_view = views_.first;
    uint64_t draws = 0, placed = 0;
    for (unsigned c = 0; c < kCascades; ++c) {
        const float reach = kReach[c], texel = 2.f * reach / float(kSizes[c]);
        float middle[3];
        for (int i = 0; i < 3; ++i)
            middle[i] = eye[i] + ahead[i] * kAhead * reach;
        // The middle snapped to whole texels, so a still light gives a still map as the camera moves.
        const float mx = std::floor(dot3(middle, across) / texel) * texel, my = std::floor(dot3(middle, up) / texel) * texel;
        const float mz = dot3(middle, toward), top = mz + kAbove, range = kAbove + reach + kBelow, bottom = top - range;
        // Clip space: x and y -1 to 1 across the cascade, depth 0 at the light's end of the range to 1 at the far end.
        float clip[14] = {across[0] / reach, across[1] / reach, across[2] / reach, -mx / reach,
                          up[0] / reach,     up[1] / reach,     up[2] / reach,     -my / reach,
                          -toward[0] / range, -toward[1] / range, -toward[2] / range, top / range, 0, 255};
        Cascade &k = info.cascade[c];
        for (int i = 0; i < 4; ++i) {
            k.u[i] = 0.5f * clip[i] + (i == 3 ? 0.5f : 0.f);
            k.v[i] = -0.5f * clip[4 + i] + (i == 3 ? 0.5f : 0.f);
            k.depth[i] = clip[8 + i];
        }
        k.texel = texel;
        k.range = range;
        k.texels = float(kSizes[c]);
        const D3D12_VIEWPORT viewport{0.f, 0.f, float(kSizes[c]), float(kSizes[c]), 0.f, 1.f};
        const D3D12_RECT scissor{0, 0, LONG(kSizes[c]), LONG(kSizes[c])};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        D3D12_CPU_DESCRIPTOR_HANDLE target = dsv_->GetCPUDescriptorHandleForHeapStart();
        target.ptr += SIZE_T(c) * dsv_size_;
        list->ClearDepthStencilView(target, D3D12_CLEAR_FLAG_DEPTH, 1.f, 0, 0, nullptr);
        list->OMSetRenderTargets(0, nullptr, FALSE, &target);
        list->SetGraphicsRoot32BitConstants(0, 14, clip, 0);
        // Solid shapes, then cut-outs: each shape's (and pose's) placements that reach this map, one draw a part.
        for (int cutouts = 0; cutouts < 2; ++cutouts) {
            list->SetPipelineState(cutouts ? card_.Get() : solid_.Get());
            for (size_t i = 0; i < count;) {
                const LookScene::MapCaster &first = (*casters)[i];
                size_t end = i + 1;
                while (end < count && (*casters)[end].serial == first.serial && (*casters)[end].pose == first.pose)
                    ++end;
                const LookScene::Shape *s = scene_->find(first.serial);
                const size_t group = i;
                i = end;
                if (!s || s->alpha != (cutouts != 0))
                    continue;
                const UINT64 start = used;
                for (size_t n = group; n < end; ++n) {
                    const float *at = &reach_[n * 4];
                    if (at[3] < 0.f || std::fabs(at[0] - mx) > reach + at[3] || std::fabs(at[1] - my) > reach + at[3] ||
                        at[2] + at[3] < bottom)
                        continue;
                    const LookScene::MapCaster &m = (*casters)[n];
                    std::memcpy(instances + used, m.world, 48);
                    std::memcpy(instances + used + 48, &m.fade, 4);
                    used += kInstance;
                }
                const UINT placements = UINT((used - start) / kInstance);
                if (!placements)
                    continue;
                placed += placements;
                const D3D12_VERTEX_BUFFER_VIEW rows{instance_base + start, UINT(used - start), kInstance};
                list->IASetVertexBuffers(1, 1, &rows);
                const D3D12_GPU_VIRTUAL_ADDRESS base = s->source->GetGPUVirtualAddress();
                for (const rt::Geometry &p : s->parts) {
                    const D3D12_VERTEX_BUFFER_VIEW positions =
                        p.pose_offset ? D3D12_VERTEX_BUFFER_VIEW{base + p.pose_offset + UINT64(first.pose) * p.vertex_count * 12,
                                                                 p.vertex_count * 12, 12}
                                      : D3D12_VERTEX_BUFFER_VIEW{base + p.vertex_offset, p.vertex_count * p.vertex_stride, p.vertex_stride};
                    const D3D12_INDEX_BUFFER_VIEW indices{base + p.index_offset, p.index_count * 4, DXGI_FORMAT_R32_UINT};
                    list->IASetVertexBuffers(0, 1, &positions);
                    list->IASetIndexBuffer(&indices);
                    if (cutouts) {
                        const D3D12_VERTEX_BUFFER_VIEW look{base + p.vertex_offset, p.vertex_count * p.vertex_stride, p.vertex_stride};
                        list->IASetVertexBuffers(2, 1, &look);
                        const bool textured = s->textured && p.texture != rt::no_texture && s->views.first != UINT32_MAX;
                        list->SetGraphicsRoot32BitConstant(0, textured ? 1u : 0u, 12);
                        list->SetGraphicsRootDescriptorTable(
                            1, textured ? D3D12_GPU_DESCRIPTOR_HANDLE{heap_start.ptr + UINT64(s->views.first + 1 + p.texture) * view_size}
                                        : no_texture);
                    }
                    list->DrawIndexedInstanced(p.index_count, placements, 0, 0, 0);
                    ++draws;
                }
            }
        }
        // The bodies our main view drew, where they are now (each by its fade).
        if (bodies_pool) {
            list->SetPipelineState(body_.Get());
            const D3D12_GPU_VIRTUAL_ADDRESS base = bodies_pool->GetGPUVirtualAddress();
            for (uint32_t i = 0; i < bodies; ++i) {
                const Body &body = slot.body[i];
                const uint32_t fade = body.fade & 255;
                if (!fade || !body.vertices || !body.index_count || body.index_count % 3 || body.positions % 4 || body.indices % 4 ||
                    UINT64(body.positions) + UINT64(body.vertices) * 12 > pool_size_ ||
                    UINT64(body.indices) + UINT64(body.index_count) * 4 > pool_size_)
                    continue;
                const D3D12_VERTEX_BUFFER_VIEW positions{base + body.positions, body.vertices * 12, 12};
                const D3D12_INDEX_BUFFER_VIEW indices{base + body.indices, body.index_count * 4, DXGI_FORMAT_R32_UINT};
                list->IASetVertexBuffers(0, 1, &positions);
                list->IASetIndexBuffer(&indices);
                list->SetGraphicsRoot32BitConstant(0, fade, 13);
                list->DrawIndexedInstanced(body.index_count, 1, 0, 0, 0);
                ++draws;
            }
        }
    }
    if (bodies_pool) {   // the pool back for the renderer's next copies
        std::swap(pool_read.Transition.StateBefore, pool_read.Transition.StateAfter);
        list->ResourceBarrier(1, &pool_read);
    }
    for (auto &t : b)
        std::swap(t.Transition.StateBefore, t.Transition.StateAfter);
    list->ResourceBarrier(kCascades, b);
    reading_ = true;
    std::memcpy(info_values_ + r * kInfoStride, &info, sizeof info);
    draws_ += draws;
    placed_ += placed;
    if (++jobs_ % kLogJobs == 0 && log) {
        fprintf(log, "sun: shadow maps: %llu jobs; the last %llu drew %.0f parts and %.0f placements a job on average (%zu placements sent)\n",
                static_cast<unsigned long long>(jobs_), static_cast<unsigned long long>(kLogJobs), double(draws_) / kLogJobs,
                double(placed_) / kLogJobs, count);
        fflush(log);
        draws_ = placed_ = 0;
    }
    return info_->GetGPUVirtualAddress() + r * kInfoStride;
}
}
