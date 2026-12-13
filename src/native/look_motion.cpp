#include "look_motion.hpp"
#include "pipeline.hpp"
#include "xi.hpp"
// look_motion.hlsl's programs, compiled by the build (src/d3d8/CMakeLists.txt)
#include "kMotionVsFull.h"
#include "kMotionPsCamera.h"
#include "kMotionVsReplay.h"
#include "kMotionPsReplay.h"
#include "kMotionVsRings.h"
#include "kMotionPsRings.h"
#include "kMotionPsView.h"
#include "kMotionCsStats.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace xi12::native {
namespace {
using Microsoft::WRL::ComPtr;
using namespace DirectX;
constexpr unsigned stride = 1 + MotionStats::measures + MotionStats::measures * MotionStats::bins;   // per kind and class
constexpr unsigned totals_count = MotionKinds * MotionStats::classes * stride + 1;   // and the pixels left out at the edge

bool buffer(ID3D12Device *dev, UINT64 bytes, D3D12_HEAP_TYPE heap_type, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state,
            ComPtr<ID3D12Resource> &out) {
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = heap_type;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = bytes; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; d.Flags = flags;
    return SUCCEEDED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&out)));
}
struct DrawConstants { XMFLOAT4X4 clip, previous_clip; float draw[4]; };
bool same_constants(const MotionDraw &a, const MotionDraw &b) {
    return a.kind == b.kind && a.bias == b.bias && a.cut == b.cut && !memcmp(&a.world, &b.world, sizeof a.world) &&
           !memcmp(&a.previous_world, &b.previous_world, sizeof a.world);
}
}

MotionSink::Shown &MotionSink::piece(uint64_t key, uint64_t generation, const void *asset, unsigned pose, const XMFLOAT4X4 &world) {
    Shown &s = shown[key];
    if (s.frame != frame) {
        s.before = s.frame + 1 == frame && s.generation == generation;
        s.before_asset = s.asset; s.before_pose = s.pose; s.before_world = s.world;
        s.generation = generation; s.frame = frame; s.asset = asset; s.pose = pose; s.world = world;
    }
    return s;
}
void MotionSink::moving(const XMFLOAT4X4 &now) {
    if (moving_frame == frame) return;
    moving_ready = moving_frame + 1 == frame;
    moving_still = moving_ready && !memcmp(&now, &moving_now, sizeof now);   // at rest: a piece's world is exactly its last
    if (moving_ready && !moving_still) XMStoreFloat4x4(&moving_step, XMMatrixInverse(nullptr, XMLoadFloat4x4(&now)) * XMLoadFloat4x4(&moving_now));
    moving_travel = moving_ready ? std::sqrt((now._41 - moving_now._41) * (now._41 - moving_now._41) +
        (now._42 - moving_now._42) * (now._42 - moving_now._42) + (now._43 - moving_now._43) * (now._43 - moving_now._43)) : 0.f;
    moving_now = now; moving_frame = frame;
}
void MotionSink::forget(const void *owner) {
    for (auto *list : {&draws, &rings})
        list->erase(std::remove_if(list->begin(), list->end(), [&](const MotionDraw &d) { return d.owner == owner; }), list->end());
}
void MotionSink::begin(uint64_t f) {
    frame = f; draws.clear(); rings.clear(); ring_pixels = 0; ring_samples = 0;
    bodies = bodies_moved = bodies_unseen = bodies_cpu = 0;
    if (f % 600 == 0)   // pieces not shown for a while hold nothing a later frame can use
        for (auto i = shown.begin(); i != shown.end();) i = i->second.frame + 2 < f ? shown.erase(i) : std::next(i);
}

