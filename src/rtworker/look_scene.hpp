#pragma once
// our scenery as the sun's rays see it. The renderer fills a ring (rt::Control, protocol.hpp;
// its RtAssets packing) in a mapping the look link makes beside its own; this takes the ring's shapes (one bottom-level
// structure per pose, built once the renderer's upload is complete: a CPU check, never a GPU wait on the look queue,
// which the renderer's own queue may be waiting on; an alpha-tested shape also keeps its buffer, its textures and their
// views for the rays) and its frames of placements (a top-level structure each, built into a fixed ring of reused
// buffers, the previous one kept while they do not change; the last few frames' kept, so each hand-off traces the
// casters sent with its own picture). All recorded on the look helper's own queue; no CPU waits.
// For bounce light every shape keeps its buffer and a view of it, so a ray
// that stops on a surface can read its corners; `parts()` says where each of its parts is in that buffer.
// On a card without ray tracing (rays() false) no structure is built: the shapes and each frame's placements are kept
// for the sun's shadow maps alone (look_maps.hpp), which a card with ray tracing can be asked to use too (want_maps).
#include "protocol.hpp"
#include <d3d12.h>
#include <string>
#include <memory>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>

namespace xi12::look {
class LookScene {
  public:
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    struct Views {     // a block of the heap: 2^size_class views from `first` (UINT32_MAX: none)
        uint32_t first = UINT32_MAX, size_class = 0;
    };
    ~LookScene() { close(); }
    // The ring "<mapping>-scene" on `device`. False: why() says why. Without ray tracing tier 1.1 there it opens for
    // the shadow maps alone (rays() false).
    bool open(const wchar_t *mapping, ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, uint64_t *fence_value);
    bool rays() const { return rays_; }
    // A shape as the shadow maps draw it (its buffer, its parts, its textures' views at views.first + 1 + texture).
    struct Shape {
        ComPtr<ID3D12Resource> blas;                   // every pose's structure, one after another (none without rays)
        std::vector<D3D12_GPU_VIRTUAL_ADDRESS> poses;  // each pose's in it
        ComPtr<ID3D12Resource> source;                 // what a ray reads of a surface it met; alpha-tested: and its textures
        std::vector<ComPtr<ID3D12Resource>> textures;
        Views views;
        bool alpha = false, textured = false;
        uint32_t pose_count = 0;
        float bounds[4]{};                             // rt::AssetSlot::bounds
        std::vector<rt::Geometry> parts;
        uint64_t used = 0;   // the last renderer frame a placement named it
    };
    // One placement for the shadow maps: its shape, pose and fade (255 for a solid shape), and its world matrix as three
    // rows (x', y', z' each a row dotted with (x, y, z, 1)). A frame's are sorted by shape, then pose.
    struct MapCaster {
        uint32_t serial, pose, fade, flags;
        float world[12];
    };
    using MapCasters = std::shared_ptr<const std::vector<MapCaster>>;
    // The placements of the renderer's frame `frame` (or the nearest kept, as tlas()); null: none kept.
    MapCasters casters(uint64_t frame) const;
    const Shape *find(uint32_t serial) const {
        const auto found = shapes_.find(serial);
        return found == shapes_.end() ? nullptr : &found->second;
    }
    // Whether frames keep their placements for the maps (always without rays).
    void want_maps(bool wanted) { maps_wanted_ = wanted; }
    // New assets and placements, recorded and executed on the queue. `completed`: our fence's completed value (what the
    // GPU is past may be released or reused).
    void update(uint64_t completed);
    // The casters for the renderer's frame `frame`: the newest structure built for it or an earlier frame (0: none), and
    // the bias of that frame's texture levels (its sampler's MipLODBias).
    D3D12_GPU_VIRTUAL_ADDRESS tlas(uint64_t frame, float &mip_bias) const;
    // The shapes' views (shader-visible): an instance's InstanceID is its shape's first, the shape's buffer (raw), then,
    // for an alpha-tested shape, one per shape texture (no_parts: an opaque shape without a view; it only blocks); an
    // alpha-tested one's InstanceContributionToHitGroupIndex is its placement's fade. The sun pass binds it, so its own
    // views are a block of it too (take_views; give_back once a generation goes).
    ID3D12DescriptorHeap *heap() const { return heap_.Get(); }
    static constexpr uint32_t no_parts = 0xFFFFFF;
    // Sixteen bytes for each of the heap's views: at a shape's first view plus a part's index, that part's vertices and
    // indices in the shape's buffer (byte offsets), its vertex stride, and its flags (rt::Geometry::flags: two-sided,
    // its colour). Written before the shape's first structure is submitted; always a valid buffer once open.
    D3D12_GPU_VIRTUAL_ADDRESS parts() const { return parts_ ? parts_->GetGPUVirtualAddress() : 0; }
    // The structure tlas(frame) names: its instances' game light (Placement::fill, then fill_light), by instance index.
    D3D12_GPU_VIRTUAL_ADDRESS fills(uint64_t frame) const;
    // The renderer's scene epoch these shapes belong to (a new zone: another).
    uint64_t epoch() const { return epoch_; }
    Views take_views(uint32_t count);
    void give_back(const Views &views);   // free again once the GPU is past what is already submitted
    unsigned instances() const { return instances_; }
    unsigned assets() const { return unsigned(shapes_.size()); }
    const char *why() const { return why_; }
    unsigned result() const { return result_; }
    // The shapes and scenes that failed since the last call, each in words with its result, for the helper's log (the
    // first kSaid of a run; the ring's counts have every one).
    std::vector<std::string> failures() {
        std::vector<std::string> out;
        out.swap(failures_);
        return out;
    }
    void close();

