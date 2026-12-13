#pragma once
// One view's upscaler in the look helper: NVIDIA's DLSS (look_sr.hpp) or AMD's FSR (look_fsr.hpp), whichever the generation
// names (Generation::upscaler). Both take the same pictures and modes (SrDlaa ... SrPerformance; at SrDlaa FSR is its
// native anti-aliasing), so the helper makes, runs and lets go of either through this.
#include "look_protocol.hpp"
#include <d3d12.h>

namespace xi12::look {
class Upscaler {
  public:
    // One evaluate's inputs, in NON_PIXEL_SHADER_RESOURCE; `output` in UNORDERED_ACCESS. Colour: our 8-bit UNORM world
    // picture (gamma encoded, LDR); motion: previous minus current, render pixels, unshifted; depth near 0, far 1; the
    // shift: render pixels, x right, y down, as applied to the picture; bias (R8, may be null): where this frame's colour
    // is to be trusted over the history (the effects mask). `projection` (row vectors, the slot's) is FSR's: its camera's
    // near, far and height of view.
    struct Inputs {
        ID3D12Resource *colour, *motion, *depth, *output, *bias;
        unsigned render_w, render_h;
        float jitter_x, jitter_y;
        bool reset;
        const float *projection;
    };
    virtual ~Upscaler() = default;
    // The feature for `mode` (render size to output size), recorded on `list` where it needs one (an open direct list;
    // execute and finish it before the first evaluate; on a failure, release() without executing it).
    // hdr: the picture's light may pass 1 (GenerationHdr).
    virtual bool create(ID3D12GraphicsCommandList *list, unsigned render_w, unsigned render_h, unsigned output_w,
                        unsigned output_h, unsigned mode, bool hdr) = 0;
    virtual bool evaluate(ID3D12GraphicsCommandList *list, const Inputs &in) = 0;
    virtual void release() = 0;                   // the feature, once the GPU is done with it
    virtual bool ready() const = 0;               // made
    virtual unsigned long long memory() = 0;      // its video memory (0 if unknown)
    virtual const char *name() const = 0;         // "DLSS" or "FSR", for the logs
    virtual uint32_t kind() const = 0;            // UpscalerDlss or UpscalerFsr
    // Made for these pictures: the upscaler, the mode and the sizes the generation names.
    bool fits(const Generation &g) const {
        return ready() && kind() == generation_upscaler(g) && mode_ == g.dlss && render_w_ == g.render_width && render_h_ == g.render_height &&
               output_w_ == g.result_width && output_h_ == g.result_height && hdr_ == ((g.before & GenerationHdr) != 0);
    }
    unsigned result() const { return result_; }   // the vendor's last code

  protected:
    unsigned mode_ = 0, render_w_ = 0, render_h_ = 0, output_w_ = 0, output_h_ = 0, result_ = 0;
    bool hdr_ = false;
};
}
