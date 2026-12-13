#pragma once
// this frame's bodies to the look helper, so the
// ray-traced sun's and moon's shadows fall from characters too. The 32-bit device has no ray tracing, and the scene
// ring's shapes are immutable and its top structure built from frames published at frame start, so bodies have a path
// of their own: one shared buffer (the pool, made on first use per link, named "<link>-g<serial>-bodies") holds, per
// body, its positions as our main view drew them and its triangle list. At the cut, before the hand-off's submission,
// the positions of each body that casts are copied GPU to GPU into its block when its pose changed since the last
// copy, a new triangle list is made and uploaded when its parts or passes changed, and the slot gets the table the
// helper builds its structure from (look::Body). The renderer's queue waits for the helper's job before any later
// work, so a block may be rewritten at the next cut and a freed one reused at once. Which body gets what, and what the
// pool's room goes to, is sun_bodies.hpp's SunBodyLedger (tested offline).
//
// Which bodies: those our main view drew this frame, the nearest kSunBodyCap to the eye, nearest first, each from
// exactly the buffer it was drawn from (no body is skinned again for this, and none casts from another frame's copy). A
// body the game drew itself (its parts stale) casts nothing that frame; a body just off screen casts nothing yet (no
// posing of bodies the main view did not draw). A fading body casts by its alpha against the sun pass's dither.
// Cut-outs on bodies (hair cards, capes) cast solid.
#include "sun_bodies.hpp"
#include "../rtworker/look_protocol.hpp"
#include <DirectXMath.h>
#include <d3d12.h>
#include <memory>
#include <vector>
#include <wrl/client.h>

namespace xi12::native {
struct SunBodySource;
struct SceneRegistry;
class OwnedActorRenderer;
class Renderer;
class LookLink;
class SunBodyPool {
  public:
    struct Stats {   // since the last log line
        uint64_t frames = 0, stale = 0, reposed = 0, list_triangles = 0;
        double ms = 0, most_ms = 0;   // the render thread's time for it (the bodies' walk included)
    };
    ~SunBodyPool();
    // At the cut, on the renderer's open list, before the hand-off's submission: the bodies our main view drew this frame
    // (`actors`, OwnedActorRenderer::sun_casters) into the pool and `slot`'s table, the nearest to `eye` first. Nothing
    // (slot.bodies_pool 0) when the pool cannot be made, or the helper could not open it.
    void frame(Renderer &r, LookLink &link, OwnedActorRenderer &actors, const SceneRegistry &scene, const DirectX::XMFLOAT3 &eye,
               look::Slot &slot);
    // A frame in which no body casts (the sun not traced, the switch off): the records kept kSunBodyKeepFrames go; the
    // pool stays for an instant return.
    void idle(uint64_t frame) { ledger_.idle(frame + 1); }
    void release(Renderer &r);   // the pool and every record (the link went, or the renderer stops)
    const Stats &stats() const { return stats_; }
    const SunBodyLedger::Stats &ledger() const { return ledger_.stats(); }
    void reset_stats() { stats_ = {}; ledger_.reset_stats(); }
    uint32_t used() const { return ledger_.used(); }
    size_t records() const { return ledger_.records(); }
    // The last frame's slot bodies, in the slot's order: each one's actor and where it stands (an effect's light passes
    // its own character's body: effect_lights.inl).
    struct Cast { uintptr_t actor; DirectX::XMFLOAT3 at; };
    const std::vector<Cast> &cast() const { return cast_; }

  private:
    struct Sink;
    bool make(Renderer &r, LookLink &link);
    void drop_pool(Renderer &r);
    uint64_t describe(const SunBodySource &b);   // its topology (0: its parts cannot be read here), its parts into parts_
    uint32_t colour(const SunBodySource &b);     // its colour as rays see it (0xRRGGBB): its textures' averages by their triangles
    Microsoft::WRL::ComPtr<ID3D12Resource> pool_;
    Microsoft::WRL::ComPtr<ID3D12Resource> mirror_;   // under Wine, what the helper opens instead (mirror.hpp)
    std::vector<bool> rows_;                           // ... and its rows written this frame
    HANDLE handle_ = nullptr;
    uint64_t link_ = 0, serial_ = 0;   // the link it was made for, its serial (0: none)
    bool failed_ = false;              // none for this link: it could not be made, or the helper could not open it
    SunBodyLedger ledger_;
    std::vector<SunBodySource> sources_;   // this frame's, cleared at the cut (nothing of them kept past it)
    std::vector<Cast> cast_;
    std::vector<SunBodyIn> ins_;
    std::vector<SunBodyPart> parts_;
    std::vector<SunBodyPass> passes_;
    std::vector<uint32_t> pass_start_, list_;
    struct Copy {     // a body's positions into its block
        ID3D12Resource *from;
        UINT64 offset;
        uint32_t to, bytes;
        D3D12_RESOURCE_STATES *state;   // the source's (nullptr: an upload heap's, always readable)
    };
    std::vector<Copy> copies_;
    std::vector<D3D12_RESOURCE_BARRIER> barriers_;
    Stats stats_;
};
}
