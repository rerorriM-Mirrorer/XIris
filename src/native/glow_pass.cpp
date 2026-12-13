#include "glow_pass.hpp"
#include "pipeline.hpp"
#include "xi.hpp"
#include <cstring>
#include <d3dcompiler.h>

namespace xi12::native {
namespace {
using Microsoft::WRL::ComPtr;
constexpr char shader[] = R"(
struct Copy { float2 shift; float2 pad; float4 colour; };
cbuffer C : register(b0) { float2 size; float2 ratio; float body_alpha; uint count; float2 lens; Copy copies[16]; };
Texture2D<float4> body : register(t0);
Texture2D<float4> shrunk : register(t1);
Texture2DArray<float> depth : register(t2);   // the view's, the body in it (lens.y 0: none)
Texture2D<float4> whole : register(t3);       // the body's picture with its thin holes filled (ps_fill)
SamplerState lin : register(s0);
)" XI12_HLSL_WHOLE_PICTURE R"(// Every pixel of the body's picture weighed by its part under this one, the empty (black) picture beside it too: as in the
// game, an edge goes dark as it thins out, which keeps a copy's faint rim from lying as a bright haze around the body.
float4 ps_shrink(float4 pos : SV_Position) : SV_Target {
    const float2 from = (pos.xy - 0.5) * ratio, to = from + ratio;
    float4 sum = 0;
    [loop] for (int y = int(from.y); y < int(ceil(to.y)); ++y)
    [loop] for (int x = int(from.x); x < int(ceil(to.x)); ++x) {
        const float2 part = min(float2(x, y) + 1, to) - max(float2(x, y), from);
        sum += body.Load(int3(x, y, 0)) * (part.x * part.y);
    }
    return sum / (ratio.x * ratio.y);
}
float distance_at(int2 p) { return lens.y / (depth.Load(int4(p, 0, 0)) - lens.x); }
// Half the widest thin thing (a grass blade) passed over, in pixels: three on the game's screen.
float reach() { return 3 * size.y / 768; }
// The view's distance at `p` with thin things nearer passed over, what lies farther on both sides of them across or down:
// the glow lies over a grass blade, as the game's does, and only something broad (a character) hides it.
float behind_thin(int2 p) {
    const int r = int(reach());
    const float here = distance_at(p);
    return max(here, max(min(distance_at(p + int2(r, 0)), distance_at(p - int2(r, 0))),
                         min(distance_at(p + int2(0, r)), distance_at(p - int2(0, r)))));
}
// How much of a copy shows at a pixel `here` away: none where that is nearer than the part of the body the copy shows there
// (another character in front), softly, so it still runs out over the ground the body stands on.
float shows(float2 from, float here) {
    static const float2 around[5] = {{0, 0}, {1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    [loop] for (uint n = 0; n < 5; ++n) {
        const int2 p = int2(from + around[n] * ratio);
        if (body.Load(int3(p, 0)).a > 0) {
            const float there = distance_at(p);
            return 1 - saturate((there - here - 0.05) / (0.1 + 0.01 * there));
        }
    }
    return 1;
}
// The body's picture with the thin holes filled that something nearer leaves in it (grass before its legs): there the body
// from both sides of the hole. The copies and the solid backing are taken from it: crisp, they would repeat the grass's
// shape all around the body, plain to see over dark ground (the game's coarse copies blurred such holes away). A gap the
// body really has shows what is behind it, farther, and stays.
float4 ps_fill(float4 pos : SV_Position) : SV_Target {
    const float4 s = body.Load(int3(pos.xy, 0));
    if (s.a >= 1 || lens.y == 0) return s;
    static const float2 ways[2] = {{1, 0}, {0, 1}};
    [loop] for (uint n = 0; n < 2; ++n) {
        const int2 d = int2(ways[n] * reach());
        const float4 one = body.Load(int3(int2(pos.xy) + d, 0)), other = body.Load(int3(int2(pos.xy) - d, 0));
        if (one.a > 96.0 / 255 && other.a > 96.0 / 255 &&
            min(distance_at(int2(pos.xy) + d), distance_at(int2(pos.xy) - d)) - distance_at(int2(pos.xy)) > 0.05)
            return s + (one + other) * 0.5 * (1 - s.a);
    }
    return s;
}
// The body alone, where it is solid (the glow's own test).
float4 ps_solid(float4 pos : SV_Position) : SV_Target {
    const float4 b = body.Load(int3(pos.xy, 0));
    if (b.a <= 96.0 / 255) discard;
    return float4(b.rgb, 1);
}
struct Glow { float4 colour : SV_Target0; float4 term : SV_Target1; };
Glow glow(float4 pos) {
    const float2 uv = pos.xy / size;
    const float4 b = body.Load(int3(pos.xy, 0));
    const float4 back = shrunk.SampleLevel(lin, uv, 0);
    const float edge = max(fwidth(back.a), 1.0 / 1024);
    float3 c = 0;        // what lies over the picture so far, and how much of the picture still shows
    float through = 1;
    if (b.a <= 96.0 / 255) {
        const float here = lens.y != 0 ? behind_thin(int2(pos.xy)) : 0;
        [loop] for (uint i = 0; i < count; ++i) {
            const float4 s = whole.SampleLevel(lin, uv - copies[i].shift, 0);
            float a = saturate(4 * s.a * copies[i].colour.a);
            [branch] if (a > 0 && lens.y != 0) a *= shows(pos.xy - copies[i].shift * size, here);
            c = lerp(c, saturate(2 * copies[i].colour.rgb * s.rgb), a);
            through *= 1 - a;
        }
        // The game's solid backing reaches a little past the body: the thin dark line between the body and its ring. (The
        // game cuts it hard, which is the blocky edge; here the cut is one pixel soft.)
        float solid = saturate((back.a - 96.0 / 255) / edge + 0.5);
        [branch] if (solid > 0 && lens.y != 0) solid *= shows(pos.xy, here);
        c = lerp(c, back.rgb, solid);
        through *= 1 - solid;
    }
    // The picture's sun share under the copies goes as the picture does. The body wrote its own, which its glow is behind.
    const float covered = (1 - through) * (1 - b.a);
    // The game's two last draws: the body's picture as it is where its alpha passes the test, then blended by it.
    if (b.a > 96.0 / 255) { c = b.rgb; through = 0; }
    const float over = saturate(b.a * body_alpha);
    c = lerp(c, b.rgb, over); through *= 1 - over;
    if (through >= 1) discard;
    Glow o;
    o.colour = float4(c, 1 - through);
    o.term = float4(0, 0, 0, covered);
    return o;
}
Glow ps_glow_term(float4 pos : SV_Position) { return glow(pos); }
float4 ps_glow(float4 pos : SV_Position) : SV_Target { return glow(pos).colour; }
)";
}

struct GlowPass::Constants { float size[2], ratio[2], body_alpha; uint32_t count; float lens[2]; GlowCopy copies[kGlowCopies]; };

bool GlowPass::ready(Renderer &r, DXGI_FORMAT format) {
    if (failed_) return false;
    r_ = &r;
    if (!root_) {
        static_assert(sizeof(GlowCopy) == 32 && kGlowCopies == 16, "the shader's constants");
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 4, 0, 0, 0};
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {1, &range};
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC sampler{};   // nothing past the picture's edge: a copy ends there, as the game's quad does
        sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC desc{2, params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ComPtr<ID3DBlob> blob, error;
        depth_srv_ = r.srv_cpu.alloc();
        failed_ = depth_srv_ == UINT_MAX || FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) ||
                  FAILED(r.dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_)));
    }
    failed_ = failed_ || !pipeline("ps_shrink", DXGI_FORMAT_B8G8R8A8_UNORM, false) || !pipeline("ps_fill", DXGI_FORMAT_B8G8R8A8_UNORM, false) ||
              !pipeline("ps_glow", format, false) || !pipeline("ps_glow", format, true) || !pipeline("ps_solid", format, false);
    if (failed_) log("native: the body glow could not be built; glowing bodies stay on the game's drawing");
    return !failed_;
}

