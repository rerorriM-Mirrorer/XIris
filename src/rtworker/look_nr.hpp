#pragma once
// DLSS 5 (NVIDIA's neural rendering) in the look helper: a trial. NGX's feature 18, in NVIDIA's nvngx_dlssnr.dll, which
// XIris does not ship: a player who has it puts it where nvngx_dlss.dll is. It takes a finished picture (0 to 1, as
// shown on an ordinary screen), its motion, and optionally a mask, and gives the picture back with its light and
// surfaces redone. Our own D3D12 calls through NVIDIA's public NGX SDK; the feature's parameters are set by their names
// (the public SDK has no header for them), the names NVIDIA's DLL itself reads.
#include "look_ngx.hpp"

namespace xi12::look {
// What it is asked for on every evaluate. The starting values are NVIDIA's own in its RTX Remix renderer. What its file
// (nvngx_dlssnr.dll 310.9.16) does with each was tried on saved pictures in December 2026 (the probe below).
struct NrControls {
    float intensity = 1.f;   // 0: the picture as given; 1: DLSS 5's (above 1 the same picture as at 1, below 0 as at 0)
    float tone = 0.3f;       // how far it may change brightness and colour (any number taken: the change grows past 1, the picture noise by 16)
    float structure = 0.7f;  // how far it may change fine shading and surface detail (any number taken, as tone)
    float skin = 0.5f;       // structure on skin alone, where its own mask finds skin (any number taken; nothing without auto_mask)
    int auto_mask = 1;       // NVIDIA's own mask for characters' skin: 0 or 1 (off: skin takes `structure` like everything else)
    int blend = 2;           // how that mask and one of ours combine: 0 ours alone, 1 the mean, 2 the lower, 3 the higher (nothing without a mask of ours)
    unsigned style = 0;      // its look: 0, 1 or 2 (a higher number gives 2)
};

class Nr {
  public:
    // On a started NGX: DLSS 5 available, and its own parameter map. False: why().
    bool start(Ngx &ngx);
    // The feature for pictures of `width` x `height`, recorded on `list` (an open direct list; execute and finish it
    // before the first evaluate; on a failure, release() without executing it). `preset`: its model, 0 NVIDIA's
    // default, 1 the first one (A), 2 October 2026's faster one (B, that file's default); a number its file does not
    // hold gives the default. `passes`: that many features, 1 to kPasses, each with a history of its own, for a model
    // run again on its own picture.
    static constexpr unsigned kPasses = 4;
    bool create(ID3D12GraphicsCommandList *list, unsigned width, unsigned height, unsigned preset = 0, unsigned passes = 1);
    // One evaluate. Inputs in NON_PIXEL_SHADER_RESOURCE, `output` (the picture's size) in UNORDERED_ACCESS.
    //   colour: the finished picture, gamma encoded, 0 to 1, `width` x `height`;
    //   motion: previous minus current, in its own pixels, `motion_w` x `motion_h` (may be smaller than the picture);
    //   depth: near 0, far 1, the motion's size;
    //   mask (may be null): red its strength, green its tone, blue its structure there, each 0 to 1, the picture's size.
    // `pass`: which of its features, 0 the first.
    bool evaluate(ID3D12GraphicsCommandList *list, ID3D12Resource *colour, ID3D12Resource *motion, ID3D12Resource *depth,
                  ID3D12Resource *output, ID3D12Resource *mask, unsigned motion_w, unsigned motion_h, bool reset,
                  const NrControls &c, unsigned pass = 0);
    void release();    // the features, once the GPU is done with them
    void shutdown();   // the features and the parameter map (before NGX's own shutdown); start may follow
    bool started() const { return params_ != nullptr; }
    bool ready() const { return passes_ != 0; }
    unsigned passes() const { return passes_; }
    bool fits(unsigned width, unsigned height, unsigned preset) const {
        return ready() && width_ == width && height_ == height && preset_ == preset;
    }
    unsigned width() const { return width_; }
    unsigned height() const { return height_; }
    const char *why() const { return why_; }
    unsigned result() const { return result_; }
    void *params() const { return params_; }   // NGX's parameter map (the probe sets and reads values by name)

  private:
    bool fail(const char *what, unsigned result);
    Ngx *ngx_ = nullptr;
    void *params_ = nullptr, *handles_[kPasses]{};
    unsigned width_ = 0, height_ = 0, preset_ = 0, passes_ = 0, result_ = 0;
    const char *why_ = "not started";
    char why_text_[200]{};
};

// A developer's tool (look_nr_probe.cpp, built only with -DXIRIS_NR_PROBE=ON): xiris-helper.exe --nr-probe IN.png OUT.png
// [key=value ...] runs DLSS 5 on one saved picture, without the game (no motion).
// Keys: intensity, tone, structure, skin, automask, blend, style, preset, frames, amount (our own step past its picture:
// in + amount x (DLSS 5 - in), 1 its picture), mask=FILE.png, dir=FOLDER (where NVIDIA's DLLs are).
int nr_probe(int argc, wchar_t **argv);
}