  private:
    struct Pending {   // an asset whose upload the renderer has not finished yet, or whose build waits for memory
        rt::AssetSlot slot;
        ComPtr<ID3D12Resource> source;
        ComPtr<ID3D12Resource> mirror;   // under Wine the bytes as a texture, copied into source before the build (mirror.hpp)
        ComPtr<ID3D12Fence> upload;
        std::vector<ComPtr<ID3D12Resource>> textures;   // an alpha-tested shape's, by its own index
        uint64_t retry = 0;   // after a shortage: built again from this renderer frame
        uint64_t named = 0;   // the last renderer frame that named it (a retry ends once none has for a while)
    };
    struct Top {       // one structure of the top-level ring, made once for max_placements and reused
        ComPtr<ID3D12Resource> input, result, scratch;
        D3D12_RAYTRACING_INSTANCE_DESC *instances = nullptr;   // the input, mapped for good
        ComPtr<ID3D12Resource> fill_input;   // each instance's Placement::fill and fill_light, by its index (fills())
        uint64_t *fills = nullptr;           // ... mapped for good
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList4> list;
        D3D12_GPU_VIRTUAL_ADDRESS address = 0;
        uint64_t frame = 0;        // the renderer frame it was built for: the shapes it names were all used then
        unsigned kept = 0;         // kept frames (built_) that name it
        uint64_t free_after = 0;   // our fence value taken when it left the kept frames: rebuilt once the GPU is past it
    };
    struct Built {     // one frame's casters (the same structure for frames whose placements did not change)
        uint64_t frame;
        int top;       // ring_'s, or -1: none
        float mip_bias;   // the frame's texture-level bias (its FrameSlot.sampler's MipLODBias)
        MapCasters maps;  // its placements for the shadow maps (null: not wanted then)
    };
    struct Retired {   // kept until the GPU is past `value`
        uint64_t value = 0;
        std::vector<ComPtr<ID3D12DeviceChild>> objects;
        std::vector<Views> views;
    };
    struct Memo {      // a frame's placements look each shape up once
        uint64_t pass = 0;
        uint32_t serial = 0;
        Shape *shape = nullptr;
    };
    static constexpr size_t kFramesKept = 6;   // more than the hand-offs in flight, so each finds its own frame's casters
    // The kept frames' structures, and room for two passes' worth (each up to frame_slots frames) let go of whose last
    // traces the GPU may not be past yet.
    static constexpr unsigned kRing = unsigned(kFramesKept) + 2 * rt::frame_slots;
    bool fail(const char *what, HRESULT hr);
    static constexpr unsigned kSaid = 20;
    HRESULT failed(HRESULT hr, const char *format, ...);   // a shape's or scene's failure put in words for failures()
    HRESULT build_asset(Pending &asset);
    HRESULT build_tlas(const rt::FrameSlot &frame, uint64_t completed);
    MapCasters map_casters(const rt::FrameSlot &frame);
    HRESULT make_top(Top &top);
    Shape *shape(uint32_t serial, uint64_t frame);
    HRESULT buffer(UINT64 size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource> &out);
    HRESULT submit(ID3D12GraphicsCommandList4 *list);
    HRESULT unmirror(Pending &asset);
    Retired &retiring();
    void retire(ComPtr<ID3D12DeviceChild> object);
    void retire(Shape &&shape);
    void keep(const Built &built);
    void let_go(const Built &built);
    void drop_scene();
    HANDLE mapping_ = nullptr;
    rt::Control *c_ = nullptr;
    ComPtr<ID3D12Device5> dev_;
    ID3D12CommandQueue *queue_ = nullptr;
    ID3D12Fence *fence_ = nullptr;
    uint64_t *fence_value_ = nullptr;
    std::unordered_map<uint32_t, Shape> shapes_;   // by serial
    uint64_t newest_frame_ = 0;
    std::vector<Pending> pending_;
    Top ring_[kRing];
    unsigned made_ = 0;                            // ring_ structures made so far
    int newest_ = -1;                              // ring_'s newest, or -1: none
    std::vector<D3D12_RAYTRACING_INSTANCE_DESC> last_, next_;   // the newest's instances, and this frame's
    std::vector<uint64_t> last_fills_, next_fills_;                 // ... and their game light
    std::vector<Memo> memo_;
    uint64_t pass_ = 0;
    std::vector<Built> built_;                     // the last few frames', oldest first
    std::vector<Retired> retired_;
    ComPtr<ID3D12DescriptorHeap> heap_;
    ComPtr<ID3D12Resource> parts_;                 // parts(): an upload buffer, mapped for good
    uint32_t *part_values_ = nullptr;
    UINT view_size_ = 0;
    uint32_t views_top_ = 0;                       // views below it were handed out; freed blocks wait in free_views_
    std::vector<uint32_t> free_views_[8];          // by size class (1 to 128 views)
    uint64_t epoch_ = UINT64_MAX;
    unsigned instances_ = 0, result_ = 0;
    bool rays_ = false, maps_wanted_ = false;
    const char *why_ = "not open";
    std::vector<std::string> failures_;
    unsigned failures_said_ = 0;
};
}
