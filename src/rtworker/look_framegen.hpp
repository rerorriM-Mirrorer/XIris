#pragma once
// One frame generator in the look helper: NVIDIA's DLSS Frame Generation (look_fg.hpp) or AMD's FSR Frame Generation
// (look_fsr.hpp), whichever the generation names (Generation::before's GenerationBetweenFsr). Either makes the frames
// between the last result and this one into the generation's "between" pictures; neither presents nor paces (the
// renderer does).
#include <d3d12.h>

namespace xi12::look {
class Framegen {
  public:
    // The camera the makers read (row vectors, D3D's order; no camera shift in any of them).
    struct Camera {
        float view_to_clip[16], clip_to_view[16], clip_to_prev_clip[16], prev_clip_to_clip[16];
        float position[3], up[3], right[3], forward[3];
        float near_plane, far_plane, fov, aspect;   // fov: vertical, radians; aspect: width over height
    };
    virtual ~Framegen() = default;
    // The feature for pictures of `width` x `height` in `format` (the result's), with motion and depth at the render
    // size, recorded on `list` where it needs one (an open direct list; execute and finish it before the first evaluate;
    // on a failure, release() without executing it).
    virtual bool create(ID3D12GraphicsCommandList *list, unsigned width, unsigned height, unsigned format, unsigned render_w,
                        unsigned render_h) = 0;
    // One evaluate: the frame between the last evaluate's `picture` and this one's, into `between`. Inputs in
    // NON_PIXEL_SHADER_RESOURCE, `between` (the picture's size and format) in UNORDERED_ACCESS. `picture`: our result, gamma
    // encoded, 8-bit UNORM, or an HDR world's (float past 1; NVIDIA's: HDR10's form, look_protocol.hpp's between_pq); motion: previous minus current, render pixels, unshifted; depth near 0, far 1; the shift:
    // render pixels, x right, y down. `reset`: the two pictures are not neighbours. `frame`: rises by one each hand-off.
    // `disable` (NVIDIA's only; a buffer of 4 bytes or more in UNORDERED_ACCESS): true written into its first byte when
    // the made frame should not be shown. `count` frames between two (1 at 2x), this one the `index`th (1 to count).
    virtual bool evaluate(ID3D12GraphicsCommandList *list, ID3D12Resource *picture, ID3D12Resource *motion, ID3D12Resource *depth,
                          ID3D12Resource *between, const Camera &camera, float jitter_x, float jitter_y, bool reset,
                          unsigned long long frame, ID3D12Resource *disable = nullptr, unsigned count = 1, unsigned index = 1) = 0;
    virtual void release() = 0;                // the feature, once the GPU is done with it
    virtual bool ready() const = 0;            // made
    virtual const char *name() const = 0;      // "NVIDIA" or "AMD", for the logs
    // Made for these sizes and pictures.
    bool fits(unsigned width, unsigned height, unsigned render_w, unsigned render_h, unsigned format) const {
        return ready() && width_ == width && height_ == height && render_w_ == render_w && render_h_ == render_h && format_ == format;
    }
    unsigned most() const { return most_; }   // frames between two it makes (1: 2x only)
    unsigned result() const { return result_; }   // the vendor's last code

  protected:
    unsigned width_ = 0, height_ = 0, render_w_ = 0, render_h_ = 0, most_ = 1, result_ = 0, format_ = 0;
    bool hdr_ = false;   // an HDR world's pictures (AMD's: float; NVIDIA's: HDR10's form): light above white, the maker told so
};
}
