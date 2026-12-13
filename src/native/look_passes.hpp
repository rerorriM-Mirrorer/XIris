#pragma once
// the two full-screen passes of our own.
//  - window: the world picture resized to the window image W (an exact copy at 1:1, bilinear like the game's copy, or a
//    sharp Catmull-Rom filter widened by the ratio when shrinking), with the names layer laid over it (premultiplied).
//  - depth: the world depth point-resampled into the names depth at the window's size.
// The caller transitions the resources and restores the device's own bindings afterwards.
#include "native.hpp"
#include <wrl/client.h>

namespace xi12::native {
class LookPasses {
public:
    bool init(Renderer &r);
    bool ready() const { return window_pso_ != nullptr; }
    // Frame generation's names in a made frame: each name's rectangle in the names layer and where the made frame moves it.
    struct MovedNames {
        static constexpr unsigned kMost = 64;
        float rect[kMost][4];    // x0, y0, x1, y1: window pixels (the names layer's)
        float shift[kMost][4];   // x, y, 0, 0
        unsigned count = 0;      // (not in the shader's buffer: a constant)
    };
    // Cel shading (outlines and flat tones): the world's depth as a texture, its size, the lines' weight (0 to 1), their width in
    // pixels of a 1080-line window, the fold lines' strength, the distance lines
    // thin out from (200: never), and the camera projection's _43, _34 and _33 (zeros: not known, no thinning).
    // cel, cel_bands: the flat tones' strength (0: none) and how many; it reads the same depth.
    struct Outline { D3D12_CPU_DESCRIPTOR_HANDLE depth; UINT depth_width, depth_height; float strength, width, detail, fade;
                     float depth_map[3]; float cel, cel_bands;
                     // The motion pass's kind picture (the depth's size), when this frame has one: a character's outline
                     // keeps its full width whatever is behind it.
                     D3D12_CPU_DESCRIPTOR_HANDLE kind; bool has_kind;
                     // This frame's motion picture (the depth's size, made with the kinds): the lines' history follows it,
                     // and a made frame's shapes move along it. fresh: this frame's motion starts afresh (no history).
                     // share: a made frame of frame generation, its share of the way back to the frame before (0: real).
                     D3D12_CPU_DESCRIPTOR_HANDLE motion; bool has_motion, fresh; float share; };
    // Other programs' outlines (actor_outlines.hpp): the rings' mask and its bodies' depth (LookMotion::rings, the
    // window's size); the world depth (the world picture's real size, width x height) and the frame's camera shift it was
    // drawn with (its pixels, y down); the largest ring asked for (pixels of the window, copies round the circle).
    struct Ring { D3D12_CPU_DESCRIPTOR_HANDLE mask, body, depth; UINT width, height; float pixels, samples; float jitter[2]; };
    // A made frame's shapes (o.share): the real frame's depth and kinds, each pixel moved along its own motion by that
    // share, the nearest kept where two land, a gap filled from the background around it. They take the real ones' place
    // in `o`. False: none (no motion, no memory); `o` keeps the real frame's.
    bool move_shapes(Outline &o);
    // layers: frame generation's two interface layers (the window's size; the window image black and white under the
    // game's interface), laid over the result as black + (white - black) x result. moved: a made frame's names, each taken
    // from its rectangle to where it is moved (and none left where it was).
    // A picture of our own: a render target, or (writes) a compute pass's; each with a view to read it.
    struct Picture { Microsoft::WRL::ComPtr<ID3D12Resource> res; D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
                     UINT srv = UINT_MAX, view = UINT_MAX, width = 0, height = 0; bool writes = false; };
    bool make(Picture &p, UINT w, UINT h, DXGI_FORMAT format, bool writes);   // (kept when already that size)
    void drop(Picture &p);   // (once the GPU is past it)
    D3D12_CPU_DESCRIPTOR_HANDLE read(Picture &p);   // ready to read (PIXEL_SHADER_RESOURCE); none made: {}
    // hdr: the world's light also into this HDR world picture (floats: above white kept; made at the window's size).
    // pq: `world` is in HDR10's form with this white over 10000 nits (NVIDIA's made frames, look::between_pq); 0: as is.
    // two_pass: a sharp shrink in two passes (its in-between picture kept for one caller only: the flat window copy).
    void window(D3D12_CPU_DESCRIPTOR_HANDLE target, UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE world,
                UINT world_width, UINT world_height, const D3D12_CPU_DESCRIPTOR_HANDLE *names, bool sharp,
                const float *tint = nullptr, float sharpen = 0.f,   // sharpen: after DLSS, 0 to 1 (1:1 only)
                const D3D12_CPU_DESCRIPTOR_HANDLE *layers = nullptr, const MovedNames *moved = nullptr,
                const Outline *outline = nullptr,
                const D3D12_CPU_DESCRIPTOR_HANDLE *body = nullptr,   // an Invisible body's layer: laid over, what is under it frosted
                Picture *hdr = nullptr, float pq = 0.f, bool two_pass = false, const Ring *ring = nullptr);
    // DLSS's effects mask into `target` (R8): where `after` differs from `before` (both the world picture's size), times `gain`;
    // none where `depth` (the world's, of the size given; null: not asked) holds nothing: the sky.
    bool mask(D3D12_CPU_DESCRIPTOR_HANDLE target, UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE after,
              D3D12_CPU_DESCRIPTOR_HANDLE before, float gain, const D3D12_CPU_DESCRIPTOR_HANDLE *depth = nullptr,
              UINT depth_width = 0, UINT depth_height = 0);
    void depth(D3D12_CPU_DESCRIPTOR_HANDLE target, UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE world_depth,
               UINT world_width, UINT world_height);
    // Frame generation's interface into `target` (a made frame at the window's size): `finished`, the frame as it goes to
    // the screen, wherever it differs from `copied` (the window image the game copied under its interface) by more than
    // `step` (0 to 1, the largest channel); elsewhere `target` is kept.
    bool lay_interface(D3D12_CPU_DESCRIPTOR_HANDLE target, UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE finished,
                   D3D12_CPU_DESCRIPTOR_HANDLE copied, float step);
private:
    void bind(UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE first, D3D12_CPU_DESCRIPTOR_HANDLE second, const float *constants,
              const D3D12_CPU_DESCRIPTOR_HANDLE *more = nullptr,   // more: t2 and t3 (else nothing bound there)
              const MovedNames *moved = nullptr,                   // b1 (else zeros)
              const D3D12_CPU_DESCRIPTOR_HANDLE *depth = nullptr,  // t4: Cel Shading's depth (else nothing bound there)
              const D3D12_CPU_DESCRIPTOR_HANDLE *kind = nullptr,   // t5: the kind picture (else nothing bound there)
              const D3D12_CPU_DESCRIPTOR_HANDLE *motion = nullptr,  // t6: the motion picture (else nothing bound there)
              const D3D12_CPU_DESCRIPTOR_HANDLE *ink = nullptr,     // t7: Cel Shading's lines
              const D3D12_CPU_DESCRIPTOR_HANDLE *before = nullptr,  // t8: their history
              const D3D12_CPU_DESCRIPTOR_HANDLE *body = nullptr,    // t9: an Invisible body's layer (the window pass)
              const D3D12_CPU_DESCRIPTOR_HANDLE *across = nullptr,
              const D3D12_CPU_DESCRIPTOR_HANDLE *rings = nullptr);  // t11 and t12: the rings' mask, then its depth (the window pass) // t10: the sharp shrink's rows (the window pass)
    bool lines(const Outline &o, UINT w, UINT h, const float *constants, D3D12_CPU_DESCRIPTOR_HANDLE &out);
    Renderer *r_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_, move_root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> window_pso_, same_pso_, window_hdr_pso_, across_pso_, depth_pso_, mask_pso_, interface_pso_, ink_pso_,
        steady_pso_, clear_pso_, move_pso_, fill_pso_;
    Picture ink_, steady_[2], shapes_, moved_depth_, moved_kind_;   // Cel Shading's
    Picture across_;                           // the sharp shrink's rows (window, two_pass)
    unsigned steady_now_ = 0;                  // the history: steady_[steady_now_]
    uint64_t steady_frame_ = UINT64_MAX;       // the frame it was written
};
}
