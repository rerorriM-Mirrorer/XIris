#pragma once
// The game's 2D art: its font sheet, the title logo, buttons and icons, drawn as screen quads from ordinary textures.
// The game shrinks it into its menu picture with linear filtering and no mips; plain linear then skips texels, and the
// letters come out thin and notched. 16x filtering shrinks it smoothly, as the game's own renderer draws it (issue 79).
// Art the game shrinks point by point keeps that.
#include <d3d12.h>

inline void smooth_screen_art(D3D12_SAMPLER_DESC &s, bool art) {
    if (art && s.Filter != D3D12_FILTER_ANISOTROPIC && D3D12_DECODE_MIN_FILTER(s.Filter) == D3D12_FILTER_TYPE_LINEAR)
        s.Filter = D3D12_FILTER_ANISOTROPIC, s.MaxAnisotropy = 16;
}
