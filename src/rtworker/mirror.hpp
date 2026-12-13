#pragma once
// Under Wine a D3D12 buffer cannot be shared with another process: Wine's D3D12 (vkd3d-proton 3.2) exports only
// textures (GitHub KraturLabs/XIris#8). There a shape's bytes and the bodies' pool cross as a "mirror": an R32_UINT
// texture holding the buffer's bytes row after row, which the helper copies into a buffer of its own.
#include "look_protocol.hpp"
#include <d3d12.h>
#include <cstdint>
#include <utility>
#include <vector>

namespace xi12::mirror {
constexpr uint32_t row_texels = 16384;   // a full row: 64 KB

// The mirror's size for `bytes`: one row of whole 256-byte pieces (a copy's row pitch), or full rows.
inline void size(uint64_t bytes, uint32_t &width, uint32_t &height) {
    const uint64_t texels = bytes > 4 ? (bytes + 3) / 4 : 1;
    width = texels >= row_texels ? row_texels : uint32_t((texels + 63) & ~uint64_t(63));
    height = uint32_t((texels + width - 1) / width);
}

// A mirror to share, in `state`.
inline HRESULT make(ID3D12Device *device, uint32_t width, uint32_t height, D3D12_RESOURCE_STATES state, REFIID iid, void **out) {
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = width;
    d.Height = height;
    d.DepthOrArraySize = d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R32_UINT;
    d.SampleDesc.Count = 1;
    return device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &d, state, nullptr, iid, out);
}

// The bytes a mirror holds (its own buffer's size).
inline UINT64 bytes(ID3D12Resource *mirror) {
    const D3D12_RESOURCE_DESC d = mirror->GetDesc();
    return d.Width * 4 * d.Height;
}

// Rows [first, first + count) between `mirror` and `buffer`, at the same bytes from `offset` (on 512 bytes) in the buffer.
inline void copy(ID3D12GraphicsCommandList *list, ID3D12Resource *mirror, ID3D12Resource *buffer, UINT64 offset, uint32_t first,
                 uint32_t count, bool into_mirror) {
    const UINT width = UINT(mirror->GetDesc().Width);
    D3D12_TEXTURE_COPY_LOCATION t{}, b{};
    t.pResource = mirror;
    t.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    b.pResource = buffer;
    b.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    b.PlacedFootprint.Offset = offset + UINT64(first) * width * 4;
    b.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_UINT, width, count, 1, width * 4};
    if (into_mirror)
        list->CopyTextureRegion(&t, 0, first, 0, &b, nullptr);
    else {
        const D3D12_BOX box{0, first, 0, width, first + count, 1};
        list->CopyTextureRegion(&b, 0, 0, 0, &t, &box);
    }
}

// The rows marked in `rows` (cleared as they go), each run in one copy, between `mirror` and `buffer`: the buffer in COMMON
// before and after, the copy's side meanwhile.
inline void copy_rows(ID3D12GraphicsCommandList *list, ID3D12Resource *mirror, ID3D12Resource *buffer, std::vector<bool> &rows,
                      bool into_mirror) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {buffer, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
                    into_mirror ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COPY_DEST};
    bool any = false;
    for (uint32_t first = 0; first < rows.size();) {
        if (!rows[first]) {
            ++first;
            continue;
        }
        if (!any)
            list->ResourceBarrier(1, &b), any = true;
        uint32_t end = first;
        while (end < rows.size() && rows[end])
            rows[end++] = false;
        copy(list, mirror, buffer, 0, first, end - first, into_mirror);
        first = end;
    }
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    if (any)
        list->ResourceBarrier(1, &b);
}

// `rows` marked for the bytes [at, at + count) of a mirror whose rows hold `row` bytes each.
inline void mark(std::vector<bool> &rows, uint64_t row, uint64_t at, uint64_t count) {
    for (uint64_t r = at / row; count && r <= (at + count - 1) / row && r < rows.size(); ++r)
        rows[r] = true;
}

// The helper's side for a bodies pool: the rows `slot`'s bodies use, from the mirror into our own pool.
inline void copy_bodies(ID3D12GraphicsCommandList *list, ID3D12Resource *mirror, ID3D12Resource *pool, const look::Slot &slot) {
    const D3D12_RESOURCE_DESC d = mirror->GetDesc();
    std::vector<bool> rows(d.Height);
    const uint32_t count = slot.bodies < look::max_bodies ? slot.bodies : look::max_bodies;
    for (uint32_t i = 0; i < count; ++i) {
        const look::Body &b = slot.body[i];
        mark(rows, d.Width * 4, b.positions, uint64_t(b.vertices) * 12);
        mark(rows, d.Width * 4, b.indices, uint64_t(b.index_count) * 4);
    }
    copy_rows(list, mirror, pool, rows, false);
}
}