ID3D12PipelineState *GlowPass::pipeline(const char *entry, DXGI_FORMAT format, bool term) {
    for (const auto &p : pipelines_)
        if (!strcmp(p.entry, entry) && p.format == format && p.term == term) return p.state.Get();
    ComPtr<ID3DBlob> vs, ps;
    const auto compile = [&](const char *name, const char *target, ComPtr<ID3DBlob> &out) {   // through the shader cache
        if ((out = r_->shaders->compile(std::string(shader, sizeof shader - 1), name, target, nullptr, D3DCOMPILE_OPTIMIZATION_LEVEL3)))
            return true;
        log("native: body glow shader %s failed (the compile line before)", name);
        return false;
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
    p.pRootSignature = root_.Get();
    p.SampleMask = UINT_MAX;
    p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    p.RasterizerState.DepthClipEnable = TRUE;
    p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    p.SampleDesc.Count = 1;
    p.NumRenderTargets = term ? 2 : 1;
    p.RTVFormats[0] = format;
    if (term) p.RTVFormats[1] = DXGI_FORMAT_R8G8B8A8_UNORM;   // the sun share (pipeline.cpp, FFVS_SUN_TERM)
    p.BlendState.IndependentBlendEnable = TRUE;
    const bool glow = !strcmp(entry, "ps_glow");
    for (unsigned i = 0; i < p.NumRenderTargets; ++i) {   // both laid over what is there (premultiplied)
        auto &b = p.BlendState.RenderTarget[i];
        b.BlendEnable = glow;
        b.SrcBlend = b.SrcBlendAlpha = D3D12_BLEND_ONE;
        b.DestBlend = b.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        b.BlendOp = b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    ComPtr<ID3D12PipelineState> state;
    if (!compile("vs_main", "vs_5_0", vs) || !compile(glow && term ? "ps_glow_term" : entry, "ps_5_0", ps)) return nullptr;
    p.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    p.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    if (FAILED(r_->dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&state)))) {
        log("native: body glow pipeline %s failed (format %u)", entry, format);
        return nullptr;
    }
    pipelines_.push_back({entry, format, term, state});
    return pipelines_.back().state.Get();
}