bool LookMotion::init(Renderer &r) {
    r_ = &r;
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 5, 0, 0, 0};
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_DESCRIPTOR_RANGE cut_range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 5, 0, 0};
    D3D12_DESCRIPTOR_RANGE cut_sampler_range{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, 1, 0, 0};
    D3D12_ROOT_PARAMETER params[5]{};
    params[0].ParameterType = params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[1].Descriptor.ShaderRegister = 1;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable = {1, &range};
    params[3].ParameterType = params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[3].DescriptorTable = {1, &cut_range};
    params[4].DescriptorTable = {1, &cut_sampler_range};
    params[3].ShaderVisibility = params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    ComPtr<ID3DBlob> blob, error;
    auto root = [&](const D3D12_ROOT_SIGNATURE_DESC &desc, ComPtr<ID3D12RootSignature> &out) {
        blob.Reset(); error.Reset();
        return SUCCEEDED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) &&
               SUCCEEDED(r.dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&out)));
    };
    const D3D12_ROOT_SIGNATURE_DESC graphics{5, params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    D3D12_ROOT_PARAMETER compute_params[3]{params[0], params[2], {}};
    compute_params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    const D3D12_ROOT_SIGNATURE_DESC compute{3, compute_params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    if (!root(graphics, root_) || !root(compute, stats_root_)) { log("native: motion root signatures failed"); return false; }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
    p.pRootSignature = root_.Get();
    p.VS = {kMotionVsFull, sizeof kMotionVsFull};
    p.PS = {kMotionPsCamera, sizeof kMotionPsCamera};
    p.SampleMask = UINT_MAX;
    p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;   // back faces lie behind the visible surface and fail its test
    p.RasterizerState.DepthClipEnable = TRUE;
    p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    p.SampleDesc.Count = 1;
    p.NumRenderTargets = 3;
    p.RTVFormats[0] = DXGI_FORMAT_R16G16_FLOAT;
    p.RTVFormats[1] = DXGI_FORMAT_R8_UNORM;
    p.RTVFormats[2] = DXGI_FORMAT_R32_FLOAT;
    for (unsigned i = 0; i < 3; ++i) p.BlendState.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    p.BlendState.IndependentBlendEnable = TRUE;
    bool ok = SUCCEEDED(r.dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&camera_pso_)));
    // Positions now and before; a cut-out's vertex colour and texture coordinates from the scenery attribute stream
    // (the scenery pipeline's own offsets, scenery_renderer.cpp SceneryRenderer::state).
    const D3D12_INPUT_ELEMENT_DESC layout[4]{
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"PREVIOUS", 0, DXGI_FORMAT_R32G32B32_FLOAT, 1, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 2, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 2, 28, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    p.VS = {kMotionVsReplay, sizeof kMotionVsReplay};
    p.PS = {kMotionPsReplay, sizeof kMotionPsReplay};
    p.InputLayout = {layout, 4};
    p.BlendState.RenderTarget[2].RenderTargetWriteMask = 0;   // the depth copy stays the camera pass's
    ok = ok && SUCCEEDED(r.dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&replay_pso_)));
    // The rings' mask: colour and the body's depth, the nearest outlined body kept (a depth test of its own).
    p.VS = {kMotionVsRings, sizeof kMotionVsRings};
    p.PS = {kMotionPsRings, sizeof kMotionPsRings};
    p.NumRenderTargets = 2;
    p.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    p.RTVFormats[1] = DXGI_FORMAT_R32G32_FLOAT;
    p.RTVFormats[2] = DXGI_FORMAT_UNKNOWN;
    p.BlendState.RenderTarget[1].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    p.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    p.DepthStencilState.DepthEnable = TRUE;
    p.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    p.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    ok = ok && SUCCEEDED(r.dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&rings_pso_)));
    p.DSVFormat = DXGI_FORMAT_UNKNOWN;
    p.DepthStencilState = {};
    p.VS = {kMotionVsFull, sizeof kMotionVsFull};
    p.PS = {kMotionPsView, sizeof kMotionPsView};
    p.InputLayout = {};
    p.NumRenderTargets = 1;
    p.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
    p.RTVFormats[1] = DXGI_FORMAT_UNKNOWN;
    p.BlendState.IndependentBlendEnable = FALSE;
    ok = ok && SUCCEEDED(r.dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&view_pso_)));
    D3D12_COMPUTE_PIPELINE_STATE_DESC c{};
    c.pRootSignature = stats_root_.Get();
    c.CS = {kMotionCsStats, sizeof kMotionCsStats};
    ok = ok && SUCCEEDED(r.dev->CreateComputePipelineState(&c, IID_PPV_ARGS(&stats_pso_)));
    if (!ok) { log("native: motion passes could not be built"); shutdown(); return false; }
    return true;
}

