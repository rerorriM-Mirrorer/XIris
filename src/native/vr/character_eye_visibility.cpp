#include "character_eye_visibility.hpp"
#include "native_owned_memory.hpp"
#include "client_discovery.hpp"
#include "game.hpp"
#include "owned_actor_renderer.hpp"
#include "screen_visibility.hpp"
#include "xi.hpp"
#include <algorithm>
#include <cstring>
#include <d3dcompiler.h>
#include <unordered_map>
using Microsoft::WRL::ComPtr;
using namespace DirectX;
namespace xi12::native {
namespace {
template <class T> T read(uintptr_t p) {
    T v;
    memcpy(&v, reinterpret_cast<const void *>(p), sizeof v);
    return v;
}
template <class T> void write(uintptr_t p, const T &v) {
    memcpy(reinterpret_cast<void *>(p), &v, sizeof v);
}
using Query = uint32_t(__thiscall *)(void *, const float *, float, float, float, uintptr_t, uint32_t, uint32_t,
                                     uint32_t, uint32_t);
using Transform = void(__thiscall *)(const XMFLOAT4X4 *, XMFLOAT4 *, const XMFLOAT4 *);
using Pixels = void(__cdecl *)(XMFLOAT4 *);
using Scalar = float(__cdecl *)();
using Camera = uintptr_t(__cdecl *)();
using Far = double(__thiscall *)(uintptr_t, int);
using Flag = bool(__thiscall *)(uintptr_t);
using Bounds = const float *(__thiscall *)(uintptr_t, int);
using MatrixOp = void(__thiscall *)(XMFLOAT4X4 *, const XMFLOAT4X4 *);
using Identity = void(__thiscall *)(XMFLOAT4X4 *);
struct Context {
    uint16_t index = 0, delay = 0;
    IDirect3DSurface8 *surface = nullptr;
};
static_assert(sizeof(Context) == 8);
constexpr auto answer_state = D3D12_RESOURCE_STATE_PREDICATION | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr char shader[] = R"(
Texture2D<float4> source:register(t0);
RWByteAddressBuffer answers:register(u0);
cbuffer Input:register(b0){uint slot;};
groupshared uint count;
[numthreads(64,1,1)] void main(uint i:SV_GroupIndex){
 if(!i)count=0;GroupMemoryBarrierWithGroupSync();
 uint2 p=uint2((i%8)*2,(i/8)*2);
 if(source.Load(int3(p,0)).b>=128.0/255.0)InterlockedAdd(count,4);
 GroupMemoryBarrierWithGroupSync();if(!i)answers.Store2(slot*8,uint2(count,0));
})";
bool buffer(Renderer &r, UINT64 bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state,
            ComPtr<ID3D12Resource> &out) {
    D3D12_HEAP_PROPERTIES h{};
    h.Type = heap;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = bytes;
    d.Height = d.DepthOrArraySize = d.MipLevels = d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = flags;
    return SUCCEEDED(r.dev->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&out)));
}
} // namespace
struct CharacterEyeVisibility::State {
    Device &device;
    Renderer &r;
    ScreenVisibilityHooks hooks{};
    uintptr_t cdx_slot = 0, result_slot = 0, world_slot = 0, mode_byte = 0, resources_slot = 0;
    Transform transform = nullptr, project = nullptr;
    Pixels pixels = nullptr;
    Scalar special = nullptr, behind = nullptr;
    Camera camera = nullptr;
    Far far_rule = nullptr;
    uint32_t corner_offset = 0;
    uintptr_t door_rule = 0, door_corners = 0;
    Identity identity = nullptr;
    MatrixOp multiply = nullptr;
    Transform door_project = nullptr;
    bool model_enabled = false, model_checked = false;
    uintptr_t model_rule = 0;
    uint32_t model_skip = 0, model_hide = 0, model_key = 0;
    uintptr_t glow_site = 0, glow_original = 0, world_position = 0, processor_slot = 0;
    uintptr_t glow_projector = 0, glow_point = 0;
    bool glow_processor_checked = false;
    std::array<uint8_t, 5> glow_saved{};
    static inline State *glow_live = nullptr;
    bool ready = false;
    struct Eye {
        ComPtr<IDirect3DTexture8> scratch, result;
        ComPtr<IDirect3DSurface8> cpu;
        Image *depth = nullptr;
        unsigned width = 0, height = 0;
        // The selected native SSE processor uses MOVAPS on these rows.
        alignas(16) XMFLOAT4X4 view{}, projection{};
    } eyes[2];
    static_assert(alignof(Eye) >= 16);
    struct Reference {
        uint64_t frame = UINT64_MAX;
        float rect[4]{}, z = 0;
        uint32_t count = 0;
    };
    struct Record {
        uintptr_t actor = 0;
        uint64_t key = 0, generation = 0;
        bool supported = false;
        bool door = false;
        bool model = false, glow = false, flare = false;
        XMFLOAT3 position{};
        uint32_t entity_id = 0;
        char name[29]{};
        CharacterEyeAnswer answer[2];
        bool cached[2]{};
        CharacterEyeAnswer::State condition[2]{CharacterEyeAnswer::Unavailable, CharacterEyeAnswer::Unavailable};
        uint64_t tested[2]{UINT64_MAX, UINT64_MAX}, asked[2]{UINT64_MAX, UINT64_MAX};
        alignas(16) float rect[2][4]{};
        float z[2]{}, sort_depth[2]{};
        bool eligible[2]{}, exempt[2]{};
        std::array<Reference, 8> reference;
    };
    std::vector<Record,NativeAlignedAllocator<Record>> records;
    std::unordered_map<uintptr_t, unsigned> lookup;
    struct Rigid {
        uint64_t generation = 0;
        XMFLOAT3 position{};
        CharacterEyeAnswer answer[2];
    };
    // Non-roster rigid actors have no query or roster index. Their native admission is CPU-known.
    std::unordered_map<uintptr_t, Rigid> rigid;
    struct Sample {
        unsigned index, eye;
        uintptr_t actor;
        uint64_t key, generation, tested;
        float rect[4], z;
        bool thin = false;
    };
    struct Readback {
        uint64_t frame = UINT64_MAX, fence = 0;
        std::vector<Sample> samples;
    };
    // Fixed-size pages keep GPU addresses stable when effect elements arrive during a frame.
    // The first page is the native actor roster; subsequent pages hold 64 transient elements each.
    struct Page {
        unsigned first = 0, size = 0;
        UINT64 bytes = 0;
        std::array<Readback, 8> reads;
        std::vector<Sample> pending;
        ComPtr<ID3D12Resource> result, readback;
        const uint8_t *mapped = nullptr;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    };
    std::vector<std::unique_ptr<Page>> pages;
    unsigned actor_capacity = 0;
    std::unordered_map<uintptr_t, unsigned> elements;
    std::vector<unsigned> free_elements;
    uint64_t next_element_generation = 0;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline;
    const SceneRegistry *scene = nullptr;
    uint64_t frame = UINT64_MAX, scene_epoch = UINT64_MAX;
    unsigned selected = 0, capture_slot = 0;
    Page *capture_page = nullptr;
    bool captured = false;
    std::vector<const SceneObject *> ordered;
    float camera_special = 0, behind_z = 0, near_z = 0;
    double far_distance = 0;
    bool have_player = false;
    int counter = 0;
    bool force = false;
    uint64_t queries = 0, copies = 0, waits = 0, cpu_hidden = 0, unavailable = 0, audit_compared = 0, audit_request_diff = 0,
             audit_count_diff = 0;
    unsigned failures_logged = 0;   // (the log's own limit: `unavailable` also counts every unsupported actor)
    bool audit = false;
    DWORD query_state = 0;
#ifdef XI12_SCENE_DEBUG
    bool trace = false;
    bool waited_pixel_trace = false;
    uintptr_t native_draw_head = 0;
    using GetTransform = void(__thiscall *)(uintptr_t, uint32_t, XMFLOAT4X4 *);
    GetTransform get_transform = nullptr;
    void trace_query(const char *side, const Record &record, unsigned eye, uint64_t tested,
                     const float *rect, float z, uint32_t count, const float *view, Image *depth) {
        if (!trace || frame > 12000) return;
        log("native: eye provenance side=%s frame=%llu renderer=%llu epoch=%llu actor=%08x name=%s eye=%u tested=%llu "
            "counter=%d bucket=%d force=%u actor_force=%u depth=%p count=%u rect=[%.9g %.9g %.9g %.9g] z=%.9g native_key=%.9g eye_key=%.9g "
            "view=[%.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g]",
            side, frame, r.frame, scene_epoch, unsigned(record.actor), record.name, eye, tested,
            read<int>(read<uintptr_t>(hooks.counter_object) + hooks.counter_offset),
            record.door || record.glow || record.flare || record.model ? -1 : read<int>(record.actor + 0x9f0),
            unsigned(read<uint32_t>(read<uintptr_t>(hooks.mode_object) + hooks.mode_offset) != 0),
            record.door || record.glow || record.flare || record.model ? 0 : unsigned(read<uint8_t>(record.actor + 0x9f8)),
            depth ? depth->res : nullptr, count,
            rect[0], rect[1], rect[2], rect[3], z,
            record.glow || record.flare ? 0.f : read<float>(record.actor + 0x8c),
            eye < 2 ? record.sort_depth[eye] : 0.f,
            view[0],view[1],view[2],view[3],view[4],view[5],view[6],view[7],
            view[8],view[9],view[10],view[11],view[12],view[13],view[14],view[15]);
    }
#endif
    uint64_t door_compared = 0, door_request_diff = 0, door_count_diff = 0;
    uint64_t character_repeat_references = 0;
    uint64_t glow_compared = 0, glow_request_diff = 0, glow_count_diff = 0;
    uint64_t glow_regular_compared = 0, glow_regular_count_diff = 0, glow_thin_compared = 0, glow_thin_count_diff = 0;
    State(Device &d, Renderer &v) : device(d), r(v) {}
    ~State() {
        if(query_state)iface_of(&device)->DeleteStateBlock(query_state);
        if (glow_site) game::write_code(glow_site, glow_saved.data(), glow_saved.size());
        if (glow_live == this) glow_live = nullptr;
        log("native: character eye visibility queries=%llu completed_copies=%llu readback_waits=%llu", queries, copies,
            waits);
        for (auto &p : pages) {
            if (p->mapped) p->readback->Unmap(0, nullptr);
            r.release_later(p->result.Detach());
            r.release_later(p->readback.Detach());
        }
        r.release_later(root.Detach());
        r.release_later(pipeline.Detach());
    }
    bool prepare_query_state(const ClientText &text) {
        const auto draw=text.branch(hooks.impl+0x1ce);
        const auto apply=draw?text.branch(draw+0x19c):0;
        if(!draw || !text.matches(draw+0x18d,"68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8") ||
           !text.matches(draw+0x2e5,"68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8") ||
           !apply || apply!=text.branch(draw+0x2f4))return false;
        struct Stage {DWORD stage,state,value;};
        std::vector<std::pair<DWORD,DWORD>> render;
        std::vector<Stage> stages;
        for(const auto offset:{0x18du,0x2e5u}) {
            const auto rs=text.data_operand(draw+offset+6,32*8);
            const auto ts=text.data_operand(draw+offset+1,32*12);
            if(!rs || !ts)return false;
            bool end=false;
            for(unsigned n=0;n<32;++n) {
                const auto id=read<DWORD>(rs+n*8);
                if(id==0x7fffffff) {end=true;break;}
                if(id>=256)return false;
                render.emplace_back(id,read<DWORD>(rs+n*8+4));
            }
            if(!end)return false;
            end=false;
            for(unsigned n=0;n<32;++n) {
                const auto id=read<DWORD>(ts+n*12+4);
                if(id==0x7fffffff) {end=true;break;}
                const auto stage=read<DWORD>(ts+n*12);
                if(stage>=8 || id>=32)return false;
                stages.push_back({stage,id,read<DWORD>(ts+n*12+8)});
            }
            if(!end)return false;
        }
        auto *api=iface_of(&device);
        if(FAILED(api->BeginStateBlock()))return false;
        for(const auto &[id,value]:render)api->SetRenderState(D3DRENDERSTATETYPE(id),value);
        for(const auto &s:stages)api->SetTextureStageState(s.stage,D3DTEXTURESTAGESTATETYPE(s.state),s.value);
        api->SetTexture(0,nullptr);api->SetStreamSource(0,nullptr,0);
        const bool ready=SUCCEEDED(api->EndStateBlock(&query_state));
        if(ready)log("native: eye query state scope enabled; loaded render entries=%zu stage entries=%zu; texture/stream/shader bindings preserved",render.size(),stages.size());
        return ready;
    }
    static float __cdecl glow_hook(const XMFLOAT4X4 *matrix, const XMFLOAT4 *corners, uintptr_t context) {
        auto &s = *glow_live;
        const auto value = reinterpret_cast<float(__cdecl *)(const XMFLOAT4X4 *, const XMFLOAT4 *, uintptr_t)>(s.glow_original)(matrix, corners, context);
        // This call is the verified opcode producer's LEA [element+17Fh]. Its own intensity is never changed here.
        if (s.ready && s.frame == s.r.frame && context)
            character_eye_glow(&s.device, context - 0x17f, *matrix, corners, context);
        return value;
    }
    bool add_page(unsigned capacity) {
        auto page = std::make_unique<Page>();
        auto &p = *page;
        p.first = unsigned(records.size()); p.size = capacity; p.bytes = UINT64(capacity) * 2 * 8;
        if (!buffer(r, p.bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                    D3D12_RESOURCE_STATE_COMMON, p.result) ||
            !buffer(r, p.bytes * p.reads.size(), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE,
                    D3D12_RESOURCE_STATE_COPY_DEST, p.readback)) return false;
        const D3D12_RANGE all{0, SIZE_T(p.bytes * p.reads.size())};
        void *mapped = nullptr;
        if (FAILED(p.readback->Map(0, &all, &mapped))) return false;
        p.mapped = static_cast<const uint8_t *>(mapped);
        records.resize(records.size() + capacity);
        pages.push_back(std::move(page));
        return true;
    }
    Page &page(unsigned index) { return *pages[index < actor_capacity ? 0 : 1 + (index - actor_capacity) / 64]; }
    bool gpu(unsigned capacity) {
        ComPtr<ID3DBlob> cs, sig, error;
        if (FAILED(D3DCompile(shader, sizeof(shader) - 1, "native eye visibility decoder", nullptr, nullptr, "main",
                              "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs, &error)))
            return false;
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
        D3D12_ROOT_PARAMETER p[3]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[0].DescriptorTable = {1, &range};
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[2].Constants.Num32BitValues = 1;
        D3D12_ROOT_SIGNATURE_DESC d{};
        d.NumParameters = 3;
        d.pParameters = p;
        if (FAILED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &sig, nullptr)) ||
            FAILED(r.dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&root))))
            return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC ps{};
        ps.pRootSignature = root.Get();
        ps.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
        actor_capacity = capacity;
        return SUCCEEDED(r.dev->CreateComputePipelineState(&ps, IID_PPV_ARGS(&pipeline))) && add_page(capacity);
    }
    unsigned index(const SceneObject &o) const {
        return read<uint32_t>(o.entity + 0x74) + ((o.entity_id & scene_mount_id_bit) ? scene->actor_index_end : 0);
    }
    void poll() {
        const auto done = r.completed();
        for (auto &owner : pages) {
          auto &page = *owner;
          for (auto &rb : page.reads)
            if (rb.fence && rb.fence <= done) {
                const auto base = UINT64(&rb - page.reads.data()) * page.bytes;
                for (const auto &p : rb.samples) {
                    auto &record = records[p.index];
                    if (record.key != p.key || record.generation != p.generation || record.actor != p.actor)
                        continue;
                    auto &a = record.answer[p.eye];
                    if (a.late_valid && a.late_frame > p.tested)
                        continue;
                    memcpy(&a.late_count, page.mapped + base + ((p.index - page.first) * 2 + p.eye) * 8, 4);
                    a.late_frame = p.tested;
                    a.late_valid = true;
                    ++copies;
#ifdef XI12_SCENE_DEBUG
                    if (trace && frame <= 12000 && strstr(record.name, "Ghebi"))
                        log("native: eye provenance copy frame=%llu tested=%llu actor=%08x eye=%u count=%u "
                            "slot=%u buffer=%p readback_frame=%llu fence=%llu reference_frame=%llu",
                            frame, p.tested, unsigned(p.actor), p.eye, a.late_count,
                            (p.index - page.first) * 2 + p.eye, page.result.Get(), rb.frame, rb.fence,
                            record.reference[p.tested % record.reference.size()].frame);
#endif
                    if (audit) {
                        const auto &ref = record.reference[p.tested % record.reference.size()];
                        if (ref.frame == p.tested) {
                            ++audit_compared;
                            const bool request = memcmp(ref.rect, p.rect, sizeof ref.rect) != 0 || ref.z != p.z;
                            audit_request_diff += request;
                            audit_count_diff += ref.count != a.late_count;
                            if (record.door) {
                                ++door_compared;
                                door_request_diff += request;
                                door_count_diff += ref.count != a.late_count;
                            }
                            if (record.glow) {
                                ++glow_compared; glow_request_diff += request; glow_count_diff += ref.count != a.late_count;
                                ++(p.thin ? glow_thin_compared : glow_regular_compared);
                                (p.thin ? glow_thin_count_diff : glow_regular_count_diff) += ref.count != a.late_count;
                            }
                            if ((request || ref.count != a.late_count) && audit_request_diff + audit_count_diff < 12)
                                log("native: eye oracle difference frame=%llu name=%s eye=%u request=%u game_count=%u "
                                    "eye_count=%u game_rect=[%.9g %.9g %.9g %.9g] eye_rect=[%.9g %.9g %.9g %.9g] "
                                    "game_z=%.9g eye_z=%.9g",
                                    p.tested, record.name, p.eye, unsigned(request), ref.count, a.late_count,
                                    ref.rect[0], ref.rect[1], ref.rect[2], ref.rect[3], p.rect[0], p.rect[1], p.rect[2],
                                    p.rect[3], ref.z, p.z);
                        }
                    }
                }
                rb.fence = 0;
                rb.samples.clear();
            }
        }
    }
    void decode(Image &img) {
        auto &p = *capture_page;
        r.ensure_open();
        r.transition(img.res, img.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        r.transition(p.result.Get(), p.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        auto *list = r.list;
        const auto srv = r.srv_cpu.at(img.srv);
        list->SetPipelineState(pipeline.Get());
        list->SetComputeRootSignature(root.Get());
        list->SetComputeRootDescriptorTable(0, r.gpu_srv_table(&srv, 1));
        list->SetComputeRootUnorderedAccessView(1, p.result->GetGPUVirtualAddress());
        list->SetComputeRoot32BitConstant(2, capture_slot, 0);
        list->Dispatch(1, 1, 1);
        r.transition(p.result.Get(), p.state, answer_state);
        invalidate_actor_pipeline(&device);
    }
    unsigned element(uintptr_t element) {
        auto found = elements.find(element);
        if (found == elements.end()) {
            if (free_elements.empty()) {
                const auto first = unsigned(records.size());
                if (!add_page(64)) return UINT_MAX;
                for (unsigned n = first; n < first + 64; ++n) free_elements.push_back(n);
            }
            const auto slot = free_elements.back(); free_elements.pop_back();
            found = elements.emplace(element, slot).first; records[slot] = {};
        }
        return found->second;
    }
    void query(unsigned index) {
        auto &s = *this;
        auto &r = records[index];
        const auto actor = r.actor;
        const auto i = selected;
        auto &a = r.answer[i]; auto &e = eyes[i]; auto &page = this->page(index);
#ifdef XI12_SCENE_DEBUG
        trace_query("eye-query", r, i, frame, r.rect[i], r.z[i], 0, &e.view._11, e.depth);
#endif
        const auto cdx = read<uintptr_t>(cdx_slot), stack = read<uintptr_t>(read<uintptr_t>(resources_slot) + 0xdc8),
                   top = stack + 0x98 + read<uint8_t>(stack + 0x158) * 0x18;
        const auto saved_width = read<uint32_t>(top + 8), saved_height = read<uint32_t>(top + 12);
        // These are the exact fields the native wrapper and paint/shrink path read. The native context's borrowed CPU
        // surface is private to this eye; no actor context or flat scratch is copied or written.
        const auto owner = read<uintptr_t>(s.result_slot);
        uint32_t saved_result[3];
        memcpy(saved_result, reinterpret_cast<void *>(owner + 12), 12);
        uint32_t own_result[3]{uint32_t(reinterpret_cast<uintptr_t>(e.result.Get())), 0, 0};
        // The native initializer stores texture, mip level and depth attachment, not width/height.
        own_result[1] = own_result[2] = 0;
        memcpy(reinterpret_cast<void *>(owner + 12), own_result, 12);
        // The native query restores the targets recorded in CDx, including the borrowed eye depth below.
        // Restore the actual device binding before that borrowed Surface8 leaves this scope.
        auto *api = iface_of(&s.device);
        ComPtr<IDirect3DSurface8> saved_target, saved_device_depth;
        D3DVIEWPORT8 saved_viewport{};
        api->GetRenderTarget(&saved_target);
        api->GetDepthStencilSurface(&saved_device_depth);
        api->GetViewport(&saved_viewport);
        DWORD saved_shader=0;
        if(query_state) {
            api->CaptureStateBlock(query_state);
            api->GetVertexShader(&saved_shader);
        }

        Surface8 depth(&s.device, e.depth, 0, 0, nullptr);
        const auto saved_depth = read<uintptr_t>(cdx + 0x1a4);
        write(cdx + 0x1a4, reinterpret_cast<uintptr_t>(&depth));
        write(top + 8, e.width);
        write(top + 12, e.height);
        Context context;
        context.surface = e.cpu.Get();
        s.capture_page = &page;
        s.capture_slot = (index - page.first) * 2 + i;
        s.captured = false;
        visual_visibility_readback(&s.device, &State::capture, &s);
        const auto waits_before = s.r.stats_readback_waits;
        const auto answer =
            reinterpret_cast<Query>(s.hooks.query)(&context, r.rect[i], r.z[i], float(e.width), float(e.height),
                                                   reinterpret_cast<uintptr_t>(e.scratch.Get()), 0, 1, r.flare ? 0 : 1, 0);
        visual_visibility_readback(nullptr, nullptr, nullptr);
        s.waits += s.r.stats_readback_waits - waits_before;
        write(top + 8, saved_width);
        write(top + 12, saved_height);
        write(cdx + 0x1a4, saved_depth);
        memcpy(reinterpret_cast<void *>(owner + 12), saved_result, 12);
        api->SetRenderTarget(saved_target.Get(), saved_device_depth.Get());
        api->SetViewport(&saved_viewport);
        // Preserve the loaded query's actual state footprint, not just its
        // lighting flag: its final texture-only stage also discards lighting.
        if(query_state) {
            api->ApplyStateBlock(query_state);
            restore_visibility_shader(&s.device,saved_shader);
        }

        // A native empty rectangle returns zero without reading a texture. It is a known CPU-hidden result.
        const bool empty = (std::min)(int(r.rect[i][2]), int(e.width)) - (std::max)(int(r.rect[i][0]), 0) < 1 ||
                           (std::min)(int(r.rect[i][3]), int(e.height)) - (std::max)(int(r.rect[i][1]), 0) < 1;
        r.condition[i] = s.captured ? CharacterEyeAnswer::Conditional
                         : empty    ? CharacterEyeAnswer::Hidden
                                    : CharacterEyeAnswer::Unavailable;
        if (!s.captured && !empty) {
            ++s.unavailable;
            if (s.failures_logged++ < 8)
                log("native: eye query did not produce its result frame=%llu actor=%08x eye=%u answer=%u", s.frame,
                    unsigned(actor), i, answer);
        }
        r.tested[i] = s.frame;
        r.cached[i] = true;
        ++s.queries;
        if (s.captured) {
            Sample sample{index, i, r.actor, r.key, r.generation, s.frame};
            memcpy(sample.rect, r.rect[i], sizeof sample.rect);
            sample.z = r.z[i];
            if (r.glow && s.audit) {
                // Same thin-test classification as the flat audit. It only labels evidence; the query stays original.
                int x0 = int(sample.rect[0]), y0 = int(sample.rect[1]), x1 = int(sample.rect[2]), y1 = int(sample.rect[3]);
                if (x1 < x0) std::swap(x0, x1);
                if (y1 < y0) std::swap(y0, y1);
                const int gx0 = (std::max)(x0, -256), gy0 = (std::max)(y0, -256);
                const int gx1 = (std::min)(x1, int(e.width) + 256), gy1 = (std::min)(y1, int(e.height) + 256);
                sample.thin = (gx1 - gx0 == 1 && gx1 < int(e.width)) || (gy1 - gy0 == 1 && gy1 < int(e.height));
            }
            page.pending.push_back(sample);
        } else {
            a.late_valid = true;
            a.late_count = answer;
            a.late_frame = s.frame;
        }
    }
    static bool capture(void *p, Image &image, unsigned sub) {
        auto &s = *static_cast<State *>(p);
        auto &eye = s.eyes[s.selected];
        auto *wanted = &static_cast<Texture8 *>(eye.result.Get())->img;
        if (&image != wanted || sub)
            return false;
        s.decode(image);
        s.captured = true;
#ifdef XI12_SCENE_DEBUG
        // Diagnostic only: let the ordinary readback expose the exact result's RG writer tags as well as B.
        // The already-decoded GPU count remains the draw decision.
        if (s.waited_pixel_trace) return false;
#endif
        std::fill(image.shadow[0].begin(), image.shadow[0].end(), uint8_t(0));
        return true;
    }
};
CharacterEyeVisibility::CharacterEyeVisibility(Device &d, Renderer &r) : state_(std::make_unique<State>(d, r)) {}
CharacterEyeVisibility::~CharacterEyeVisibility() = default;
bool CharacterEyeVisibility::init() {
    auto &s = *state_;
    const auto text = ClientText::loaded(reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll")));
    if (const auto reason = discover_screen_visibility(text, s.hooks)) {
        log("native: eye visibility discovery: %s", reason);
        return false;
    }
    if (!s.hooks.character_gate || !s.hooks.counter_object || !s.hooks.mode_object) {
        log("native: eye visibility character cadence unresolved");
        return false;
    }
    const auto p = text.find("8D 8C 24 AC 00 00 00 51 8B 0D ?? ?? ?? ?? 6A 02 E8 ?? ?? ?? ?? 8D 8C 24 44 01 00 00");
    const auto range = text.find(
        "66 83 BE B2 00 00 00 00 75 ?? 8A 8E B2 00 00 00 80 E1 FE 88 8E B2 00 00 00 8B 0D ?? ?? ?? ?? 8B 41 1C");
    const auto mode = text.find("A0 ?? ?? ?? ?? 84 C0 75 08 8B 44 24 40 85 C0 74 ?? 8A 96 B2 00 00 00");
    const auto sp = text.find("A1 ?? ?? ?? ?? D9 80 DC 02 00 00 C3"),
               bh = text.find("A1 ?? ?? ?? ?? D9 80 E0 02 00 00 C3");
    if (!p || !range || !mode || !sp || !bh || !text.matches(p + 0x63, "C7 47 0C 00 00 80 3F E8") ||
        !text.matches(p + 0xe6, "8D 8C 24 4C 01 00 00 E8")) {
        log("native: eye visibility native bound producer unresolved");
        return false;
    }
    if (!text.matches(s.hooks.impl + 0x71, "A1 ?? ?? ?? ?? 8B 88 C8 0D 00 00 E8")) {
        log("native: eye visibility: the screen test's viewport stack is not where it was; per-eye visibility stays off");
        return false;
    }
    s.resources_slot = text.data_operand(s.hooks.impl + 0x72);
    s.cdx_slot = text.data_operand(s.hooks.query + 0x1d);
    const auto init = text.branch(s.hooks.query + 0x16);
    s.result_slot = text.data_operand(init + 8);
    s.world_slot = text.data_operand(range + 0x1b);
    s.mode_byte = text.data_operand(mode + 1, 1);
    s.transform = reinterpret_cast<Transform>(text.branch(p + 0x6a));
    s.project = reinterpret_cast<Transform>(text.branch(p + 0xed));
    s.pixels = reinterpret_cast<Pixels>(text.branch(p + 0xf3));
    s.camera = reinterpret_cast<Camera>(text.branch(p + 0xab));
    s.special = reinterpret_cast<Scalar>(sp);
    s.behind = reinterpret_cast<Scalar>(bh);
    s.far_rule = reinterpret_cast<Far>(text.branch(range + 0x35));
    // The producer stores eight world-space float4 corners at this LEA, before its native view/projection loop.
    ClientText local = text;
    local.start = p - 0x180;
    local.size = 0x180;
    const auto corner = local.find("8D BE 18 09 00 00");
    if (!corner || !s.resources_slot || !s.cdx_slot || !s.result_slot || !s.world_slot || !s.mode_byte || !s.transform || !s.project ||
        !s.pixels || !s.camera || !s.far_rule) {
        log("native: eye visibility projection/query relationships unresolved");
        return false;
    }
    // query() writes into the game's objects for the length of one test: only where the game's own code reads them.
    if (!eye_query_fields_match(text, s.hooks, p, mode, s.cdx_slot)) {
        log("native: eye visibility: this client's screen test reads its viewport, depth or result fields differently; "
            "per-eye visibility stays off");
        return false;
    }
    s.corner_offset = read<uint32_t>(corner + 2);
    // Door vtable +0x288 is this producer, not the skeleton producer. Discover its
    // matrix helpers and unit-box data through the verified call-site relationship.
    if (s.hooks.door_call && cfg_inspection_int("native.vr_door_visibility", 1)) {
        const auto door = s.hooks.door_call - 0x2f4;
        if (text.matches(door, "81 EC 14 01 00 00 55 56 8B F1 57 33 ED 33 FF") &&
            text.matches(door + 0x11a, "8D 4C 24 50 E8") &&
            text.matches(door + 0x146, "8D 4C 24 54 E8") &&
            text.matches(door + 0x153, "68 ?? ?? ?? ?? 52 8D 4C 24 58 E8")) {
            s.door_rule = door;
            s.identity = reinterpret_cast<Identity>(text.branch(door + 0x11e));
            s.multiply = reinterpret_cast<MatrixOp>(text.branch(door + 0x14a));
            s.door_project = reinterpret_cast<Transform>(text.branch(door + 0x15d));
            s.door_corners = text.data_operand(door + 0x154, 8 * sizeof(XMFLOAT4));
        }
    }
    s.audit = cfg_int("native.vr_character_visibility_audit", 0) != 0;
    // The query state restore (the fix behind the former switch native.vr_query_state_restore; eyes only).
    if(!s.prepare_query_state(text)) {
        log("native: eye visibility query state contract unavailable; original path retained");return false;
    }
#ifdef XI12_SCENE_DEBUG
    s.trace = cfg_int("native.vr_visibility_trace", 0) != 0;
    s.waited_pixel_trace = cfg_int("native.vr_visibility_waited_pixel_trace", 0) != 0;
    // The native bound producer obtains its view with this exact CDx getter (index 2).
    if (s.trace) s.get_transform = reinterpret_cast<State::GetTransform>(text.branch(p + 0x10));
#endif
    s.model_enabled = cfg_inspection_int("native.vr_model_visibility", 1) != 0;
    if (cfg_inspection_int("native.vr_glow_visibility", 1)) {
        const auto call = text.find("E8 ?? ?? ?? ?? D8 4D 08 83 C4 0C D8 8B 38 01 00 00 D9 9B 38 01 00 00");
        const auto position = text.find("E8 ?? ?? ?? ?? 8B 83 88 01 00 00 89 47 30 8B 8B 8C 01 00 00");
        const auto fraction = call ? text.branch(call) : 0, builder = position ? text.branch(position) : 0;
        const auto world = builder ? text.branch(builder + 0x1a8) : 0;
        const auto processor = fraction ? text.data_operand(fraction + 0xd) : 0;
        if (fraction && s.hooks.glow_call == fraction + 0xcf && processor &&
            text.matches(call - 0xf, "8D 83 7F 01 00 00 50 7B") && world &&
            text.matches(world, "83 EC 0C 56 8B F1 8D 46 54") &&
            text.matches(builder + 0x1a8, "E8 ?? ?? ?? ?? 50 8D 8E 88 01 00 00 57 51 8B 0D")) {
            s.glow_original = fraction; s.world_position = world; s.processor_slot = processor;
            memcpy(s.glow_saved.data(), reinterpret_cast<void *>(call), 5);
            uint8_t patch[5]{0xe8}; const auto relative = uint32_t(uintptr_t(&State::glow_hook) - call - 5);
            memcpy(patch + 1, &relative, 4); State::glow_live = &s;
            if (game::write_code(call, patch, sizeof patch)) {
                s.glow_site = call;
                log("native: world-glow eye answers use native projection/query through shared interface");
            }
        }
        if (!s.glow_site) log("native: world-glow eye producer contract unavailable; native admission retained");
    }
    s.ready = true;
    log("native: character eye visibility uses native bound projection, paint/shrink and 64-point decoder");
    return true;
}
void CharacterEyeVisibility::begin(const SceneRegistry &scene) {
    auto &s = *state_;
    if (!s.ready || s.frame == scene.frame)
        return;
    s.scene = &scene;
    s.frame = scene.frame;
    if (s.model_enabled && !s.model_checked) {
        s.model_checked = true;
        const auto text = ClientText::loaded(reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll")));
        const auto draw = scene.transport.draw;
        const auto dispatch = text.find("56 6A 3C C7 05 ?? ?? ?? ?? 00 00 00 00 E8 ?? ?? ?? ?? 8B 35 ?? ?? ?? ?? 83 C4 04");
#ifdef XI12_SCENE_DEBUG
        if (s.trace && dispatch && text.matches(dispatch + 0x34, "8B 7E 54 8D 6E 54") &&
            text.matches(dispatch + 0x42, "D9 86 8C 00 00 00 D9 87 8C 00 00 00"))
            s.native_draw_head = text.data_operand(dispatch + 0x14);
#endif
        // This native rigid drawer has no occlusion query. It admits a resident
        // resource after its draw countdown, then submits the model's pieces.
        if (draw && text.matches(draw + 0x1e, "8B 86 ?? ?? ?? ?? 85 C0") &&
            read<uint32_t>(draw + 0x20) == scene.transport.resource &&
            text.matches(draw + 0x8f, "8B 86 ?? ?? ?? ?? 5F 85 C0 75") &&
            text.matches(draw + 0xb2, "48 89 86") && dispatch &&
            text.matches(dispatch + 0xca, "66 83 BE ?? ?? ?? ?? 00 75 ?? D9 86 ?? ?? ?? ?? D8 1D") &&
            text.matches(dispatch + 0xed, "FF 90 88 02 00 00") &&
            text.matches(dispatch + 0xf5, "66 83 BE ?? ?? ?? ?? 00 75 ?? D9 86") &&
            read<uint32_t>(dispatch + 0xcd) == read<uint32_t>(dispatch + 0xf8)) {
            s.model_rule = draw;
            s.model_skip = read<uint32_t>(draw + 0x91);
            s.model_hide = read<uint32_t>(dispatch + 0xcd);
            s.model_key = read<uint32_t>(dispatch + 0xd6);
        }
    }
    if (s.records.empty() && !s.gpu(scene.actor_index_end * 2)) {
        s.ready = false;
        return;
    }
    s.poll();
    if (s.scene_epoch != scene.epoch) {
        s.scene_epoch = scene.epoch;
        for (auto &record : s.records)
            record = {};
        for (auto &p : s.pages) for (auto &rb : p->reads) rb.samples.clear();
        s.elements.clear(); s.free_elements.clear();
        s.rigid.clear();
        for (unsigned n = s.actor_capacity; n < s.records.size(); ++n) s.free_elements.push_back(n);
    }
    for (auto &p : s.pages) p->pending.clear();
    s.lookup.clear();
    for (auto it = s.elements.begin(); it != s.elements.end();) {
        if (s.records[it->second].answer[0].frame + 1 < s.frame) {
            s.free_elements.push_back(it->second); it = s.elements.erase(it);
        } else { s.lookup[it->first] = it->second; ++it; }
    }
    for (const auto &[key, o] : scene.actor_objects)
        if (o->actor) {
            const auto i = s.index(*o);
            auto &record = s.records[i];
            if (record.key != o->key || record.generation != o->generation || record.actor != o->actor) {
                record = {};
                record.key = o->key;
                record.generation = o->generation;
                record.actor = o->actor;
                record.supported = ActorHandoff::npc_shadow_candidate(o->actor);
                record.door = s.door_rule && read<uintptr_t>(read<uintptr_t>(o->actor) + 0x288) == s.door_rule;
                const auto table = read<uintptr_t>(o->actor);
                record.model = s.model_rule && read<uintptr_t>(table + 0x288) == s.model_rule &&
                               read<uintptr_t>(table + 0x1bc) == scene.transport.position_getter &&
                               read<uintptr_t>(table + 0x1c0) == scene.transport.angles_getter;
                record.supported |= record.door || record.model;
                record.entity_id = o->entity_id;
                memcpy(record.name, reinterpret_cast<void *>(o->entity + 0x7c), 28);
            }
            s.lookup[o->actor] = i;
        }
    if (s.model_rule) for (const auto *o : scene.dynamic) {
        if (o->family != SceneFamily::Transport || !o->producer || s.lookup.count(o->producer)) continue;
        const auto actor = o->producer;
        auto &r = s.rigid[actor]; r.generation = o->generation; r.position = o->origin;
        const bool visible = !o->hidden && !(read<uint16_t>(actor + s.model_hide) & ~uint16_t(1)) &&
                             read<uintptr_t>(actor + scene.transport.resource) && !read<uint32_t>(actor + s.model_skip) &&
                             !(read<float>(actor + s.model_key) < 0);
        for (auto &a : r.answer) {
            a = {}; a.state = visible ? CharacterEyeAnswer::Visible : CharacterEyeAnswer::Hidden;
            a.frame = a.tested_frame = a.late_frame = s.frame; a.late_valid = true; a.late_count = visible ? 256 : 0;
        }
    }
    s.camera_special = s.special();
    s.behind_z = s.behind();
    s.near_z = -read<float>(s.camera() + 0x14);
    const auto world = read<uintptr_t>(s.world_slot);
    s.have_player = read<uintptr_t>(world + 0x1c) != 0;
    s.far_distance = s.far_rule(world, 1);
    const auto &h = s.hooks;
    s.counter = read<int>(read<uintptr_t>(h.counter_object) + h.counter_offset);
    s.force = read<uint32_t>(read<uintptr_t>(h.mode_object) + h.mode_offset) != 0;
#ifdef XI12_SCENE_DEBUG
    if (s.trace && s.native_draw_head && s.frame <= 12000) {
        unsigned order = 0;
        for (auto actor = read<uintptr_t>(s.native_draw_head); actor; actor = read<uintptr_t>(actor + 0x54)) {
            const auto found = s.lookup.find(actor);
            const auto *record = found == s.lookup.end() ? nullptr : &s.records[found->second];
            const bool body = record && record->supported && !record->door && !record->model;
            log("native: eye original list frame=%llu order=%u actor=%08x next=%08x key=%.9g hide=%u queued=%08x phase=%u queue_key=%u callback=%08x",
                s.frame, order++, unsigned(actor), unsigned(read<uintptr_t>(actor + 0x54)),
                read<float>(actor + 0x8c), unsigned(read<uint16_t>(actor + 0xb2)),
                body ? unsigned(read<uintptr_t>(actor + 0x8d4)) : 0,
                body ? unsigned(read<uint8_t>(actor + 0x8e8)) : 0,
                body ? read<uint32_t>(actor + 0x8c8) : 0,
                body ? unsigned(read<uintptr_t>(actor + 0x8d0)) : 0);
        }
    }
#endif
}
void CharacterEyeVisibility::eye(unsigned i, Image &depth, unsigned width, unsigned height, const XMFLOAT4X4 &view,
                                 const XMFLOAT4X4 &projection) {
    auto &s = *state_;
    s.ordered.clear();
    if (!s.ready)
        return;
    s.selected = i;
    auto &e = s.eyes[i];
    e.depth = &depth;
    e.view = view;
    e.projection = projection;
    if (e.width != width || e.height != height) {
        e.width = width;
        e.height = height;
        e.scratch.Reset();
        e.result.Reset();
        e.cpu.Reset();
        auto *api = iface_of(&s.device);
        if (FAILED(api->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
                                      &e.scratch)) ||
            FAILED(api->CreateTexture(16, 16, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &e.result)) ||
            FAILED(api->CreateImageSurface(16, 16, D3DFMT_A8R8G8B8, &e.cpu))) {
            s.ready = false;
            return;
        }
        // CopyRects takes its CPU-readback route only when the GPU source has CPU backing storage.
        auto &result_image = static_cast<Texture8 *>(e.result.Get())->img;
        result_image.shadow.resize(1);
        result_image.shadow[0].assign(16 * 16 * 4, 0);
        result_image.dirty.assign(1, 0);
        for (auto &r : s.records)
            r.cached[i] = false;
    }
    // The box's start values as the game's producer has them now (native.visibility_true_box changes them).
    float box_start[4] = {1000, 1000, -1000, -1000};
    if (s.hooks.box_start[0])
        for (unsigned k = 0; k < 4; ++k)
            box_start[k] = read<float>(s.hooks.box_start[k]);
    std::vector<const SceneObject *> roster;
    for (const auto &[key, o] : s.scene->actor_objects)
        if (o->actor)
            roster.push_back(o);
    std::sort(roster.begin(), roster.end(), [&](const auto *a, const auto *b) { return s.index(*a) < s.index(*b); });
    for (const auto *object : roster) {
        const auto &o = *object;
        const auto index = s.index(o);
        auto &r = s.records[index];
        auto &a = r.answer[i];
        a.frame = s.frame;
        auto &page = s.page(index);
        a.predicate = page.result.Get();
        a.offset = ((index - page.first) * 2 + i) * 8;
        a.state = CharacterEyeAnswer::Hidden;
        r.eligible[i] = r.exempt[i] = false;
        if (!r.supported) {
            a.state = CharacterEyeAnswer::Unavailable;
            ++s.unavailable;
            continue;
        }
        s.ordered.push_back(&o);
        const auto actor = o.actor, entity = o.entity;
        const auto table = read<uintptr_t>(actor);
        if (r.model) {
            a.late_valid = true;
            a.late_count = 0;
            a.late_frame = s.frame;
            if (o.selection_hidden || (o.native_hide_known ? o.native_hidden : o.base_hidden) ||
                !read<uintptr_t>(actor + s.scene->transport.resource) ||
                read<uint32_t>(actor + s.model_skip) || read<float>(actor + s.model_key) < 0)
                continue;
            r.sort_depth[i] = read<float>(actor + s.model_key);
            r.eligible[i] = r.exempt[i] = true;
            continue;
        }
        if (r.door) {
            // XiDoorActor's native rule: translated unit box, combined WVP,
            // minimum projected z, and a query every frame. No skeleton fields.
            if (o.selection_hidden || (o.native_hide_known ? o.native_hidden : o.base_hidden))
                continue;
            if (reinterpret_cast<Flag>(read<uintptr_t>(table + 0x148))(actor)) {
                r.eligible[i] = r.exempt[i] = true;
                continue;
            }
            alignas(16) const auto position = read<XMFLOAT4>(actor + 0xd4);
            alignas(16) XMFLOAT4 centre;
            s.transform(&e.view, &centre, &position);
            if (!s.have_player) {
                a.state = CharacterEyeAnswer::Unavailable;
                continue;
            }
            if (s.far_rule(read<uintptr_t>(s.world_slot), 0) < centre.z)
                continue;
            if (read<uint8_t>(entity + 0x130) & 1) {
                r.eligible[i] = r.exempt[i] = true;
                continue;
            }
            alignas(16) XMFLOAT4X4 matrix;
            s.identity(&matrix);
            matrix._41 = position.x; matrix._42 = position.y; matrix._43 = position.z;
            s.multiply(&matrix, &e.view);
            s.multiply(&matrix, &e.projection);
            const auto stack = read<uintptr_t>(read<uintptr_t>(s.resources_slot) + 0xdc8);
            const auto top = stack + 0x98 + read<uint8_t>(stack + 0x158) * 0x18;
            const auto width = read<uint32_t>(top + 8), height = read<uint32_t>(top + 12);
            write(top + 8, e.width); write(top + 12, e.height);
            XMFLOAT4 minimum{}, maximum{};
            for (unsigned n = 0; n < 8; ++n) {
                alignas(16) const auto corner = read<XMFLOAT4>(s.door_corners + n * 16);
                alignas(16) XMFLOAT4 point;
                s.door_project(&matrix, &point, &corner);
                s.pixels(&point);
                for (unsigned k = 0; k < 4; ++k) {
                    if (!n || (&point.x)[k] < (&minimum.x)[k]) (&minimum.x)[k] = (&point.x)[k];
                    if (!n || (&maximum.x)[k] < (&point.x)[k]) (&maximum.x)[k] = (&point.x)[k];
                }
            }
            write(top + 8, width); write(top + 12, height);
            if (minimum.z < 0) continue;
            r.rect[i][0] = minimum.x; r.rect[i][1] = minimum.y;
            r.rect[i][2] = maximum.x; r.rect[i][3] = maximum.y;
            r.z[i] = minimum.z;
            r.sort_depth[i] = -centre.z;
            r.eligible[i] = true;
            continue;
        }
        const bool player = reinterpret_cast<Flag>(read<uintptr_t>(table + 0x304))(actor);
        const bool special = s.camera_special != 0 || (player && read<uint8_t>(s.mode_byte));
        // Keep native range/budget/hide limits. Body fade, when enabled, is shared by the two eyes at their head centre.
        // Invisible is an owned-colour exclusion (the game can draw its transparent body), not a native hide cause.
        const bool native_hidden = o.selection_hidden || (o.native_hide_known ? o.native_hidden : o.base_hidden);
        if (native_hidden || !read<uintptr_t>(actor + 0x6b8) || !actor_view_fade_alpha(*s.scene,o) ||
            (!special && s.have_player && s.far_distance < read<float>(actor + 0x8c)) ||
            !reinterpret_cast<Bounds>(read<uintptr_t>(table + 0x3c8))(actor, 0)) {
            ++s.cpu_hidden;
            a.late_valid = true;
            a.late_count = 0;
            a.late_frame = s.frame;
            continue;
        }
        XMFLOAT4 minimum{box_start[0], box_start[1], 1000, 1}, maximum{box_start[2], box_start[3], -1000, 1};
        float far_z = 1;
        unsigned behind = 0;
        bool clipped = false;
        const auto cdx = read<uintptr_t>(s.cdx_slot),
                   stack = read<uintptr_t>(read<uintptr_t>(s.resources_slot) + 0xdc8),
                   top = stack + 0x98 + read<uint8_t>(stack + 0x158) * 0x18;
        const auto saved_width = read<uint32_t>(top + 8), saved_height = read<uint32_t>(top + 12);
        write(top + 8, e.width);
        write(top + 12, e.height);
        for (unsigned n = 0; n < 8; ++n) {
            alignas(16) const auto world = read<XMFLOAT4>(actor + s.corner_offset + n * 16);
            alignas(16) XMFLOAT4 view, screen;
            s.transform(&e.view, &view, &world);
            if (view.z < far_z)
                far_z = view.z;
            behind += s.behind_z < view.z;
            if (s.near_z < view.z) {
                view.z = s.near_z;
                clipped = true;
            }
            s.project(&e.projection, &screen, &view);
            s.pixels(&screen);
            for (unsigned k = 0; k < 4; ++k) {
                auto *lo = &minimum.x, *hi = &maximum.x, *v = &screen.x;
                if (v[k] < lo[k])
                    lo[k] = v[k];
                if (hi[k] < v[k])
                    hi[k] = v[k];
            }
        }
        write(top + 8, saved_width);
        write(top + 12, saved_height);
        if (behind == 8 && !special) {
            ++s.cpu_hidden;
            a.late_valid = true;
            a.late_count = 0;
            a.late_frame = s.frame;
            continue;
        }
        if (clipped)
            minimum.z = .01f;
        r.rect[i][0] = minimum.x;
        r.rect[i][1] = minimum.y;
        r.rect[i][2] = maximum.x;
        r.rect[i][3] = maximum.y;
        r.z[i] = float(double(minimum.z) + (double(maximum.z) - minimum.z) * .25);
        const bool exempt = player || (read<uint32_t>(entity + 0x12c) & (1u << 17)) ||
                            (read<uint8_t>(entity + 0x130) & 1) ||
                            reinterpret_cast<Flag>(read<uintptr_t>(table + 0x358))(actor) || minimum.z < 0;
        r.exempt[i] = exempt;
        r.eligible[i] = true;

        r.sort_depth[i] = -far_z;
    }
    std::stable_sort(s.ordered.begin(), s.ordered.end(), [&](const auto *a, const auto *b) {
        return s.records[s.index(*a)].sort_depth[i] < s.records[s.index(*b)].sort_depth[i];
    });
}
const std::vector<const SceneObject *> &CharacterEyeVisibility::ordered() const {
    return state_->ordered;
}

const CharacterEyeAnswer &CharacterEyeVisibility::test(const SceneObject &o) {
    auto &s = *state_;
    static const CharacterEyeAnswer missing{};
    if (!s.ready || !o.actor)
        return missing;
    const auto found = s.lookup.find(o.actor);
    if (found == s.lookup.end())
        return missing;
    const auto index = found->second;
    auto &r = s.records[index];
    const auto i = s.selected;
    auto &a = r.answer[i];
    auto &e = s.eyes[i];
    a.frame = s.frame;
    auto &page = s.page(index);
    a.predicate = page.result.Get();
    a.offset = ((index - page.first) * 2 + i) * 8;
    if (!r.eligible[i])
        return a;
    a.state = CharacterEyeAnswer::Hidden;
    if (r.exempt[i]) {
        a.state = CharacterEyeAnswer::Visible;
        a.tested_frame = s.frame;
        a.late_valid = true;
        a.late_count = 256;
        a.late_frame = s.frame;
        return a;
    }
    const auto actor = o.actor, entity = o.entity;
    const auto flags = read<uint32_t>(entity + 0x120);
    const bool test_now = r.door || !r.cached[i] || r.asked[i] + 1 != s.frame || r.tested[i] + 3 < s.frame || s.force ||
                          read<uint8_t>(actor + 0x9f8) || (flags & 0x180) ||
                          ((s.counter % 4) == read<int>(actor + 0x9f0));
    r.asked[i] = s.frame;
    if (test_now) {
        s.query(index);
    }
    a.state = r.condition[i];
    a.tested_frame = r.tested[i];
    return a;
}
void CharacterEyeVisibility::glow(uintptr_t element, const XMFLOAT4X4 &matrix, const XMFLOAT4 *corners,
                                  uintptr_t context, unsigned i, Image &depth) {
    auto &s = *state_;
    if (!s.ready || !s.glow_site || s.frame != s.r.frame || s.pages.empty() || !s.eyes[i].width) return;
    // Other native position branches include authored view-space offsets and screen effects.
    // Until each branch is qualified, publish no answer for it.
    if (read<uint32_t>(element + 0x10c) & (4 | 0x20000)) return;
    const auto processor = read<uintptr_t>(s.processor_slot), methods = read<uintptr_t>(processor);
    if (!s.glow_processor_checked) {
        s.glow_processor_checked = true;
        const auto text = ClientText::loaded(reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll")));
        EyeProcessor contract;
        if (discover_eye_processor(text, methods, contract)) {
            s.glow_projector = contract.bounds; s.glow_point = contract.point;
            log("native: world-glow native processor %s contract verified; aligned matrices", contract.sse ? "SSE" : "x87");
        } else log("native: world-glow native processor contract unavailable; retaining original admission (reduced eye coverage)");
    }
    if (!s.glow_projector) return;
    const auto index = s.element(element);
    if (index == UINT_MAX) return;
    auto &r = s.records[index];
    const auto surface = read<uintptr_t>(context + 4);
    if (r.actor != element || !r.glow || r.key != surface) {
        r = {}; r.actor = element; r.key = surface; r.generation = ++s.next_element_generation;
        r.glow = r.supported = true; strcpy_s(r.name, "world glow");
    }
    s.lookup[element] = index;
    auto &e = s.eyes[i]; auto &a = r.answer[i]; auto &page = s.page(index);
    a.frame = s.frame; a.predicate = page.result.Get(); a.offset = ((index - page.first) * 2 + i) * 8;
    a.state = CharacterEyeAnswer::Hidden; a.tested_frame = s.frame;
    alignas(16) XMFLOAT4 world{},centre{}; // owned XYZ buffers also have a complete fourth lane
    reinterpret_cast<XMFLOAT3 *(__thiscall *)(uintptr_t, XMFLOAT3 *)>(s.world_position)(element,reinterpret_cast<XMFLOAT3 *>(&world));
    r.position = {world.x,world.y,world.z};
    using Point = void(__thiscall *)(uintptr_t, XMFLOAT3 *, const XMFLOAT4X4 *, const XMFLOAT3 *);
    reinterpret_cast<Point>(s.glow_point)(processor,reinterpret_cast<XMFLOAT3 *>(&centre),&e.view,reinterpret_cast<const XMFLOAT3 *>(&world));
    // Bounds calls the processor's virtual multiply, whose SSE output contract
    // also needs aligned matrix rows. A plain `auto` stack copy has no guarantee.
    alignas(16) XMFLOAT4X4 box = matrix; box._41 = centre.x; box._42 = centre.y; box._43 = centre.z;
    // Same seven-argument projector as 1004E640, including its clipping and x87 min-depth rule.
    // The scratch pool is balanced by the projector; its three result fields belong to the native caller.
    uint32_t saved[3]; memcpy(saved, reinterpret_cast<void *>(processor + 0xa94), sizeof saved);
    using Project = void(__thiscall *)(uintptr_t, float *, const XMFLOAT4 *, unsigned, const XMFLOAT4X4 *, const XMFLOAT4X4 *, float, float);
    // The native producer passes CDx's half-width/half-height (+DC0/+DC4), not the full query viewport.
    reinterpret_cast<Project>(s.glow_projector)(processor, r.rect[i], corners, 8, &box, &e.projection, float(e.width) * .5f, float(e.height) * .5f);
    r.z[i] = read<float>(processor + 0xa98);
    memcpy(reinterpret_cast<void *>(processor + 0xa94), saved, sizeof saved);
    r.sort_depth[i] = -centre.z;
    if (r.z[i] < 0) {
        a.late_valid = true; a.late_count = 0; a.late_frame = s.frame; ++s.cpu_hidden;
        return;
    }
    s.selected = i; e.depth = &depth;
    s.query(index);
    e.depth = nullptr;
    a.state = r.condition[i]; a.tested_frame = r.tested[i];
}
const CharacterEyeAnswer *CharacterEyeVisibility::flare(uintptr_t element, unsigned i, const float *rect,
                                                        float z, Image &depth) {
    auto &s = *state_;
    if (!s.ready || s.frame != s.r.frame || s.pages.empty() || !s.eyes[i].width) return nullptr;
    const auto index = s.element(element);
    if (index == UINT_MAX) return nullptr;
    auto &r = s.records[index];
    if (r.actor != element || !r.flare) {
        r = {}; r.actor = element; r.generation = ++s.next_element_generation;
        r.flare = r.supported = true; strcpy_s(r.name, "lens flare");
    }
    s.lookup[element] = index;
    auto &a = r.answer[i]; auto &page = s.page(index); auto &e = s.eyes[i];
    a.frame = a.tested_frame = s.frame; a.state = CharacterEyeAnswer::Hidden;
    a.predicate = page.result.Get(); a.offset = ((index - page.first) * 2 + i) * 8;
    memcpy(r.rect[i], rect, sizeof r.rect[i]); r.z[i] = z;
    if (z < 0) { a.late_valid = true; a.late_count = 0; a.late_frame = s.frame; return &a; }
    s.selected = i; e.depth = &depth; s.query(index); e.depth = nullptr;
    a.state = r.condition[i]; a.tested_frame = r.tested[i];
    return &a;
}
bool CharacterEyeVisibility::glow_position(uintptr_t element, XMFLOAT3 &position) const {
    const auto &s = *state_;
    const auto found = s.elements.find(element);
    if (found == s.elements.end()) return false;
    const auto &r = s.records[found->second];
    if (r.answer[0].frame != s.r.frame) return false;
    position = r.position;
    return true;
}
const CharacterEyeAnswer *CharacterEyeVisibility::answer(uintptr_t actor, unsigned eye) const {
    const auto &s = *state_;
    if (!s.ready || s.frame != s.r.frame || eye > 1) return nullptr;
    const auto f = s.lookup.find(actor);
    if (f != s.lookup.end()) {
        const auto &a = s.records[f->second].answer[eye];
        return a.frame == s.frame ? &a : nullptr;
    }
    if (!s.model_rule) return nullptr;
    const auto model = s.rigid.find(actor);
    const auto *a = model != s.rigid.end() ? &model->second.answer[eye] : nullptr;
    return a && a->frame == s.frame ? a : nullptr;
}
void CharacterEyeVisibility::finish() {
    auto &s = *state_;
    if (!s.ready) return;
    for (auto &owner : s.pages) {
        auto &p = *owner;
        if (p.pending.empty()) continue;
        auto &rb = p.reads[s.frame % p.reads.size()];
        if (rb.fence) continue;
        s.r.transition(p.result.Get(), p.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        s.r.list->CopyBufferRegion(p.readback.Get(), (s.frame % p.reads.size()) * p.bytes, p.result.Get(), 0, p.bytes);
        s.r.transition(p.result.Get(), p.state, answer_state);
        rb.frame = s.frame; rb.fence = s.r.pending_value(); rb.samples = p.pending; p.pending.clear();
    }
}
void CharacterEyeVisibility::reference(uintptr_t actor, const float *rect, float depth, uint32_t count) {
    auto &s = *state_;
    if (!s.audit)
        return;
    const auto found = s.lookup.find(actor);
    if (found == s.lookup.end())
        return;
    auto &record = s.records[found->second];
#ifdef XI12_SCENE_DEBUG
    if (s.trace && s.frame <= 12000) {
        const auto cdx = read<uintptr_t>(s.cdx_slot);
        alignas(16) XMFLOAT4X4 view;
        s.get_transform(cdx, 2, &view);
        const auto *surface = read<Surface8 *>(cdx + 0x1a4);
        s.trace_query("native-query", record, 2, s.frame, rect, depth, count, &view._11,
                      surface ? surface->img : nullptr);
    }
#endif
    auto &ref = record.reference[s.frame % record.reference.size()];
    // Eyes test once, before this actor's body. A second native visit can test
    // after its own body and later actors have written depth (Zeruhn arrival).
    // Keep the first prefix's reference; all calls are still traced above.
    if (!record.door && !record.glow && ref.frame == s.frame) {
        ++s.character_repeat_references;
        return;
    }
    ref.frame = s.frame;
    memcpy(ref.rect, rect, sizeof ref.rect);
    ref.z = depth;
    ref.count = count;
}
void CharacterEyeVisibility::dump(FILE *f) const {
    const auto &s = *state_;
    fprintf(f, ",\"character_repeat_references\":%llu", s.character_repeat_references);
    fprintf(f,
            ",\"eye_visibility\":{\"ready\":%s,\"frame\":%llu,\"queries\":%llu,\"completed_copies\":%llu,\"cpu_"
            "hidden\":%llu,\"readback_waits\":%llu,\"characters\":[",
            s.ready ? "true" : "false", s.frame, s.queries, s.copies, s.cpu_hidden, s.waits);
    bool comma = false;
    for (const auto &[actor, index] : s.lookup) {
        const auto &r = s.records[index];
        if (comma)
            fprintf(f, ",");
        comma = true;
        fprintf(f, "{\"actor\":%u,\"entity_id\":%u,\"door\":%s,\"model\":%s,\"glow\":%s,\"flare\":%s,\"position\":[%.9g,%.9g,%.9g],\"name\":\"", unsigned(actor), r.entity_id, r.door ? "true" : "false", r.model ? "true" : "false", r.glow ? "true" : "false", r.flare ? "true" : "false", r.position.x, r.position.y, r.position.z);
        for (const auto *p = r.name; *p; ++p) {
            if (*p == '"' || *p == '\\')
                fputc('\\', f);
            fputc(*p, f);
        }
        fprintf(f, "\",\"eyes\":[");
        for (unsigned i = 0; i < 2; ++i) {
            const auto &a = r.answer[i];
            fprintf(f,
                    "%s{\"state\":%u,\"frame\":%llu,\"tested_frame\":%lld,\"late_valid\":%s,\"late_count\":%u,\"late_"
                    "frame\":%lld,\"rect\":[%.9g,%.9g,%.9g,%.9g],\"z\":%.9g,\"sort_depth\":%.9g}",
                    i ? "," : "", unsigned(a.state), a.frame,
                    a.tested_frame == UINT64_MAX ? -1ll : (long long)a.tested_frame, a.late_valid ? "true" : "false",
                    a.late_count, a.late_frame == UINT64_MAX ? -1ll : (long long)a.late_frame, r.rect[i][0],
                    r.rect[i][1], r.rect[i][2], r.rect[i][3], r.z[i], r.sort_depth[i]);
        }
        fprintf(f, "]}");
    }
    fprintf(f,
            "],\"oracle_compared\":%llu,\"oracle_request_diff\":%llu,\"oracle_count_diff\":%llu,\"unavailable\":%llu,"
            "\"door_compared\":%llu,\"door_request_diff\":%llu,\"door_count_diff\":%llu,"
            "\"glow_compared\":%llu,\"glow_request_diff\":%llu,\"glow_count_diff\":%llu,"
            "\"glow_regular_compared\":%llu,\"glow_regular_count_diff\":%llu,\"glow_thin_compared\":%llu,\"glow_thin_count_diff\":%llu}",
            s.audit_compared, s.audit_request_diff, s.audit_count_diff, s.unavailable,
            s.door_compared, s.door_request_diff, s.door_count_diff,
            s.glow_compared, s.glow_request_diff, s.glow_count_diff,
            s.glow_regular_compared, s.glow_regular_count_diff, s.glow_thin_compared, s.glow_thin_count_diff);
    fprintf(f, ",\"model_visibility_layout\":{\"draw\":%u,\"resource\":%u,\"countdown\":%u,\"hide\":%u,\"key\":%u}",
            unsigned(s.model_rule),s.scene?s.scene->transport.resource:0,s.model_skip,s.model_hide,s.model_key);
    fprintf(f, ",\"rigid_eye_visibility\":[");
    bool rigid_comma = false;
    for (const auto &[actor, r] : s.rigid) {
        if (r.answer[0].frame != s.frame) continue;
        fprintf(f, "%s{\"actor\":%u,\"generation\":%llu,\"position\":[%.9g,%.9g,%.9g],\"frame\":%llu,\"states\":[%u,%u],\"counts\":[%u,%u]}",
                rigid_comma ? "," : "", unsigned(actor), r.generation, r.position.x, r.position.y, r.position.z, s.frame,
                unsigned(r.answer[0].state), unsigned(r.answer[1].state), r.answer[0].late_count, r.answer[1].late_count);
        rigid_comma = true;
    }
    fprintf(f, "]");
}
} // namespace xi12::native
