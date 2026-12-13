#pragma once
// The sun's and moon's shadow without ray tracing: shadow maps. Each job that asks for them, before its sun pass, this
// draws from the light what the rays would meet: the placements the renderer sent with the picture's frame
// (LookScene::casters: our scenery, its cut-outs by the ray's own rule, each fading cut-out by its fade) and the bodies
// our main view drew (the bodies pool, look_bodies.hpp), into kCascades depth maps ahead of the camera, each wider
// than the one before. look_sun.hlsl's SHADOW_MAPS build then asks the maps where a ray would have gone: the same
// light, strength, soft edges and light shafts, only the test for a blocker changes. Used on a card without ray tracing,
// or on any card when the renderer asks for it (Slot::sun_maps).
//
// A placement is drawn into a map only when its shape's bounds (rt::AssetSlot::bounds) reach it; each shape's
// placements in one draw a part (the frame's placements come sorted by shape and pose). The maps are the helper's one
// set, drawn and read on its one queue in order, so a job's draws wait for the last job's reads by a barrier alone.
#include "look_protocol.hpp"
#include "look_scene.hpp"
#include <cstdio>
#include <d3d12.h>
#include <vector>
#include <wrl/client.h>

namespace xi12::look {
class LookMaps {
  public:
    static constexpr unsigned kRing = 4;      // the helper's ring of jobs (look_role.cpp): each its own uploads
    static constexpr unsigned kCascades = 4;
    // Texels a side: the nearest map twice as fine as the rest, where the character and the ground round it are.
    static constexpr UINT kSizes[kCascades] = {4096, 2048, 2048, 2048};
    // What look_sun.hlsl reads at t0: the cascades and the first one's view among the scene heap's, then per cascade the
    // world to map rows (u, v: 0 to 1 across it; depth: 0 at the light's end), its texel's width and depth range in
    // world units, and its texels a side.
    struct Cascade {
        float u[4], v[4], depth[4];
        float texel, range, texels, spare;
    };
    struct Info {
        uint32_t count, first_view;
        float spare[2];
        Cascade cascade[kCascades];
    };
    ~LookMaps() { close(); }
    // The pipelines and the maps on `device`, their views in `scene`'s heap (taken back by close()).
    HRESULT open(ID3D12Device *device, LookScene &scene);
    bool ready() const { return root_ != nullptr; }
    // In job slot `r`'s list: the maps for `slot`'s picture. The Info's address (look_sun.hlsl's t0), or 0: no light.
    D3D12_GPU_VIRTUAL_ADDRESS draw(ID3D12GraphicsCommandList *list, const Slot &slot, unsigned r, const wchar_t *mapping, FILE *log);
    void close();

  private:
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    HRESULT upload(UINT64 size, ComPtr<ID3D12Resource> &out, void **mapped);
    ID3D12Resource *pool(const Slot &slot, const wchar_t *mapping, FILE *log);
    ComPtr<ID3D12Device> dev_;
    LookScene *scene_ = nullptr;
    ComPtr<ID3D12RootSignature> root_;
    ComPtr<ID3D12PipelineState> solid_, card_, body_;
    ComPtr<ID3D12Resource> maps_[kCascades];
    ComPtr<ID3D12DescriptorHeap> dsv_;
    UINT dsv_size_ = 0;
    LookScene::Views views_;
    bool reading_ = false;   // the maps were left readable (the last job's sun pass); else ready to draw
    ComPtr<ID3D12Resource> info_;
    uint8_t *info_values_ = nullptr;
    // Per job slot: the placements' rows and fades (a placement's 52 bytes a map it reaches), grown when short.
    ComPtr<ID3D12Resource> instances_[kRing];
    uint8_t *instance_values_[kRing]{};
    UINT64 instance_size_[kRing]{};
    std::vector<float> reach_;   // per placement this job: its bounds in the light's space (x, y, toward the light, radius)
    // The bodies pool: the one opened (its serial), and the last serial that could not be opened (never tried again).
    ComPtr<ID3D12Resource> pool_;
    ComPtr<ID3D12Resource> mirror_;   // under Wine, what was opened: pool_ is then our own copy of it (mirror.hpp)
    uint64_t serial_ = 0, failed_serial_ = 0;
    UINT64 pool_size_ = 0;
    std::vector<ComPtr<ID3D12Resource>> old_pools_;   // let go of once the helper closes (a pool changes with a new link)
    uint64_t jobs_ = 0, draws_ = 0, placed_ = 0;      // for the log, every kLogJobs jobs
};
}
