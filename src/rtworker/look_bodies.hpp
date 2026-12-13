#pragma once
// the bodies that cast the sun's shadow in a hand-off's
// picture, as its rays see them. The renderer copies, at the cut, the positions each body our main view drew this frame
// was drawn from into the bodies pool (one shared buffer per link, "<mapping>-g<serial>-bodies"; triangle lists once per
// topology) and lists them in the slot (look::Body). In the job for that hand-off, before the sun pass, this opens the
// pool the first time its serial comes (a serial it cannot open casts nothing, is not tried again, and is named in
// Control::bodies_refused so the renderer stops its bodies' work), builds one bottom structure with one geometry per
// body (opaque, or a candidate while it fades) and one top structure over it, and fills the fades the pass reads by
// geometry index. Rebuilt every job, never kept: a body that moved or left casts where it is
// now or not at all. The renderer's queue waits for each job before its next copies, so the pool needs no fence of its
// own; the arenas are reused job after job on the helper's one queue (a UAV barrier first), grown by doubling, and what
// they replace goes once the queue is past it.
#include "look_protocol.hpp"
#include <cstdio>
#include <d3d12.h>
#include <vector>
#include <wrl/client.h>

namespace xi12::look {
class LookBodies {
  public:
    static constexpr unsigned kRing = 4;   // the helper's ring of jobs (look_role.cpp); each has its own fades and top structure
    ~LookBodies() { close(); }
    // Each job slot's fades, top structure and timestamps on `device`. `fence` and `fence_value`: the helper's queue's
    // (what a grown arena or a new pool replaces waits for it); `control`: where the build times go.
    HRESULT open(ID3D12Device *device, ID3D12Fence *fence, const uint64_t *fence_value, Control *control);
    bool ready() const { return dev_ != nullptr; }
    // In job slot `r`'s list, before the sun pass: `slot`'s bodies built (the pool opened by `mapping`'s name the first
    // time its serial comes). The top structure's address, or 0: nothing casts in this picture. `log`: the helper's.
    D3D12_GPU_VIRTUAL_ADDRESS build(ID3D12GraphicsCommandList4 *list, const Slot &slot, unsigned r, const wchar_t *mapping, FILE *log);
    // The fades of job slot `r` (one uint32 per geometry of its bottom structure): always a valid buffer once open.
    D3D12_GPU_VIRTUAL_ADDRESS fades(unsigned r) const;
    // The last build's number for the slot's body `body` (its geometry in the bottom structure), 255: not built.
    uint32_t geometry_of(uint32_t body) const { return body < max_bodies ? numbers_[body] : 255u; }
    void collect(unsigned r);          // job slot `r` has run: its build's GPU time into the control block
    void retire(uint64_t completed);   // what our queue is past goes
    void close();

  private:
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    D3D12_GPU_VIRTUAL_ADDRESS record(ID3D12GraphicsCommandList4 *list, const Slot &slot, unsigned r, const wchar_t *mapping, FILE *log);
    HRESULT grow(ComPtr<ID3D12Resource> &buffer, UINT64 &size, UINT64 need, D3D12_RESOURCE_STATES state);
    HRESULT buffer(UINT64 size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource> &out);
    void retire_later(ComPtr<ID3D12Resource> object);
    struct Retired {
        uint64_t value;
        ComPtr<ID3D12Resource> object;
    };
    ComPtr<ID3D12Device5> dev_;
    ID3D12Fence *fence_ = nullptr;
    const uint64_t *fence_value_ = nullptr;
    Control *c_ = nullptr;
    // The pool: the one opened (its serial), and the last serial that could not be opened (never tried again).
    ComPtr<ID3D12Resource> pool_;
    ComPtr<ID3D12Resource> mirror_;   // under Wine, what was opened: pool_ is then our own copy of it (mirror.hpp)
    uint64_t serial_ = 0, failed_serial_ = 0;
    UINT64 pool_size_ = 0;
    // The bottom structure's arena and the scratch of its build, shared by the jobs (one at a time on the queue).
    ComPtr<ID3D12Resource> blas_, scratch_;
    UINT64 blas_size_ = 0, scratch_size_ = 0;
    // Per job slot: the fades and the top structure's one instance (upload, mapped), its result and scratch (one buffer
    // each, a slice per job slot), timestamps around the build.
    ComPtr<ID3D12Resource> fades_, instances_, tlas_, tlas_scratch_;
    uint32_t *fade_values_ = nullptr;
    D3D12_RAYTRACING_INSTANCE_DESC *instance_values_ = nullptr;
    UINT64 tlas_each_ = 0, tlas_scratch_each_ = 0;
    ComPtr<ID3D12QueryHeap> queries_;
    ComPtr<ID3D12Resource> readback_;
    const uint64_t *ticks_ = nullptr;
    bool timed_[kRing]{};
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometry_;
    uint8_t numbers_[max_bodies]{};   // geometry_of's
    std::vector<Retired> retired_;
    // The log every 600 jobs with the sun whose hand-off names a pool: the jobs so far; since the last line the builds
    // recorded, their bodies and triangles, the bodies left out (outside the pool, no triangles); at the last line the
    // builds timed, their ticks and the bodies' rays.
    uint64_t jobs_ = 0, recorded_ = 0, recorded_bodies_ = 0, recorded_triangles_ = 0, refused_ = 0;
    uint64_t logged_builds_ = 0, logged_ticks_ = 0, logged_rays_ = 0;
};
}