void GlowPass::bind(UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE body, D3D12_CPU_DESCRIPTOR_HANDLE shrunk, D3D12_CPU_DESCRIPTOR_HANDLE whole,
                    ID3D12Resource *depth, DXGI_FORMAT depth_format, unsigned slice, const Constants &constants) {
    auto *l = r_->list;
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};   // (written anew for every use: the table below copies it)
    view.Format = depth ? depth_format : DXGI_FORMAT_R32_FLOAT;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    view.Texture2DArray.MipLevels = view.Texture2DArray.ArraySize = 1;
    view.Texture2DArray.FirstArraySlice = slice;
    r_->dev->CreateShaderResourceView(depth, &view, r_->srv_cpu.at(depth_srv_));
    l->SetGraphicsRootSignature(root_.Get());
    const UploadAlloc a = r_->upload(sizeof constants, 256);
    if (a.cpu) memcpy(a.cpu, &constants, sizeof constants);
    l->SetGraphicsRootConstantBufferView(0, a.gpu);
    const D3D12_CPU_DESCRIPTOR_HANDLE table[4]{body, shrunk, r_->srv_cpu.at(depth_srv_), whole};
    l->SetGraphicsRootDescriptorTable(1, r_->gpu_srv_table(table, 4));
    const D3D12_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    const D3D12_RECT scissor{0, 0, LONG(width), LONG(height)};
    l->RSSetViewports(1, &viewport);
    l->RSSetScissorRects(1, &scissor);
    l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

