#pragma once
// the motion picture, made at Stage 1's cut (the game's
// final copy) without touching anything the game draws.
//  - camera pass: every pixel gets the motion the camera alone gives it, rebuilt from the world depth (the sky, depth 1,
//    is infinitely far: rotation only); the same pass writes the depth DLSS will be given (R32_FLOAT);
//  - replay: what our main view drew that moved since the frame it was last shown (characters, doors, ride-zone pieces,
//    swaying plants) is drawn again exactly as it was rasterized, with its previous positions, and writes only where
//    it is the visible surface;
//  - the check views (motion, error, depth, kind) and the error measure (motion stats).
// Motion is previous minus current, in real pixels of the world picture, y down, unjittered (DLSS's convention).
#include "native.hpp"
#include <DirectXMath.h>
#include <wrl/client.h>
#include <unordered_map>
#include <vector>

namespace xi12::native {
enum MotionKind : uint32_t { MotionCamera = 0, MotionCharacter, MotionScenery, MotionWind, MotionKinds };

// One surface drawn again into the motion picture: its positions now and as last shown (the position streams it was drawn
// with), the world matrices of both (identity for bodies, whose positions are in world space), and the depth bias of
// its draw (steps of the depth buffer toward the camera). A cut-out surface (scenery alpha mode 1: leaves, grass) also
// carries what its cut-out needs (its attribute stream: vertex colour and texture coordinates; its base texture; the
// sampler's clamp choice), so the replay covers exactly the pixels the draw covered.
struct MotionDraw {
    D3D12_VERTEX_BUFFER_VIEW current, previous;
    D3D12_INDEX_BUFFER_VIEW indices;
    D3D_PRIMITIVE_TOPOLOGY topology;
    UINT first, count;
    DirectX::XMFLOAT4X4 world, previous_world;
    MotionKind kind;
    float bias;
    const void *owner;
    D3D12_VERTEX_BUFFER_VIEW attributes{};
    D3D12_CPU_DESCRIPTOR_HANDLE texture{};
    uint32_t cut = 0, clamp = 0;   // cut: 0 none, 1 the base map's alpha, 2 alpha 1 (a plain surface without a texture)
    uint32_t ring = 0;   // the rings' mask (LookMotion::rings): the outline's colour, ARGB
};

// What the main view drew this frame that moved since it last showed it. Filled while the main view draws into the world
// picture; drawn and cleared at the cut.
struct MotionSink {
    uint64_t frame = UINT64_MAX;   // the frame being recorded
    std::vector<MotionDraw> draws;
    // Scenery that can move (doors, levers, lifts, ride-zone and rigid pieces, posed plants): what the main view showed of
    // each piece in the frame it was last drawn, and in the frame before that.
    struct Shown {
        uint64_t generation = 0, frame = UINT64_MAX;
        const void *asset = nullptr; unsigned pose = 0; DirectX::XMFLOAT4X4 world{};
        bool before = false;   // `before_*` is what the previous frame showed (same piece, frame - 1)
        const void *before_asset = nullptr; unsigned before_pose = 0; DirectX::XMFLOAT4X4 before_world{};
    };
    std::unordered_map<uint64_t, Shown> shown;
    // The moving zone (ship, barge, airship): its matrix this frame and the last, so a moving piece has its previous place
    // whether or not it was drawn last frame (previous world = world x inverse(now) x before).
    DirectX::XMFLOAT4X4 moving_now{}, moving_step{};
    uint64_t moving_frame = UINT64_MAX;
    bool moving_ready = false, moving_still = false;
    float moving_travel = 0;   // how far the zone's origin moved since last frame (statistics)
    uint64_t bodies = 0, bodies_moved = 0, bodies_unseen = 0, bodies_cpu = 0;   // this frame's main-view bodies
    // Bodies other programs asked to outline (actor_outlines.hpp), as drawn this frame, and the largest ring asked for.
    std::vector<MotionDraw> rings;
    float ring_pixels = 0; uint32_t ring_samples = 0;
    D3D12_SAMPLER_DESC cut_samplers[2]{};   // the scenery's base-map sampler, wrapping and clamped, for cut-outs
    // The piece's record for this frame. At its first surface this frame, the earlier frame becomes `before`.
    Shown &piece(uint64_t key, uint64_t generation, const void *asset, unsigned pose, const DirectX::XMFLOAT4X4 &world);
    void moving(const DirectX::XMFLOAT4X4 &now);   // before the main view draws the scenery
    void forget(const void *owner);   // a body re-posed after the main view drew it: its record no longer holds
    void begin(uint64_t f);           // a new world frame
};

// Per-frame inputs of the passes, in the shader's layout.
struct MotionFrame {
    float size[4];          // real width, height, 1/width, 1/height of the world picture
    float projection[4];    // this frame's P._11, P._22, P._31, P._32
    float depth_map[4];     // P._43, P._34*P._33, P._34, 1 when the frame starts fresh (zero motion)
    DirectX::XMFLOAT4X4 relative;              // this frame's view space to last frame's view space
    DirectX::XMFLOAT4X4 previous_projection;
    float view[4];          // check view, motion made this frame, previous picture kept, one step of the world depth
    // the camera shift this frame's world draws took (xy) and the one the kept previous picture took (zw), in
    // real pixels of the world picture, x right, y down. The motion itself stays unshifted (DLSS's convention).
    float jitter[4];
};
static_assert(sizeof(MotionFrame) <= 256, "the frame constants share one 256-byte block with nothing else");

// The error over a statistics run, in the same frames and against the same copy of last frame's picture: the largest
// colour channel difference (8-bit steps) between this frame's pixel and last frame's picture at the place a motion says
// it came from (re-sampled with Catmull-Rom), for our motion, the camera's motion alone, no motion, and our motion with
// its own part (ours minus the camera's) reversed: the same re-sample at the same distance, so right vectors must beat it
// whatever the re-sample costs. Per kind, and per class of the pixel's own motion (the length of ours minus the camera's):
// none (under 0.05 pixels, and every camera-only pixel), under 0.25, under 0.5, under 1, and 1 pixel or more.
struct MotionStats {
    static constexpr unsigned measures = 4, classes = 5, bins = 64;   // bins: 1 step up to 31, then 7 steps
    static unsigned bin_top(unsigned b) { return b < 32 ? b : 32 + 7 * (b - 32) + 6; }      // largest value in bin b
    static double bin_middle(unsigned b) { return b < 32 ? double(b) : 32 + 7 * (b - 32) + 3.0; }
    uint64_t frames = 0, pixels[MotionKinds][classes]{}, sum[measures][MotionKinds][classes]{};
    uint64_t histogram[measures][MotionKinds][classes][bins]{};
    uint64_t skipped = 0;   // pixels whose place in last frame's picture fell outside it (the camera shift's edge)
};

class LookMotion {
public:
    bool init(Renderer &r);
    void shutdown();
    void release();   // the pictures and read-backs (motion switched off); the passes stay
    // The motion, kind and depth pictures at the world picture's real size. `made`: they were (re)made, start fresh.
    // With `motion` and `depth` (the look helper's shared pair at this size, look_link.cpp: VR's eyes', and flat's once
    // the helper has it open) those two are drawn in place, and hand_over gives them to the helper; without, in
    // pictures of our own (flat's motion is also made without the helper: the check views, the outlines).
    bool size(UINT width, UINT height, bool &made, ID3D12Resource *motion = nullptr, ID3D12Resource *depth = nullptr);
    // In place: this frame's motion and depth go to COMMON for the helper's job (false: they are not the helper's).
    bool hand_over();
    bool in_place() const { return motion_.shared && depth_.shared; }
    // Every upload of the camera pass and the replay, before anything is bound (an upload may submit the list).
    bool prepare(const MotionFrame &f, const std::vector<MotionDraw> &draws, const DirectX::XMFLOAT4X4 &vp,
                 const DirectX::XMFLOAT4X4 &previous_vp, const D3D12_SAMPLER_DESC (&cut_samplers)[2]);
    void camera(D3D12_CPU_DESCRIPTOR_HANDLE depth);
    // Right after camera(), whose targets and bindings it uses. Returns the number of surfaces drawn again.
    size_t replay(const std::vector<MotionDraw> &draws);
    // A check view at the world picture's size; its picture is then resized into the window like the world picture.
    D3D12_CPU_DESCRIPTOR_HANDLE view(const MotionFrame &f, D3D12_CPU_DESCRIPTOR_HANDLE world);
    // The world picture kept for the next frame's error view and statistics, with the camera shift it was drawn with.
    bool keep(ID3D12Resource *world, D3D12_RESOURCE_STATES &state, DXGI_FORMAT srv_format, const float (&jitter)[2]);
    // The kind picture (each pixel's MotionKind over 255, the world picture's real size) made readable. False: there is none.
    bool kind_picture(D3D12_CPU_DESCRIPTOR_HANDLE &out) { if (!kind_.res) return false; read(kind_); out = srv(kind_); return true; }
    // Other programs' outlines (actor_outlines.hpp): the bodies asked for, where nothing nearer stands in front of them
    // (the world depth), into the rings' mask at the window's size and without the frame's camera shift, so the rings
    // stand still under DLSS and FSR: the outline's colour times its opacity, and the opacity (0 elsewhere), and the
    // body's depth and number. After replay(), in the same frame. False: no mask this frame.
    bool rings(const std::vector<MotionDraw> &draws, const DirectX::XMFLOAT4X4 &vp, D3D12_CPU_DESCRIPTOR_HANDLE depth,
               UINT window_width, UINT window_height);
    bool rings_pictures(D3D12_CPU_DESCRIPTOR_HANDLE &mask, D3D12_CPU_DESCRIPTOR_HANDLE &depth, UINT w, UINT h) {
        if (!rings_.res || !rings_depth_.res || rings_.width != w || rings_.height != h) return false;
        read(rings_); read(rings_depth_); mask = srv(rings_); depth = srv(rings_depth_); return true;
    }
    // The motion picture (each pixel's place last frame minus now, in its pixels, y down) made readable, the same way.
    bool motion_picture(D3D12_CPU_DESCRIPTOR_HANDLE &out) { if (!motion_.res) return false; read(motion_); out = srv(motion_); return true; }
    bool kept() const { return kept_; }
    const float *kept_jitter() const { return kept_jitter_; }
    void forget_kept() { kept_ = false; }
    // One frame of statistics (read back without waiting); collect adds what the GPU has finished.
    bool measure(const MotionFrame &f, D3D12_CPU_DESCRIPTOR_HANDLE world);   // false: nothing measured this frame
    void collect(MotionStats &totals);
    size_t measuring() const { return pending_.size(); }
    // A new run: earlier read-backs still in flight are kept for reuse (their copies finish before any later one).
    void drop_measures() { for (auto &p : pending_) spare_readbacks_.push_back(std::move(p.readback)); pending_.clear(); }
private:
    struct Picture {
        Microsoft::WRL::ComPtr<ID3D12Resource> res;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
        UINT rtv = UINT_MAX, srv = UINT_MAX, width = 0, height = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        bool shared = false;   // the look helper's (size's in place), not made here
    };
    bool make(Picture &p, UINT w, UINT h, DXGI_FORMAT format, DXGI_FORMAT srv_format, bool target);
    void release_rings();
    bool take(Picture &p, ID3D12Resource *res, UINT w, UINT h, DXGI_FORMAT format);
    void drop(Picture &p);
    void read(Picture &p);
    D3D12_CPU_DESCRIPTOR_HANDLE srv(const Picture &p) const { return r_->srv_cpu.at(p.srv); }
    D3D12_CPU_DESCRIPTOR_HANDLE srv_or_null(const Picture &p) const { return p.res ? srv(p) : r_->null_srv_2d; }
    void bind(D3D12_GPU_VIRTUAL_ADDRESS frame, const D3D12_CPU_DESCRIPTOR_HANDLE (&table)[5], UINT width, UINT height);
    Renderer *r_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_, stats_root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> camera_pso_, replay_pso_, view_pso_, stats_pso_, rings_pso_;
    Picture motion_, kind_, depth_, view_, kept_picture_, rings_, rings_depth_;
    Microsoft::WRL::ComPtr<ID3D12Resource> rings_z_;   // the rings' depth test (the nearest outlined body), and its view
    UINT rings_dsv_ = UINT_MAX;
    MotionFrame frame_{};   // this frame's, as prepare() uploaded it
    bool kept_ = false;
    float kept_jitter_[2]{};
    D3D12_GPU_VIRTUAL_ADDRESS frame_constants_ = 0;
    std::vector<D3D12_GPU_VIRTUAL_ADDRESS> draw_constants_;   // per replayed draw (repeated when the matrices repeat)
    std::vector<D3D12_GPU_DESCRIPTOR_HANDLE> draw_textures_;  // per replayed draw: its cut-out texture table (or the empty one)
    D3D12_GPU_DESCRIPTOR_HANDLE cut_samplers_[2]{}, no_texture_{};
    D3D12_VERTEX_BUFFER_VIEW no_attributes_{};   // zeros, for surfaces without an attribute stream (bodies)
    Microsoft::WRL::ComPtr<ID3D12Resource> totals_;
    D3D12_RESOURCE_STATES totals_state_ = D3D12_RESOURCE_STATE_COMMON;
    struct Pending { Microsoft::WRL::ComPtr<ID3D12Resource> readback; uint64_t fence; };
    std::vector<Pending> pending_;
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> spare_readbacks_;
};
}