void LookMotion::shutdown() {
    if (!r_) return;
    release();
    const auto later = [&](auto &object) { if (object) r_->release_later(object.Detach()); };
    later(camera_pso_); later(replay_pso_); later(view_pso_); later(stats_pso_); later(rings_pso_); later(root_); later(stats_root_);
}
void LookMotion::release() {
    if (!r_) return;
    drop(motion_); drop(kind_); drop(depth_); drop(view_); drop(kept_picture_); release_rings(); kept_ = false;
    if (totals_) r_->release_later(totals_.Detach());
    for (auto &p : pending_) r_->release_later(p.readback.Detach());
    for (auto &s : spare_readbacks_) r_->release_later(s.Detach());
    pending_.clear(); spare_readbacks_.clear(); totals_state_ = D3D12_RESOURCE_STATE_COMMON;
}

bool LookMotion::make(Picture &p, UINT w, UINT h, DXGI_FORMAT format, DXGI_FORMAT srv_format, bool target) {
    drop(p);
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = format; d.SampleDesc.Count = 1;
    d.Flags = target ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE;
    D3D12_CLEAR_VALUE clear{}; clear.Format = format;
    p.state = target ? D3D12_RESOURCE_STATE_RENDER_TARGET : D3D12_RESOURCE_STATE_COPY_DEST;
    if (FAILED(r_->dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, p.state, target ? &clear : nullptr, IID_PPV_ARGS(&p.res)))) {
        log("native: motion picture %ux%u (format %d) could not be made", w, h, int(format));
        return false;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC s{};
    s.Format = srv_format; s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; s.Texture2D.MipLevels = 1;
    p.srv = r_->srv_cpu.alloc();
    r_->dev->CreateShaderResourceView(p.res.Get(), &s, r_->srv_cpu.at(p.srv));
    if (target) { p.rtv = r_->rtv_cpu.alloc(); r_->dev->CreateRenderTargetView(p.res.Get(), nullptr, r_->rtv_cpu.at(p.rtv)); }
    p.width = w; p.height = h; p.format = format;
    return true;
}
void LookMotion::drop(Picture &p) {
    // The helper's goes back as it was taken (flat lets one go after a frame that was not handed over, or that the
    // outlines read after the hand-off, and may take the same one again).
    if (p.shared) r_->transition(p.res.Get(), p.state, D3D12_RESOURCE_STATE_COMMON);
    if (p.res) r_->release_later(p.res.Detach());
    if (p.srv != UINT_MAX) r_->srv_cpu.release(p.srv);
    if (p.rtv != UINT_MAX) r_->rtv_cpu.release(p.rtv);
    p = {};
}
void LookMotion::read(Picture &p) {
    r_->transition(p.res.Get(), p.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

bool LookMotion::size(UINT w, UINT h, bool &made, ID3D12Resource *motion, ID3D12Resource *depth) {
    made = !kind_.res || kind_.width != w || kind_.height != h;
    if (made) {
        kept_ = false;
        if (!make(kind_, w, h, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM, true)) return false;
    }
    if (motion && depth)   // in place: the helper's pair (a new generation's when it changed; every pixel is drawn each frame)
        return (motion_.res.Get() == motion || take(motion_, motion, w, h, DXGI_FORMAT_R16G16_FLOAT)) &&
               (depth_.res.Get() == depth || take(depth_, depth, w, h, DXGI_FORMAT_R32_FLOAT));
    if (!made && motion_.res && !motion_.shared && depth_.res && !depth_.shared) return true;
    return make(motion_, w, h, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16_FLOAT, true) &&
           make(depth_, w, h, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT, true);
}
bool LookMotion::take(Picture &p, ID3D12Resource *res, UINT w, UINT h, DXGI_FORMAT format) {
    drop(p);
    const D3D12_RESOURCE_DESC d = res->GetDesc();
    if (d.Width != w || d.Height != h || d.Format != format || !(d.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) return false;
    p.res = res;
    p.state = D3D12_RESOURCE_STATE_COMMON;   // (as the link made it, and as each hand-off leaves it)
    D3D12_SHADER_RESOURCE_VIEW_DESC s{};
    s.Format = format; s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; s.Texture2D.MipLevels = 1;
    p.srv = r_->srv_cpu.alloc();
    r_->dev->CreateShaderResourceView(res, &s, r_->srv_cpu.at(p.srv));
    p.rtv = r_->rtv_cpu.alloc();
    r_->dev->CreateRenderTargetView(res, nullptr, r_->rtv_cpu.at(p.rtv));
    p.width = w; p.height = h; p.format = format; p.shared = true;
    return true;
}
bool LookMotion::hand_over() {
    if (!motion_.shared || !depth_.shared) return false;
    r_->transition(motion_.res.Get(), motion_.state, D3D12_RESOURCE_STATE_COMMON);
    r_->transition(depth_.res.Get(), depth_.state, D3D12_RESOURCE_STATE_COMMON);
    return true;
}

bool LookMotion::prepare(const MotionFrame &f, const std::vector<MotionDraw> &draws, const XMFLOAT4X4 &vp, const XMFLOAT4X4 &previous_vp,
                         const D3D12_SAMPLER_DESC (&cut_samplers)[2]) {
    // The descriptor tables first (a full table ring waits for the GPU), one per distinct cut-out texture.
    no_texture_ = r_->gpu_srv_table(&r_->null_srv_2d, 1);
    draw_textures_.assign(draws.size(), no_texture_);
    bool cuts = false;
    SIZE_T last = 0; D3D12_GPU_DESCRIPTOR_HANDLE last_table = no_texture_;
    for (size_t i = 0; i < draws.size(); ++i) {
        if (draws[i].cut != 1 || !draws[i].texture.ptr) continue;
        cuts = true;
        if (draws[i].texture.ptr != last) { last = draws[i].texture.ptr; last_table = r_->gpu_srv_table(&draws[i].texture, 1); }
        draw_textures_[i] = last_table;
    }
    cut_samplers_[0] = cut_samplers_[1] = {};
    if (cuts) for (int c = 0; c < 2; ++c) cut_samplers_[c] = r_->gpu_sampler_table(&cut_samplers[c], 1);
    else { D3D12_SAMPLER_DESC plain{}; plain.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT; plain.AddressU = plain.AddressV = plain.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
           plain.MaxLOD = D3D12_FLOAT32_MAX; cut_samplers_[0] = cut_samplers_[1] = r_->gpu_sampler_table(&plain, 1); }
    size_t blocks = 0;
    for (size_t i = 0; i < draws.size(); ++i) blocks += !i || !same_constants(draws[i], draws[i - 1]);
    const auto up = r_->upload(256 * (2 + blocks), 256);   // the frame, a block of zeros (no attributes), the draws
    if (!up.cpu) return false;
    memset(up.cpu + 256 * (1 + blocks), 0, 256);
    no_attributes_ = {up.gpu + 256 * (1 + blocks), 256, 0};
    memcpy(up.cpu, &f, sizeof f);
    frame_constants_ = up.gpu; frame_ = f;
    draw_constants_.resize(draws.size());
    const auto clip_now = XMLoadFloat4x4(&vp), clip_before = XMLoadFloat4x4(&previous_vp);
    size_t at = 0;
    for (size_t i = 0; i < draws.size(); ++i) {
        const auto &d = draws[i];
        if (!i || !same_constants(d, draws[i - 1])) {
            DrawConstants c{};
            XMStoreFloat4x4(&c.clip, XMLoadFloat4x4(&d.world) * clip_now);
            XMStoreFloat4x4(&c.previous_clip, XMLoadFloat4x4(&d.previous_world) * clip_before);
            c.draw[0] = float(d.kind) / 255.f; c.draw[1] = d.bias; c.draw[2] = d.cut == 1 && !d.texture.ptr ? 0.f : float(d.cut);
            memcpy(up.cpu + 256 * ++at, &c, sizeof c);
        }
        draw_constants_[i] = up.gpu + 256 * at;
    }
    return true;
}

void LookMotion::bind(D3D12_GPU_VIRTUAL_ADDRESS frame, const D3D12_CPU_DESCRIPTOR_HANDLE (&table)[5], UINT w, UINT h) {
    auto *l = r_->list;
    l->SetGraphicsRootSignature(root_.Get());
    l->SetGraphicsRootConstantBufferView(0, frame);
    l->SetGraphicsRootConstantBufferView(1, frame);   // replaced per draw by the replay
    l->SetGraphicsRootDescriptorTable(2, r_->gpu_srv_table(table, 5));
    const D3D12_VIEWPORT viewport{0, 0, float(w), float(h), 0, 1};
    const D3D12_RECT scissor{0, 0, LONG(w), LONG(h)};
    l->RSSetViewports(1, &viewport);
    l->RSSetScissorRects(1, &scissor);
    l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

void LookMotion::camera(D3D12_CPU_DESCRIPTOR_HANDLE depth) {
    for (Picture *p : {&motion_, &kind_, &depth_}) r_->transition(p->res.Get(), p->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const D3D12_CPU_DESCRIPTOR_HANDLE targets[3]{r_->rtv_cpu.at(motion_.rtv), r_->rtv_cpu.at(kind_.rtv), r_->rtv_cpu.at(depth_.rtv)};
    r_->list->OMSetRenderTargets(3, targets, FALSE, nullptr);
    const D3D12_CPU_DESCRIPTOR_HANDLE table[5]{depth, r_->null_srv_2d, r_->null_srv_2d, r_->null_srv_2d, r_->null_srv_2d};
    bind(frame_constants_, table, motion_.width, motion_.height);
    r_->list->SetPipelineState(camera_pso_.Get());
    r_->list->DrawInstanced(3, 1, 0, 0);
}

size_t LookMotion::replay(const std::vector<MotionDraw> &draws) {
    auto *l = r_->list;
    l->SetPipelineState(replay_pso_.Get());
    D3D12_GPU_VIRTUAL_ADDRESS bound = 0;
    D3D12_GPU_DESCRIPTOR_HANDLE texture{}, sampler{};
    D3D_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    for (size_t i = 0; i < draws.size(); ++i) {
        const auto &d = draws[i];
        if (draw_constants_[i] != bound) { bound = draw_constants_[i]; l->SetGraphicsRootConstantBufferView(1, bound); }
        if (draw_textures_[i].ptr != texture.ptr) { texture = draw_textures_[i]; l->SetGraphicsRootDescriptorTable(3, texture); }
        if (cut_samplers_[d.clamp ? 1 : 0].ptr != sampler.ptr) { sampler = cut_samplers_[d.clamp ? 1 : 0]; l->SetGraphicsRootDescriptorTable(4, sampler); }
        if (d.topology != topology) { topology = d.topology; l->IASetPrimitiveTopology(topology); }
        const D3D12_VERTEX_BUFFER_VIEW streams[3]{d.current, d.previous, d.attributes.BufferLocation ? d.attributes : no_attributes_};
        l->IASetVertexBuffers(0, 3, streams);
        l->IASetIndexBuffer(&d.indices);
        l->DrawIndexedInstanced(d.count, 1, d.first, 0, 0);
    }
    return draws.size();
}

bool LookMotion::rings(const std::vector<MotionDraw> &draws, const XMFLOAT4X4 &vp, D3D12_CPU_DESCRIPTOR_HANDLE depth,
                       UINT w, UINT h) {
    if (draws.empty() || !rings_pso_ || !w || !h) return false;
    if (!rings_.res || rings_.width != w || rings_.height != h) {
        release_rings();
        if (!make(rings_, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, true) ||
            !make(rings_depth_, w, h, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, true)) { release_rings(); return false; }
        D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = DXGI_FORMAT_D32_FLOAT; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        D3D12_CLEAR_VALUE cleared{}; cleared.Format = DXGI_FORMAT_D32_FLOAT; cleared.DepthStencil.Depth = 1;
        if (FAILED(r_->dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_DEPTH_WRITE, &cleared, IID_PPV_ARGS(&rings_z_)))) {
            log("native: outlines: the rings' depth %ux%u could not be made", w, h);
            release_rings(); return false;
        }
        rings_dsv_ = r_->dsv_cpu.alloc();
        r_->dev->CreateDepthStencilView(rings_z_.Get(), nullptr, r_->dsv_cpu.at(rings_dsv_));
    }
    // Uploads first (one may submit the list): this frame's constants with the window's size in jitter.zw (the kept
    // picture's shift, which the rings do not read: look_motion.hlsl vs_rings), then a block per run of surfaces with the
    // same body (its colour, bias and number: 1, 2, ... in draw order, so a ring is kept off its own body only).
    const auto same = [&](size_t i) { return i && draws[i].owner == draws[i - 1].owner && draws[i].ring == draws[i - 1].ring && draws[i].bias == draws[i - 1].bias; };
    size_t blocks = 0;
    for (size_t i = 0; i < draws.size(); ++i) blocks += !same(i);
    const auto up = r_->upload(256 * (1 + blocks), 256);
    if (!up.cpu) return false;
    MotionFrame f = frame_;
    f.jitter[2] = float(w); f.jitter[3] = float(h);
    memcpy(up.cpu, &f, sizeof f);
    std::vector<D3D12_GPU_VIRTUAL_ADDRESS> constants(draws.size());
    const auto clip = XMLoadFloat4x4(&vp);
    for (size_t i = 0, at = 1; i < draws.size(); ++i) {
        const auto &d = draws[i];
        if (same(i)) { constants[i] = constants[i - 1]; continue; }
        DrawConstants c{};
        XMStoreFloat4x4(&c.clip, XMLoadFloat4x4(&d.world) * clip);
        c.previous_clip = c.clip;
        c.draw[0] = float(d.ring & 0xFFFFFF); c.draw[1] = d.bias; c.draw[2] = float(d.ring >> 24) / 255.f; c.draw[3] = float(at);   // (ps_rings)
        memcpy(up.cpu + 256 * at, &c, sizeof c);
        constants[i] = up.gpu + 256 * at++;
    }
    auto *l = r_->list;
    r_->ensure_open();
    for (Picture *p : {&rings_, &rings_depth_}) r_->transition(p->res.Get(), p->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const D3D12_CPU_DESCRIPTOR_HANDLE targets[2]{r_->rtv_cpu.at(rings_.rtv), r_->rtv_cpu.at(rings_depth_.rtv)};
    const D3D12_CPU_DESCRIPTOR_HANDLE z = r_->dsv_cpu.at(rings_dsv_);
    const float none[4]{};
    for (const auto &t : targets) l->ClearRenderTargetView(t, none, 0, nullptr);
    l->ClearDepthStencilView(z, D3D12_CLEAR_FLAG_DEPTH, 1.f, 0, 0, nullptr);
    l->OMSetRenderTargets(2, targets, FALSE, &z);
    const D3D12_CPU_DESCRIPTOR_HANDLE table[5]{depth, r_->null_srv_2d, r_->null_srv_2d, r_->null_srv_2d, r_->null_srv_2d};
    bind(up.gpu, table, w, h);
    l->SetGraphicsRootDescriptorTable(3, no_texture_);
    l->SetGraphicsRootDescriptorTable(4, cut_samplers_[0]);
    l->SetPipelineState(rings_pso_.Get());
    D3D_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    D3D12_GPU_VIRTUAL_ADDRESS bound = 0;
    for (size_t i = 0; i < draws.size(); ++i) {
        const auto &d = draws[i];
        if (constants[i] != bound) { bound = constants[i]; l->SetGraphicsRootConstantBufferView(1, bound); }
        if (d.topology != topology) { topology = d.topology; l->IASetPrimitiveTopology(topology); }
        const D3D12_VERTEX_BUFFER_VIEW streams[3]{d.current, d.current, no_attributes_};
        l->IASetVertexBuffers(0, 3, streams);
        l->IASetIndexBuffer(&d.indices);
        l->DrawIndexedInstanced(d.count, 1, d.first, 0, 0);
    }
    return true;
}
void LookMotion::release_rings() {
    drop(rings_); drop(rings_depth_);
    if (rings_z_) r_->release_later(rings_z_.Detach());
    if (rings_dsv_ != UINT_MAX) { r_->dsv_cpu.release(rings_dsv_); rings_dsv_ = UINT_MAX; }
}

D3D12_CPU_DESCRIPTOR_HANDLE LookMotion::view(const MotionFrame &f, D3D12_CPU_DESCRIPTOR_HANDLE world) {
    const UINT w = UINT(f.size[0]), h = UINT(f.size[1]);
    if ((view_.width != w || view_.height != h || !view_.res) && !make(view_, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, true))
        return world;
    const auto constants = r_->upload(sizeof f, 256);
    if (!constants.cpu) return world;
    memcpy(constants.cpu, &f, sizeof f);
    r_->ensure_open();   // the upload may have submitted the list
    for (Picture *p : {&motion_, &kind_, &depth_}) if (p->res) read(*p);
    if (kept_) read(kept_picture_);
    r_->transition(view_.res.Get(), view_.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto target = r_->rtv_cpu.at(view_.rtv);
    r_->list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    const D3D12_CPU_DESCRIPTOR_HANDLE table[5]{srv_or_null(depth_), srv_or_null(motion_), srv_or_null(kind_), world,
                                              kept_ ? srv(kept_picture_) : r_->null_srv_2d};
    bind(constants.gpu, table, w, h);
    r_->list->SetPipelineState(view_pso_.Get());
    r_->list->DrawInstanced(3, 1, 0, 0);
    read(view_);
    return srv(view_);
}

bool LookMotion::keep(ID3D12Resource *world, D3D12_RESOURCE_STATES &state, DXGI_FORMAT srv_format, const float (&jitter)[2]) {
    const auto d = world->GetDesc();
    if ((!kept_picture_.res || kept_picture_.width != d.Width || kept_picture_.height != d.Height || kept_picture_.format != d.Format) &&
        !make(kept_picture_, UINT(d.Width), d.Height, d.Format, srv_format, false)) { kept_ = false; return false; }
    r_->transition(world, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    r_->transition(kept_picture_.res.Get(), kept_picture_.state, D3D12_RESOURCE_STATE_COPY_DEST);
    r_->list->CopyResource(kept_picture_.res.Get(), world);
    read(kept_picture_);
    kept_ = true;
    kept_jitter_[0] = jitter[0]; kept_jitter_[1] = jitter[1];
    return true;
}

bool LookMotion::measure(const MotionFrame &f, D3D12_CPU_DESCRIPTOR_HANDLE world) {
    if (!kept_ || !motion_.res) return false;
    const UINT64 bytes = totals_count * 4;
    if (!totals_ && !buffer(r_->dev, bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                            D3D12_RESOURCE_STATE_COMMON, totals_)) return false;
    ComPtr<ID3D12Resource> readback;
    if (!spare_readbacks_.empty()) { readback = std::move(spare_readbacks_.back()); spare_readbacks_.pop_back(); }
    else if (!buffer(r_->dev, bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, readback)) return false;
    const auto zeros = r_->upload(bytes, 16), constants = r_->upload(sizeof f, 256);
    if (!zeros.cpu || !constants.cpu) { spare_readbacks_.push_back(std::move(readback)); return false; }
    memset(zeros.cpu, 0, size_t(bytes));
    memcpy(constants.cpu, &f, sizeof f);
    r_->ensure_open();   // the uploads may have submitted the list
    auto *l = r_->list;
    r_->transition(totals_.Get(), totals_state_, D3D12_RESOURCE_STATE_COPY_DEST);
    l->CopyBufferRegion(totals_.Get(), 0, zeros.res, zeros.offset, bytes);
    r_->transition(totals_.Get(), totals_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    read(motion_); read(kind_); read(depth_); read(kept_picture_);
    l->SetComputeRootSignature(stats_root_.Get());
    l->SetPipelineState(stats_pso_.Get());
    l->SetComputeRootConstantBufferView(0, constants.gpu);
    const D3D12_CPU_DESCRIPTOR_HANDLE table[5]{srv(depth_), srv(motion_), srv(kind_), world, srv(kept_picture_)};
    l->SetComputeRootDescriptorTable(1, r_->gpu_srv_table(table, 5));
    l->SetComputeRootUnorderedAccessView(2, totals_->GetGPUVirtualAddress());
    const UINT w = UINT(f.size[0]), h = UINT(f.size[1]);
    l->Dispatch(((w + 1) / 2 + 15) / 16, ((h + 1) / 2 + 15) / 16, 1);
    r_->transition(totals_.Get(), totals_state_, D3D12_RESOURCE_STATE_COPY_SOURCE);
    l->CopyBufferRegion(readback.Get(), 0, totals_.Get(), 0, bytes);
    pending_.push_back({std::move(readback), r_->pending_value()});
    return true;
}

void LookMotion::collect(MotionStats &t) {
    if (!r_ || pending_.empty()) return;
    const uint64_t done = r_->completed();
    for (auto i = pending_.begin(); i != pending_.end();) {
        if (i->fence > done) { ++i; continue; }
        const D3D12_RANGE range{0, totals_count * 4}, none{};
        void *p = nullptr;
        if (SUCCEEDED(i->readback->Map(0, &range, &p))) {
            const auto *v = static_cast<const uint32_t *>(p);
            ++t.frames;
            for (unsigned k = 0; k < MotionKinds; ++k)
                for (unsigned c = 0; c < MotionStats::classes; ++c) {
                    const uint32_t *base = v + (k * MotionStats::classes + c) * stride;
                    t.pixels[k][c] += base[0];
                    for (unsigned m = 0; m < MotionStats::measures; ++m) {
                        t.sum[m][k][c] += base[1 + m];
                        for (unsigned b = 0; b < MotionStats::bins; ++b)
                            t.histogram[m][k][c][b] += base[1 + MotionStats::measures + m * MotionStats::bins + b];
                    }
                }
            t.skipped += v[totals_count - 1];
            i->readback->Unmap(0, &none);
        }
        spare_readbacks_.push_back(std::move(i->readback));
        i = pending_.erase(i);
    }
}
}