void GlowPass::shrink(D3D12_CPU_DESCRIPTOR_HANDLE target, UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE body, UINT body_width, UINT body_height) {
    Constants c{};
    c.size[0] = float(width); c.size[1] = float(height);
    c.ratio[0] = float(body_width) / float(width); c.ratio[1] = float(body_height) / float(height);
    r_->list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    bind(width, height, body, r_->null_srv_2d, r_->null_srv_2d, nullptr, DXGI_FORMAT_UNKNOWN, 0, c);
    r_->list->SetPipelineState(pipeline("ps_shrink", DXGI_FORMAT_B8G8R8A8_UNORM, false));
    r_->list->DrawInstanced(3, 1, 0, 0);
}

void GlowPass::fill(D3D12_CPU_DESCRIPTOR_HANDLE target, UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE body, ID3D12Resource *depth,
                    DXGI_FORMAT depth_format, unsigned slice, const DirectX::XMFLOAT4X4 &projection) {
    Constants c{};
    c.size[0] = float(width); c.size[1] = float(height);
    if (depth) { c.lens[0] = projection._33 / projection._34; c.lens[1] = projection._43; }
    r_->list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    bind(width, height, body, r_->null_srv_2d, r_->null_srv_2d, depth, depth_format, slice, c);
    r_->list->SetPipelineState(pipeline("ps_fill", DXGI_FORMAT_B8G8R8A8_UNORM, false));
    r_->list->DrawInstanced(3, 1, 0, 0);
}

void GlowPass::solid(D3D12_CPU_DESCRIPTOR_HANDLE target, DXGI_FORMAT format, UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE body) {
    Constants c{};
    c.size[0] = float(width); c.size[1] = float(height);
    r_->list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    bind(width, height, body, r_->null_srv_2d, r_->null_srv_2d, nullptr, DXGI_FORMAT_UNKNOWN, 0, c);
    r_->list->SetPipelineState(pipeline("ps_solid", format, false));
    r_->list->DrawInstanced(3, 1, 0, 0);
}

void GlowPass::draw(D3D12_CPU_DESCRIPTOR_HANDLE target, const D3D12_CPU_DESCRIPTOR_HANDLE *term, DXGI_FORMAT format, UINT width, UINT height,
                    D3D12_CPU_DESCRIPTOR_HANDLE body, D3D12_CPU_DESCRIPTOR_HANDLE whole, D3D12_CPU_DESCRIPTOR_HANDLE shrunk, UINT shrunk_width,
                    UINT shrunk_height, ID3D12Resource *depth, DXGI_FORMAT depth_format, unsigned slice, const DirectX::XMFLOAT4X4 &projection,
                    const GlowCopy *copies, unsigned count, uint8_t alpha) {
    Constants c{};
    c.size[0] = float(width); c.size[1] = float(height);
    c.ratio[0] = float(width) / float(shrunk_width); c.ratio[1] = float(height) / float(shrunk_height);
    if (depth) { c.lens[0] = projection._33 / projection._34; c.lens[1] = projection._43; }   // the distance of a depth: y / (depth - x)
    c.body_alpha = 2.f * float(alpha) / 255.f;
    c.count = count;
    memcpy(c.copies, copies, count * sizeof *copies);
    const D3D12_CPU_DESCRIPTOR_HANDLE targets[2]{target, term ? *term : D3D12_CPU_DESCRIPTOR_HANDLE{}};
    r_->list->OMSetRenderTargets(term ? 2 : 1, targets, FALSE, nullptr);
    bind(width, height, body, shrunk, whole, depth, depth_format, slice, c);
    r_->list->SetPipelineState(pipeline("ps_glow", format, term != nullptr));
    r_->list->DrawInstanced(3, 1, 0, 0);
}
}
