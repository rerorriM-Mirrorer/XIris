// the look helper's role ("The helper process" and
// "Revisions"). It opens the renderer's objects, serves every hand-off n in order on its own queue (Wait(inputs, n), its
// job, Signal(done, n)) and, at Stage 4, its job is a plain copy of the world picture, or the copy with a marked corner.
// Slow first-time work (opening, checking, compiling, one warm-up dispatch) happens before a generation is
// acknowledged, so the renderer's stall clock never counts it.
#include "look_role.hpp"
#include "../front/log_trim.hpp"
#include "look_protocol.hpp"
#include "look_relay.hpp"
#include "look_open.hpp"
#include "look_map_axes.hpp"
#include "look_upscale.hpp"
#ifdef XI12_NGX
#include "look_sr.hpp"
#include "look_rr.hpp"
#include "look_fg.hpp"
#include "look_nr.hpp"
#endif
#ifdef XI12_FFX
#include "look_fsr.hpp"
#endif
#ifdef XI12_SUN
#include "look_bodies.hpp"
#include "look_maps.hpp"
#include "look_scene.hpp"
#include "look_sun_cs.h"   // look_sun.hlsl, compiled at build time (shader model 6.5)
#include "look_sun_maps_main_cs.h"     // ... built with SHADOW_MAPS (shader model 6.0: no rays), its sun pass
#include "look_sun_maps_shafts_cs.h"   // ... and its light shafts' walk
#include "look_sun_lamps_cs.h"   // ... its `lamps` program (lamps and torches as our own lights)
#include "look_bounce_meters_cs.h"   // look_bounce.hlsl's four programs, the same way
#include "look_bounce_view_cs.h"
#include "look_bounce_truth_cs.h"
#include "look_bounce_traced_cs.h"   // ... path tracing's program
#include "look_bounce_mirrors_cs.h"  // ... ray tracing's water mirror
#include "look_bounce_wipe_cs.h"
#include "look_soft_across_cs.h"   // look_soft.hlsl's six programs, the same way
#include "look_soft_air_cs.h"      // ... path tracing's last step for the air
#include "look_soft_compose_cs.h"
#include "look_sun_occlusion_cs.h"   // look_sun.hlsl's `occlusion` program (contact shading's rays)
#include "look_soft_occlude_across_cs.h"
#include "look_sun_shafts_cs.h"      // ... and its `shafts` program (light shafts' walk through the air)
#include "look_soft_spread_cs.h"
#include "look_soft_tidy_cs.h"
#include "look_clean_gather_cs.h"   // look_clean.hlsl's four programs (path tracing's own grain remover)
#include "look_clean_spread_cs.h"
#include "look_clean_smooth_cs.h"
#include "look_clean_finish_cs.h"
#include "look_clean_prepare_cs.h"   // ... and AMD's Ray Regeneration's pictures from ours
#include "look_clean_add_cs.h"       // ... and ray tracing's reflections laid back on (mirror_clean)
#include "look_pq_cs.h"              // look_pq.hlsl: an HDR world's result in HDR10's form, for NVIDIA's frame generation
#endif
#include <cmath>
#include <cstdarg>
#include <share.h>
#include <string>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <memory>
#include <thread>
#include <tuple>
#include <vector>
using Microsoft::WRL::ComPtr;

namespace xi12::look {
namespace {
const char kShader[] = R"(
Texture2D<float4> colour : register(t0);
Texture2D<float4> dlss : register(t1);     // DLSS's picture: the job's base instead of colour when mode has bit 8
Texture2D<float4> sunlit : register(t2);   // the sun pass's picture: the base instead of colour when mode has bit 16
RWTexture2D<float4> result : register(u0);
cbuffer job : register(b0) { uint mode, width, height, unused, source_width, source_height; };
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= width || id.y >= height) return;
    const uint m = mode & 7;
    // The game's picture is enlarged (nearest) when the result is bigger and DLSS did not run: always a whole picture.
    const uint2 at = id.xy * uint2(source_width, source_height) / uint2(width, height);
    float4 c = (mode & 8) ? dlss[id.xy] : (mode & 16) ? sunlit[at] : colour[at];
    if (m == 2 && id.x < 64 && id.y < 64) c = float4(1, 0, 1, 1);
    result[id.xy] = c;
}
)";
#ifdef XI12_NGX
// DLSS 5's own passes (look_nr.hpp): our finished picture made its model's size where that is smaller (`down`), the broad
// part of its change of brightness (`spread`), and its change mixed onto our full-size picture (`mix`). At full size
// with nothing held back, `mix` gives its picture as it is.
const char kNrShader[] = R"(
Texture2D<float4> ours : register(t0);             // our finished picture (the result's size)
Texture2D<float4> made : register(t1);             // DLSS 5's picture (its model's size)
Texture2D<float4> given : register(t2);            // what it was given (the model's size: ours, or ours made smaller)
Texture2D<float> depth : register(t3);             // near 0, far 1 (the render size)
Texture2D<float> effects : register(t4);           // the game's effects this frame (the render size; may be empty)
Texture2DArray<float> sun_depth : register(t5);    // negative on marked pixels: cut-outs and characters (may be empty)
Texture2DArray<uint2> sun_surface : register(t6);  // a cut-out's own card: its exact clip w
Texture2D<float> broad : register(t7);             // `spread`'s picture
RWTexture2D<float4> result : register(u0);
RWTexture2D<float4> smaller : register(u1);        // `down`'s
RWTexture2D<float> broad_out : register(u2);       // `spread`'s: an eighth of the model's size each way
SamplerState smooth : register(s0);
cbuffer job : register(b0) {
    uint width, height, model_width, model_height;     // the result's size, the model's
    uint render_width, render_height, flags, unused;   // flags: 1 near-white lights kept, 2 the compare view, 4 effects, 8 marked pixels, 16 HDR
    float colours, brighten, darken, keep;
    float characters, effects_share, sky, depth_step;
    float depth_x, depth_y, boost, pad1;   // boost: its change laid on this many times (1: as it is)
};
float luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
// HDR: DLSS 5 takes pictures 0 to 1 only. Ours squeezed under 1 for it: as on an ordinary screen up to 0.8, white at 0.9,
// all the light above white between 0.9 and 1. `mix` works in that space and undoes it after (as NVIDIA's RTX Remix does).
float3 squeeze(float3 c) { const float3 e = max(c - 0.8, 0); return min(c, 0.8) + 0.2 * e / (e + 0.2); }
[numthreads(8, 8, 1)]
void down(uint3 id : SV_DispatchThreadID) {
    if (id.x >= model_width || id.y >= model_height) return;
    const float4 c = ours.SampleLevel(smooth, (float2(id.xy) + 0.5) / float2(model_width, model_height), 0);
    smaller[id.xy] = flags & 16 ? float4(squeeze(c.rgb), c.a) : c;
}
// The mean change of brightness over 8 x 8 of the model's pixels (16 taps, each the mean of four).
[numthreads(8, 8, 1)]
void spread(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (model_width + 7) / 8 || id.y >= (model_height + 7) / 8) return;
    float sum = 0;
    for (uint j = 0; j < 4; ++j)
        for (uint i = 0; i < 4; ++i) {
            const float2 uv = (float2(id.xy * 8 + uint2(i, j) * 2) + 1) / float2(model_width, model_height);
            sum += luma(made.SampleLevel(smooth, uv, 0).rgb) - luma(given.SampleLevel(smooth, uv, 0).rgb);
        }
    broad_out[id.xy] = sum / 16;
}
[numthreads(8, 8, 1)]
void mix(uint3 id : SV_DispatchThreadID) {
    if (id.x >= width || id.y >= height) return;
    const float4 hdr = ours[id.xy];
    if ((flags & 2) && id.x * 2 < width) {   // the compare view: the left half ours
        result[id.xy] = hdr;
        return;
    }
    const float4 mine = flags & 16 ? float4(squeeze(hdr.rgb), hdr.a) : hdr;
    const float2 uv = (float2(id.xy) + 0.5) / float2(width, height);
    // Its change, at its model's size, laid on our full-size picture.
    float3 change = made.SampleLevel(smooth, uv, 0).rgb - given.SampleLevel(smooth, uv, 0).rgb;
    // The share of it this pixel takes: the sky (where nothing wrote the depth; softened over its neighbours, as a hard
    // edge flickers), the game's effects, and characters (marked pixels that are no cut-out's card).
    const int2 last = int2(render_width, render_height) - 1;
    const int2 at = min(int2(uv * float2(render_width, render_height)), last);
    float open = 0;
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i)
            open += depth[clamp(at + int2(i, j) * 2, 0, last)] >= 1 ? 1.0 / 9 : 0;
    float share = lerp(1, sky, open);
    if (flags & 4) share *= lerp(1, effects_share, effects[at]);
    const float d = depth[at];
    if ((flags & 8) && d < 1) {
        const float sd = sun_depth[uint3(at, 0)];
        const float w = depth_x / (d - depth_y);
        if ((asuint(sd) >> 31) != 0 && abs(abs(sd) - d) <= 2 * depth_step && abs(asfloat(sun_surface[uint3(at, 0)].x) - w) > 0.02 * w)
            share *= characters;
    }
    share *= boost;   // (past its own picture, on every pixel: what a player wants left alone has its own share)
    float3 c = mine.rgb + change * share;
    const float y0 = max(luma(mine.rgb), 1e-4);
    // Its colours: ours at its brightness (0) to its own (1).
    c = lerp(mine.rgb * (luma(c) / y0), c, colours);
    // Our own light kept: its broad change of brightness taken back out (its fine detail stays); then no spot brighter or
    // darker than the limits allow.
    const float y1 = max(luma(c), 1e-4);
    // (the small added room lets a black spot brighten at all; none of it at "not at all")
    const float y2 = clamp(y1 - keep * share * broad.SampleLevel(smooth, uv, 0), y0 / darken, y0 * brighten + 0.03 * min(brighten - 1, 1));
    c *= y2 / y1;
    // Near-white lights (flames, glows, spells' cores) stay ours.
    if (flags & 1) c = lerp(c, mine.rgb, smoothstep(0.9, 1, max(mine.r, max(mine.g, mine.b))));
    // HDR: the squeeze undone by each colour's own ratio, so where it changed nothing our light comes back exactly, and
    // above white its change is a share of our light (a tenth brighter at most).
    const float3 back = flags & 16 ? (hdr.rgb > 0.8 ? hdr.rgb / squeeze(hdr.rgb) : 1) : 1;
    result[id.xy] = float4(saturate(c) * back, mine.a);
}
)";
struct NrJob {   // kNrShader's constants
    uint32_t width, height, model_width, model_height, render_width, render_height, flags, unused;
    float colours, brighten, darken, keep, characters, effects, sky, depth_step;
    float depth_x, depth_y, boost, pad;
};
constexpr unsigned kNrViews = 8, kNrWrites = 3;   // its passes' table: t0 to t7, then u0 to u2
#endif
constexpr unsigned kRing = 4;
#ifdef XI12_SUN
static_assert(LookBodies::kRing == kRing, "each job slot has its own bodies' fades, top structure and timestamps");
#endif
// Per-pass timestamps (XI12_LOOK_TIMES=1 at our start: the renderer's native.frame_times), a ring slot's points in the
// order a job records them. The job's own two always come first. Each eye has kEyePoints from TimeEye (the flat view's
// are the left eye's). A span runs from the point marked before it in the job; the begin points (meters, bodies, sun,
// DLSS) start the span that follows, and the time before each goes to other_ms with the rest no span covers.
enum TimePoint : unsigned { TimeJobBegin, TimeJobEnd, TimeStart, TimeMetersBegin, TimeMetersEnd, TimeRowsEnd, TimeBodiesBegin, TimeBodiesEnd,
                            TimeBetween, TimeEye };   // (TimeBetween: frame generation's evaluate, after the flat view's final)
enum EyePoint : unsigned { EyeSunBegin, EyeSunRays, EyeSunSoft, EyeLampRays, EyeLampSoft, EyeAoFilter, EyeCompose,
                           EyeDlssBegin, EyeDlssEnd, EyeFinal,
                           EyeMirrors, EyeMirrorClean, EyeAir,   // (ray tracing's reflections, their grain remover, the air over them)
                           EyeMirrorGather, EyeMirrorSpread,     // (the remover's first two steps; EyeMirrorClean then its smoothing)
                           kEyePoints };
constexpr unsigned kTimePoints = TimeEye + 2 * kEyePoints, kNoPoint = kTimePoints;
constexpr size_t kTimeRows = 65536;   // jobs kept for look-times.csv (as the renderer's frames)
static_assert(kTimePoints <= 255, "a point fits the order list's byte");
constexpr uint32_t kBaseDlss = 8;   // with any mode: the base picture is DLSS's, not the game's
constexpr uint32_t kBaseSun = 16;   // with any mode: the base picture is the sun pass's (the game's with the shadows)
// The generation's descriptor heap: the copy's table (colour, DLSS's output, the sun pass's picture; the result). The
// sun pass's own views are in the scene's heap, which it binds.
constexpr unsigned kHeapSize = 4;
// The sun pass's constants (look_sun.hlsl `job`); `casters`: the scenery's structure is bound at t0, the bodies' at t5;
// the view (L6 step A's check view; with our own light, sun only and no sun); our own sun light; `gate`: the turned
// faces' rule; `edge`: lens-edge lighting's angle, its tangent squared (0: off); light[3]: an HDR world's dials (hdr_dials).
struct SunJob {
    float inverse_view[16], projection[4], depth_map[4], size[4], jitter[4], light[4];
    uint32_t casters[4];
    float gate[4];
    float edge;
    float streaks;                      // screen streaks from the sun (its `shafts` program): 0 none
    float halos;                        // halos round lamps and torches (`shafts`): their strength, 0 none
};
static_assert(sizeof(SunJob) == 188, "look_sun.hlsl's job; the root signature holds it as constants (64 values at most with its other parameters)");
// Soft shadow edges' constants (look_soft.hlsl `job`).
struct SoftJob {
    float depth_map[4], size[4], soft[4], pixel[4];
};
// Bounce light's constants (look_bounce.hlsl `job`), one block per job slot.
struct BounceJob {
    float grid[bounce_grids][4];
    int32_t before[bounce_grids][4];
    float sun[4], sun_colour[4], sky[4];
    uint32_t rows[4];
    float tune[4];
    float middle[4];                    // the point the grids are centred on; w: cells up or down to each grid's middle
    float inverse_view[16], projection[4], depth_map[4], size[4], jitter[4];
    uint32_t view[4];
    uint32_t truth[4];                  // the true picture: the game's fog colour, the sun's or moon's radius (radians, a float's bits),
                                        // marked pixels wrote the lamp surface; [3] (every program): bit 0 the picture before
                                        // effects is there
    float least[4];                     // the least light anywhere (minimum brightness); w: the dial on bounced light
    uint32_t traced[4];                 // path tracing: the bounces traced before the meters are read, a check view, the dial
                                        // on characters' light (a float's bits), lamps picked a pixel
    float traced_dials[4];              // contact shading's strength and reach on the light from all round; surface shine and its roughness
    float traced_more[4];               // x unused; the areas' fog colours (bits)
    float sky_ring[16][4];              // the game's sky by height: each ring's colour over the dome's mean; w: its elevation, 0 to 1
    float water_box[16][4];             // the water's surface: each piece's box on the ground; water_height: their
    float water_height[16];             // heights; water_set: how many, the mirror's strength
    float water_set[4];
    float cave[4];                      // x: how much of the zone's light is a cave's fixed one (Slot::cave), 0 to 1; y, z: an HDR
                                        // world's dials, the sun's share and the open sky (hdr_dial; 1: as drawn)
};
// look_lamps.hlsli's lamp_job: this job's lamps and torches and a grid of world columns over their reach, each column
// listing the lamps that can touch it, so a pixel of the picture or a meter's spot looks at those alone; one block a ring
// slot, for the picture's `lamps` program (b1 of the sun's root signature) and the light meters (b1 of theirs).
constexpr uint32_t kLampCells = 4096, kLampIndex = 8192, kLampWide = 32, kLampColumnsMost = 64;
struct LampBlock {
    uint32_t set[4];                    // x: how many; y: the picture's dial (a float's bits); z: marked pixels too; w: soft shadows
    uint32_t more[4];                   // x: every lamp as a ball (a check); y: the meters' dial (a float's bits); z: wide lamps;
                                        // w: a lamp's own body lit whichever way it faces
    uint32_t columns[4];                // x, y: the grid's columns across world x and z
    float grid[4];                      // x, y: the grid's corner (world x, z); z: one over a column's width; w: that width
    float at[max_lamps][4];             // each: its point, w: its reach
    float colour[max_lamps][4];         // each: its colour times its power; w: its width (soft shadows)
    uint32_t kinds[max_lamps / 16];     // each lamp's kind, two bits a lamp
    uint32_t own[max_lamps / 4];        // each lamp's own body (Slot::lamp_own), as the bodies' structure numbers it: a byte a lamp
    uint32_t peak[max_lamps / 4];       // each lamp's ceiling (Slot::lamp_peak): a byte a lamp
    uint32_t wide[kLampWide];           // the wide lamps' numbers (looked at everywhere)
    uint32_t cells[kLampCells];         // each column: its first entry (bits 10 to 31) and how many (bits 0 to 9)
    uint16_t index[kLampIndex];         // the columns' lamp numbers
};
constexpr UINT64 kLampBlock = 50688;
static_assert(sizeof(LampBlock) == 50496 && offsetof(LampBlock, at) == 64 && offsetof(LampBlock, kinds) == 16448 &&
              offsetof(LampBlock, own) == 16576 && offsetof(LampBlock, peak) == 17088 && offsetof(LampBlock, cells) == 17728 && offsetof(LampBlock, index) == 34112 &&
              sizeof(LampBlock) <= kLampBlock &&
              kLampBlock % 256 == 0 && kLampBlock <= 65536 && max_lamps <= 65536 && kLampColumnsMost * kLampColumnsMost <= kLampCells,
              "look_lamps.hlsli's lamp_job");
// A ring slot's block; where its second and third jobs start (VR: the check views' and path tracing's right eye).
constexpr UINT64 kBounceBlock = 3072, kBounceSecond = 1024, kBounceThird = 2048;
// `compose`'s constants (look_soft.hlsl's b1: four steps, then the mask), a block each of a ring slot's kComposeSlots.
struct ComposeSteps {
    SoftJob sun, lamp, ao, shaft;
    uint32_t mask[4];                   // x: the steps; y, z (look_soft.hlsl's `air`): the result's size
    float air_fog[4], air_up[4], air_sun[4];   // the air (look_soft.hlsl's air_light)
    float hdr[4];                       // an HDR world's dials: the sun's share, the open sky (hdr_dial; 1: as drawn)
};
static_assert(sizeof(ComposeSteps) == 336, "look_soft.hlsl's steps");
constexpr UINT64 kComposeBlock = 512;
constexpr unsigned kComposeSlots = 6;   // each eye's, its step before lamps that write the picture, and traced_air's
enum : uint32_t { ComposeOnLit = 1, ComposeSun = 2, ComposeLamps = 4, ComposeAo = 8, ComposeShafts = 16 };
// The ray passes' three tables in the scene's heap (Opened::sun_views, look_sun.hlsl's table): the same but for the
// `shade` and `tiles` each pass writes (the sun's, the lamps', contact shading's).
constexpr uint32_t kSunTable = 0, kLampTable = 12, kAoTable = 24, kRayTables = 36;
// ... and after them path tracing's views (look_bounce.hlsl's u1 to u7, t9 and t10 of space 3): the traced picture, the three
// pictures that tell Ray Reconstruction of each surface and how far each mirror ray went, then the picture before effects
// and each pixel's own colour as layered (t10), then the game's sky round the eye (t11, a cube), then the sun pass's hard
// shadow (t12: its soft edges' `shade`, read by ray tracing's reflections for the glint).
constexpr uint32_t kTraceTable = kRayTables, kTraceViews = 11, kGenerationViews = kTraceTable + kTraceViews;
static_assert(sizeof(BounceJob) == 1024 && sizeof(BounceJob) <= kBounceSecond && kBounceSecond + sizeof(BounceJob) <= kBounceThird &&
              kBounceThird + sizeof(BounceJob) <= kBounceBlock && kBounceBlock % 256 == 0 && kBounceSecond % 256 == 0 &&
              kBounceThird % 256 == 0, "look_bounce.hlsl's job (VR: a second at kBounceSecond, a third at kBounceThird)");
constexpr uint32_t kBounceRays = 128;   // look_bounce.hlsl's RAYS
// The air's step from a hand-off (look_soft.hlsl's air_light), over the sun filter's constants `sj`: the shafts' own
// (the view's 1 / P._11 and 1 / P._22, the way toward the light in the view's space, the haze's lean, the light's colour
// times the shafts' dial), then ground mist's and the air's (the game's fog colour and the mist's strength; the world's
// up, -y, in the view's space and how thick the air is; the sun's or moon's colour).
// The sun pass's picture: 8-bit, or float in an HDR world (its light above white kept).
DXGI_FORMAT lit_format(const Generation &g) {
    return g.before & GenerationHdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
}
// An HDR world's dial (Slot::hdr_sun, hdr_sky: 1 to 3); without one 1, the light as the game draws it.
float hdr_dial(const Generation &g, float dial) {
    return (g.before & GenerationHdr) && dial > 1.f ? (dial < 3.f ? dial : 3.f) : 1.f;
}
// Both as the sun pass's light.w carries them (look_sun.hlsl's sun_dial, sky_dial): hundredths, the sun's in the low
// half, the sky's in the high.
float hdr_dials(const Generation &g, const Slot &slot) {
    const uint32_t bits = uint32_t(hdr_dial(g, slot.hdr_sun) * 100.f + 0.5f) | uint32_t(hdr_dial(g, slot.hdr_sky) * 100.f + 0.5f) << 16;
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}
// ... as the compose steps' and path tracing's float4 (x the sun's, y the sky's).
void hdr_dials(const Generation &g, const Slot &slot, float (&to)[4]) {
    to[0] = hdr_dial(g, slot.hdr_sun), to[1] = hdr_dial(g, slot.hdr_sky), to[2] = to[3] = 0.f;
}
void air_steps(const Slot &slot, const SunJob &j, const SoftJob &sj, ComposeSteps &steps) {
    SoftJob hj = sj;
    hj.depth_map[2] = 1.f / j.projection[0];
    hj.depth_map[3] = 1.f / j.projection[1];
    for (int k = 0; k < 3; ++k)   // toward the light, in the view's space (row vectors)
        hj.soft[k] = j.light[0] * slot.view[k] + j.light[1] * slot.view[4 + k] + j.light[2] * slot.view[8 + k];
    hj.soft[3] = 0.6f;   // how far the haze leans forward
    const float dial = slot.shaft_strength < 2.f ? slot.shaft_strength : 2.f;
    for (int k = 0; k < 3; ++k)
        hj.pixel[k] = slot.shaft_colour[k] > 0.f && std::isfinite(slot.shaft_colour[k]) ? slot.shaft_colour[k] * dial * 0.4f : 0.f;   // (100 %: 0.2 of the light's colour toward it)
    hj.pixel[3] = 0.f;
    steps.shaft = hj;
    for (int k = 0; k < 3; ++k) {
        steps.air_fog[k] = float((slot.fog_colour >> (16 - 8 * k)) & 255) / 255.f;   // (D3DCOLOR: red, green, blue)
        steps.air_up[k] = -slot.view[4 + k];
        steps.air_sun[k] = slot.shaft_colour[k] > 0.f && std::isfinite(slot.shaft_colour[k]) ? slot.shaft_colour[k] : 0.f;
    }
    steps.air_fog[3] = slot.mist > 0.f ? (slot.mist < 1.f ? slot.mist : 1.f) : 0.f;
    steps.air_up[3] = slot.air_thick >= 0.25f && slot.air_thick <= 4.f ? slot.air_thick : 1.f;   // (an older writer's 0: the start)
    steps.air_sun[3] = slot.streaks > 0.f ? (slot.streaks < 1.f ? slot.streaks : 1.f) : 0.f;   // screen streaks' strength
    steps.mask[3] = j.halos > 0.f;   // the lamps' halos are in the walk's second picture
}
// A meter is re-lit every kBounceTurns-th job: each grid's z layers by turns (an eighth of the meters a job: with the
// finest grid out to 50 units a quarter cost about 2.2 ms a frame more). After
// the scenery changed (a town's part swapped in) each turn's meters are measured anew, a quarter of its layers a job:
// kBounceSettle jobs in all.
constexpr uint32_t kBounceTurns = 8, kBounceSettle = 32;
constexpr uint32_t kBounceMeters = bounce_meters;
constexpr uint32_t kBounceLayers = bounce_count[0][2];   // the finest grid's z layers: a job's dispatch is that grid's size
static_assert(bounce_count[0][2] % bounce_arrivals == 0 && bounce_count[1][2] % bounce_arrivals == 0 && bounce_count[2][2] % bounce_arrivals == 0 &&
              bounce_arrivals % kBounceTurns == 0 && kBounceSettle == kBounceTurns * 4 && kBounceRays % 64 == 0,
              "whole layers a turn and an arrival job; a settling job a quarter of its turn's layers (look_bounce.hlsl); whole rays a thread");
// A sun pass's counts (look_sun.hlsl `counts`): rays, candidates (low, high), the bodies' rays; the turned faces'
// rule's (L6 step B: the faces it shadowed, the pixels facing the light by under 0.1, of them those shadowed; one
// spare); in the check view then its pixels by class (look_protocol.hpp's sun_classes; four spare, so each slot's counts
// start on 16 bytes). Each ring slot has kSunCounts bytes an eye (were VR's two eyes to share them, the
// counts would be the right eye's alone), of which a pass outside the view clears and reads back the first kSunPassCounts.
constexpr UINT64 kSunPassCounts = 32, kSunCounts = kSunPassCounts + 4 * (sun_classes + 4);
static_assert(kSunCounts == 96, "the counts of a pass in the check view");
// A 4 x 4 matrix's inverse (row-major), by cofactors, in double; false when it has none.
bool invert4(const float *m, float *out) {
    double a[16], inv[16];
    for (unsigned i = 0; i < 16; ++i)
        a[i] = m[i];
    inv[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] + a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
    inv[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] - a[8] * a[7] * a[14] - a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
    inv[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] + a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
    inv[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] - a[8] * a[6] * a[13] - a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
    inv[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] - a[9] * a[3] * a[14] - a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
    inv[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] + a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
    inv[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] - a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
    inv[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] + a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
    inv[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] + a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
    inv[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] - a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
    inv[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] + a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
    inv[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] - a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
    inv[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] - a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
    inv[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] + a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
    inv[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] - a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
    inv[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] + a[8] * a[1] * a[6] - a[8] * a[2] * a[5];
    const double det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
    if (!(det != 0) || !(det == det))
        return false;
    for (unsigned i = 0; i < 16; ++i)
        out[i] = float(inv[i] / det);
    return true;
}
#ifdef XI12_NGX
void multiply4(const float *a, const float *b, float *out) {   // row-major, a then b (row vectors)
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 4; ++j)
            out[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
}
// Frame generation's camera from a slot's two (D3D's row vectors, no camera shift in them): this clip to the previous
// clip through the world, and back; the eye's place and axes from the view's inverse; near, far, the vertical field of
// view and the aspect from a perspective projection. False: a camera with no inverse (none sent this frame).
bool between_camera(const Slot &s, Framegen::Camera &c) {
    float to_view[16], to_world[16], a[16], b[16];
    if (!invert4(s.projection, to_view) || !invert4(s.view, to_world))
        return false;
    multiply4(to_view, to_world, a);
    multiply4(a, s.previous_view, b);
    multiply4(b, s.previous_projection, c.clip_to_prev_clip);
    if (!invert4(c.clip_to_prev_clip, c.prev_clip_to_clip))
        return false;
    std::memcpy(c.view_to_clip, s.projection, sizeof c.view_to_clip);
    std::memcpy(c.clip_to_view, to_view, sizeof c.clip_to_view);
    for (unsigned k = 0; k < 3; ++k)
        c.right[k] = to_world[k], c.up[k] = to_world[4 + k], c.position[k] = to_world[12 + k];
    float eye[3];
    map_camera(s.view, s.projection, eye, c.forward);   // (FFXI's right-handed view looks along its -z)
    const float *p = s.projection;
    c.near_plane = c.far_plane = 0.f;
    projection_range(p, c.near_plane, c.far_plane);
    c.fov = p[5] > 0 ? 2 * std::atan(1 / p[5]) : 0.f;
    c.aspect = p[0] != 0 ? p[5] / p[0] : 1.f;
    return true;
}
#endif

// A buffer of ours, `size` bytes, in `state`: on the card (with unordered access), or in an upload or a readback heap.
HRESULT make_buffer(ID3D12Device *dev, UINT64 size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource> &out) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = d.DepthOrArraySize = d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = type == D3D12_HEAP_TYPE_DEFAULT ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    const D3D12_HEAP_PROPERTIES where{type};
    return dev->CreateCommittedResource(&where, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&out));
}

// A picture of ours on the card, with unordered access: `w` x `h` (`slices` of them) in `format`, in `state`.
HRESULT make_picture(ID3D12Device *dev, DXGI_FORMAT format, UINT64 w, UINT h, D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource> &out,
                     UINT16 slices = 1) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w;
    d.Height = h;
    d.DepthOrArraySize = slices;
    d.MipLevels = 1;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const D3D12_HEAP_PROPERTIES where{D3D12_HEAP_TYPE_DEFAULT};
    return dev->CreateCommittedResource(&where, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&out));
}

// A table of `count` views that our programs see (a shader-visible heap).
HRESULT make_table(ID3D12Device *dev, UINT count, ComPtr<ID3D12DescriptorHeap> &out) {
    D3D12_DESCRIPTOR_HEAP_DESC d{};
    d.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    d.NumDescriptors = count;
    d.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    return dev->CreateDescriptorHeap(&d, IID_PPV_ARGS(&out));
}

// A whole picture's view, for reading.
D3D12_SHADER_RESOURCE_VIEW_DESC plain_view(DXGI_FORMAT format) {
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = format;
    v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Texture2D.MipLevels = 1;
    return v;
}

// A root signature from `desc`; what the serializer says of a fault goes into `errors`, when given.
HRESULT make_root(ID3D12Device *dev, const D3D12_ROOT_SIGNATURE_DESC &desc, ComPtr<ID3D12RootSignature> &out, ComPtr<ID3DBlob> *errors = nullptr) {
    ComPtr<ID3DBlob> blob;
    HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, errors ? errors->ReleaseAndGetAddressOf() : nullptr);
    if (SUCCEEDED(hr))
        hr = dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&out));
    return hr;
}

// A compute pipeline: `code` on `root`.
HRESULT make_pipeline(ID3D12Device *dev, ID3D12RootSignature *root, D3D12_SHADER_BYTECODE code, ComPtr<ID3D12PipelineState> &out) {
    D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root;
    d.CS = code;
    return dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&out));
}

// All of `r` from one state to another.
D3D12_RESOURCE_BARRIER transition(ID3D12Resource *r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    return {D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, D3D12_RESOURCE_BARRIER_FLAG_NONE, {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to}};
}

// ... recorded on `list` at once (nothing for a picture not made).
void turn(ID3D12GraphicsCommandList *list, ID3D12Resource *r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    if (!r)
        return;
    const D3D12_RESOURCE_BARRIER t = transition(r, from, to);
    list->ResourceBarrier(1, &t);
}

// A slot's camera in a job's constants, its view's inverse already in: Stage 2's rebuild (look_motion.cpp), unshifted.
template <class Job> void slot_camera(const Slot &slot, Job &j) {
    const float *p = slot.projection;
    j.projection[0] = p[0], j.projection[1] = p[5], j.projection[2] = p[8], j.projection[3] = p[9];
    j.depth_map[0] = p[14], j.depth_map[1] = p[11] * p[10], j.depth_map[2] = p[11];
    j.jitter[0] = slot.sun_jitter[0], j.jitter[1] = slot.sun_jitter[1];   // the draws' own shift
}

// One step of the world depth (a 24-bit depth's when the slot has none).
float depth_step(const Slot &slot) { return slot.depth_step > 0 ? slot.depth_step : 1.f / 16777216.f; }

struct Opened {   // one generation's textures, as this process sees them
    Generation desc{};
    ComPtr<ID3D12Resource> colour, motion, depth, result;
    ComPtr<ID3D12Resource> sr_out;   // DLSS's output at the result size (ours alone), home state shader resource
    // DLSS 5 (ours alone; all or none): the finished result's copy (home state shader resource); its own picture at its
    // model's size, our picture made that small where the model works smaller (null at full size) and the broad change of
    // brightness (home state unordered access); its passes' table (kNrShader's).
    ComPtr<ID3D12Resource> nr_in, nr_out, nr_small, nr_broad, nr_more;   // (nr_more: with more than one pass, the pass before's picture)
    ComPtr<ID3D12DescriptorHeap> nr_heap;
    ComPtr<ID3D12Resource> sun_term, sun_depth, sun_surface;   // the sun pass's inputs (shared, when the generation has them)
    ComPtr<ID3D12Resource> sun_lamps;                          // ... and the lamp pass's (null: no lamps of our own on these)
    ComPtr<ID3D12Resource> effects;   // DLSS's effects mask (shared, flat; null: none), its bias-current-colour mask
    ComPtr<ID3D12Resource> sun_lit;  // the sun pass's picture at the render size (ours alone), home state shader resource
    // Soft shadow edges (ours alone, home state shader resource; all four or none): the hard shadow with its blocker's
    // distance and the half-softened one (the picture's size), the tiles' bits and the edge tiles (a 16th of it each
    // way); the filter's own table (look_soft.hlsl's table: t0 to t12, u0 to u3; `compose` takes the picture's last
    // steps from it).
    ComPtr<ID3D12Resource> soft_shade, soft_crossed, soft_tiles, soft_edges;
    ComPtr<ID3D12DescriptorHeap> soft_heap;
    // Soft lamp shadows: the lamps' whole light, their own hard shadow and tiles (their ray pass runs beside the sun's),
    // their filter's half-softened shadow and edge tiles (kept for `compose`), and its table (null: hard).
    ComPtr<ID3D12Resource> lamp_term, lamp_shade, lamp_tiles, lamp_crossed, lamp_edges;
    ComPtr<ID3D12DescriptorHeap> lamp_soft_heap;
    // Contact shading: its own rays' answers and mean along the rows (kept for `compose`), and its table.
    ComPtr<ID3D12Resource> ao_shade, ao_crossed;
    ComPtr<ID3D12DescriptorHeap> ao_heap;
    // Light shafts and ground mist: the walks through the air, a quarter of the size each way (`compose` reads them),
    // and path tracing's table for its last step (look_soft.hlsl's `air`: the filter's table with DLSS's output as the
    // picture; null: no air under path tracing here).
    ComPtr<ID3D12Resource> shaft_raw;
    ComPtr<ID3D12DescriptorHeap> air_heap;
    // The true picture's sum of frames, a float4 a pixel (made the first time the view is shown on these pictures).
    ComPtr<ID3D12Resource> truth_sum;
    // Path tracing: the game's picture before its effects (shared, flat; null: none), and ours alone at the render size
    // (home state shader resource; all four or none): the traced picture and each pixel's diffuse colour, normal with
    // roughness, and specular colour for Ray Reconstruction.
    ComPtr<ID3D12Resource> before;
    // ... and each pixel's own colour as the picture layers it (shared, flat; null: none, the lamp surface's is taken).
    ComPtr<ID3D12Resource> paint;
    // ... and the game's sky round the eye (version 51, shared, with the paint; the same for both views; null: none): six
    // square faces, a cube's, the sky draws the game made this frame drawn again into each (Device::sky_cube_draws).
    ComPtr<ID3D12Resource> sky;
    ComPtr<ID3D12Resource> trace_colour, trace_albedo, trace_normal, trace_specular, trace_far, trace_under;
    // ... and its own grain remover's (pictures whose upscaler is FSR; ours alone at the render size, always unordered
    // access; all or none): the history, its moments and surfaces (two each: last frame's and this one's), the smoothing's
    // two pictures, and AMD's Ray Regeneration's view distance (only where the pictures ask for it); then the mirror
    // light's own history and moments (two each) and what each pixel's mirror ray saw (look_bounce.hlsl's trace_mirror,
    // written by path tracing's pass); their table (look_clean.hlsl's t0 to t8, u0 to u14); the frames filtered on them
    // (0: none yet), and whether the last of them filtered the mirror light (else its history starts afresh).
    ComPtr<ID3D12Resource> clean[14];
    ComPtr<ID3D12DescriptorHeap> clean_heap;
    uint64_t clean_frames = 0;
    bool clean_mirror = false;
    // Frame generation's made frame (shared, flat, the result's size and format; null: none on these pictures).
    ComPtr<ID3D12Resource> between, between_more[max_between - 1];   // frame generation's made frames (between_count of them)
    unsigned between_count = 0;
    // ... and, for NVIDIA's with an HDR world (between_pq), the result in HDR10's form (ours alone, home state unordered
    // access) with look_pq.hlsl's table (t0 the result, u0 it); null: no NVIDIA frame generation on these pictures.
    ComPtr<ID3D12Resource> pq;
    ComPtr<ID3D12DescriptorHeap> pq_heap;
#ifdef XI12_SUN
    // The sun pass's: colour, depth, the sun term, our scenery's depth; its picture; our scenery's surface.
    LookScene::Views sun_views;
#endif
    ComPtr<ID3D12DescriptorHeap> heap;   // the copy's table
    // VR (Generation::views 2): the right eye's own set, opened from its "r-" names (the left eye's is this one). Its
    // `last_use` and retirement follow this one's.
    std::unique_ptr<Opened> right;
    unsigned view = 0;        // 0 the flat view or the left eye, 1 the right eye (its DLSS feature)
    uint64_t last_use = 0;    // our fence value of the last job on these textures
    bool superseded = false;  // a newer one is acknowledged
    uint64_t retire_n = 0;    // then: the last n that may still name this one
};

class Helper {
  public:
    Helper(const wchar_t *mapping, Control *control, const wchar_t *nvidia_folder)
        : mapping_(mapping), c_(control), nvidia_folder_(nvidia_folder ? nvidia_folder : L"") {}
    ~Helper() {
        if (time_writer_.joinable())
            time_writer_.join();
        relay_.stop();
        for (HANDLE h : {owner_, wake_, event_, to_helper_, to_game_})
            if (h)
                CloseHandle(h);
    }
    int run();

  private:
    HRESULT start();
    HRESULT open_shared(const wchar_t *kind, uint64_t generation, REFIID iid, void **out);
    bool generations();
    HRESULT open_generation(const Generation &g, Opened &out, unsigned view = 0);
    bool read_slot(uint64_t n, Slot &out);
    void serve(uint64_t n);
    void serve_written();
    bool record(Opened &g, const Slot *slot, uint32_t width, uint32_t height, bool timed);
    // One view's picture work inside a job (record): the sun pass, a bounce check view, DLSS and the final copy into
    // `g`'s result. `bounce_done`: the meters were re-lit in this job. Sets `sr_done` for record's retry.
    void view_job(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot *slot, uint32_t width, uint32_t height, unsigned r,
                  bool bounce_done, bool &sr_wanted, bool &sr_done, bool &viewed, bool &sun_done);
    bool ngx_up();
    void ngx_idle_down();
    void open_sr(const Generation &g, unsigned view = 0);
    template <class Feature, class Create, class Failed> bool make_alone(Feature &f, Create &&create, Failed &&failed);
    void sr_frame(bool evaluated, unsigned result);
    FILE *log();
    bool wait_own(uint64_t value);
    void collect(unsigned ring);
    void retire();
    void drain_debug();
    bool stopping() const { return InterlockedCompareExchange(&c_->stop, 0, 0) != 0; }

    const wchar_t *mapping_;
    Control *c_;
    std::wstring nvidia_folder_;   // where NVIDIA's DLLs are (native.nvidia_dir; NGX also looks beside the helper)
#ifdef XI12_NGX
    Ngx ngx_;
    Sr sr_[2];   // DLSS: the flat view's or the left eye's feature, and the right eye's (each its own history)
    // Ray Reconstruction (path tracing): the flat view's or the left eye's, and the right eye's (each its own history),
    // made when a job first asks for traced light.
    Rr rr_[2];
    uint64_t rr_tried_[2]{};   // the generation each was last made (or failed to be made) for
    bool rr_missed_[2]{true, true};   // the last job did not run it: its history starts afresh at the next evaluate
    bool rr_straight_[2]{};           // its last picture went straight into the result (DLSS's own output does not hold it)
    void open_rr(const Generation &g, unsigned preset, unsigned view);
    unsigned rr_tried_preset_[2]{};
    // Frame generation (the flat view), made when a generation asks for it (Generation::before's bit 8): NVIDIA's, or AMD's
    // (bit 13), the one in use in fg_in_ (null: none made yet).
    Fg fg_;
#ifdef XI12_FFX
    FsrFg fsr_fg_;
#endif
    Framegen *fg_in_ = nullptr;
    bool fg_missed_ = true;   // the last job did not run it: the next evaluate is a reset
    void open_fg(const Generation &g);
    // The evaluate runs in a list of its own after the job's, between Signal(done, n) and Signal(between, n), so the
    // renderer's window pass and interface (behind done) do not wait for it. record() leaves it here; serve() runs it.
    struct FgJob { Opened *g = nullptr; Framegen::Camera camera{}; float jitter[2]{}; bool reset = false; uint64_t n = 0; unsigned r = 0,
                   count = 1; };
    FgJob fg_job_;
    ComPtr<ID3D12CommandAllocator> fg_alloc_[kRing];
    ComPtr<ID3D12GraphicsCommandList2> fg_list_[kRing];
    bool between_take(Opened &g, const Slot &slot, unsigned r);
    void between_job();
    // DLSS 5 (look_nr.hpp; the flat view), made when a generation asks for it (GenerationNr): each hand-off that asks
    // (Slot::nr) has it run on the finished result, after the upscaler and the final pass, before frame generation reads it.
    Nr nr_;
    ComPtr<ID3D12RootSignature> nr_root_;
    ComPtr<ID3D12PipelineState> nr_pso_[3];   // kNrShader's down, spread and mix (null: could not be made: no DLSS 5)
    bool nr_tried_ = false;   // its programs: made for the first generation that asks for DLSS 5 (open_nr_programs)
    void open_nr_programs();
    bool nr_missed_ = true;  // the last job did not run it: its history starts afresh at the next evaluate
    unsigned nr_asked_ = 0;   // the passes its features were last made for (fewer may have been made: open_nr)
    bool nr_done_ = false;    // this job's list holds its evaluate (record's retry, should the list not close)
    void open_nr(const Generation &g);
    void nr_job(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot);
#endif
    ComPtr<ID3D12Fence> between_done_;   // Signal(fgdone, n) after each job's evaluates (or at once after done without)
    ComPtr<ID3D12Resource> fg_skip_;     // NVIDIA's "do not show the made frames" (look::fg_skip_bytes; null: none)
#ifdef XI12_FFX
    Fsr fsr_[2];   // AMD's FSR, the same way (DLSS's or FSR's runs in a view, never both)
#endif
    Upscaler *up_[2]{};   // each view's upscaler, DLSS's or FSR's (the last one opened; null: none yet)
#ifdef XI12_SUN
    LookScene scene_;
    LookBodies bodies_;          // each hand-off's bodies, built in its job (no bodies without it: the sun works on)
    ComPtr<ID3D12GraphicsCommandList4> list4_[kRing];   // the job lists, for the bodies' builds
    const char *sun_why_ = "";   // the last pass's answer (one log line at each change)
    ComPtr<ID3D12RootSignature> sun_root_;
    ComPtr<ID3D12PipelineState> sun_pso_;   // the rays' (none on a card without ray tracing)
    // The shadow maps (look_maps.hpp): drawn in a job whose slot asks for them (Slot::sun_maps) or on a card without ray
    // tracing, and the sun pass and light shafts' walk that read them in place of rays.
    LookMaps maps_;
    ComPtr<ID3D12PipelineState> map_sun_pso_, map_shaft_pso_;
    // Lamps and torches as our own lights: the sun's root signature and bindings, its own program and constants.
    ComPtr<ID3D12PipelineState> lamp_pso_;
    ComPtr<ID3D12Resource> lamp_constants_;
    uint8_t *lamp_constant_values_ = nullptr;
    bool lamps_said_ = false;
    // This job's lamps and their grid (fill_lamps, before the meters and the picture take them); whether one has a width
    // (soft lamp shadows); and for the log: the fills, and the grid's size at the last line.
    LampBlock lamp_block_{};
    bool lamp_block_soft_ = false;
    uint64_t lamp_fills_ = 0, lamp_logged_fill_ = 0;
    uint32_t lamp_logged_ = UINT32_MAX;
    uint32_t fill_lamps(const Slot &slot);
    // Soft shadow edges, contact shading's filter and the picture's last steps (look_soft.hlsl). Without them (a
    // failure), the hard shadow and neither contact shading nor shafts.
    ComPtr<ID3D12RootSignature> soft_root_;
    ComPtr<ID3D12PipelineState> soft_pso_[6];   // tidy, spread, across, contact shading's mean along the row, compose, air
    // `compose`'s four steps' constants and their mask (look_soft.hlsl's b1): kComposeSlots a ring slot (each eye's, and
    // the step before the lamps when they write the picture), each 512 bytes.
    ComPtr<ID3D12Resource> compose_constants_;
    uint8_t *compose_constant_values_ = nullptr;
    ComPtr<ID3D12PipelineState> shaft_pso_;     // light shafts' walk (the sun's root signature)
    bool shaft_said_ = false;
    ComPtr<ID3D12PipelineState> ao_pso_;        // contact shading's ray pass (the sun's root signature)
    bool ao_said_ = false;
    bool soft_logged_ = false;
    // Each ring slot's sun pass counts into its own kSunCounts bytes an eye (VR's two eyes each their own), copied back
    // for collect().
    ComPtr<ID3D12Resource> sun_counts_, sun_counts_back_;
    const uint32_t *sun_counted_ = nullptr;   // sun_counts_back_, mapped
    uint8_t sun_traced_[kRing]{};             // the eyes whose sun pass the ring slot's job ran (bit 0 left or flat, 1 right)
    bool sun_viewed_[kRing]{};                // ... in the check view (its classes counted too)
    bool sun_ruled_[kRing]{};                 // ... with the turned faces' rule on (its counts too)
    uint64_t sun_view_seen_[1 + sun_classes]{};   // the check view's passes and classes at the last log line
    ULONGLONG sun_view_at_ = 0;               // that line's time
    uint64_t sun_turned_seen_[4]{};           // the turned faces' rule's passes and counts at its last log line
    ULONGLONG sun_turned_at_ = 0;             // that line's time
    float sun_gate_ = 0;                      // the rule's gate in the last pass with it on
    void open_sun();
    // (`air` false: no light shafts or mist; the caller lays them on after, traced_air)
    bool sun_pass(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, uint32_t width, uint32_t height, unsigned r,
                  bool air = true);
    // Bounce light (look_bounce.hlsl). The renderer's two shared pictures
    // (written), our own copies of them as they were before the job (read), what each meter's rays met, a block of
    // constants per job slot, and four views in the scene's heap (our copies, then the shared pictures).
    ComPtr<ID3D12RootSignature> bounce_root_;
    ComPtr<ID3D12PipelineState> bounce_pso_, bounce_wipe_pso_, bounce_view_pso_;
    // The true picture (look_bounce.hlsl's `truth`, on the bounce root): its program, and what its sum was last added from
    // (it starts over on another camera, generation or zone, or after a hand-off without it).
    ComPtr<ID3D12PipelineState> truth_pso_;
    // Path tracing (look_bounce.hlsl's `traced`, on the bounce root; look_rr.cpp).
    ComPtr<ID3D12PipelineState> traced_pso_;
    const char *traced_why_ = "";   // the last job's answer (one log line at each change)
    const char *mirror_why_ = "";   // ray tracing's reflections: the last job's answer (one log line at each change)
    bool traced_pass(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, uint32_t width, uint32_t height, unsigned r);
    bool traced_air(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, uint32_t width, uint32_t height, unsigned r,
                    ID3D12DescriptorHeap *heap, ID3D12Resource *onto);
    void traced_said(const char *why, const Slot &slot);
    // Ray tracing's reflections (look_bounce.hlsl's `mirrors`, on the bounce root): made at its first use, where the card
    // reads the sun pass's picture back as it writes it.
    ComPtr<ID3D12PipelineState> mirror_pso_;
    bool mirror_tried_ = false;
    bool mirror_pass(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, uint32_t width, uint32_t height, unsigned r,
                     bool apart);
    // Path tracing's own grain remover (look_clean.hlsl), for pictures whose upscaler is FSR (Ray Reconstruction is
    // NVIDIA's): its table's root and four programs (none where the card cannot read its pictures back as it writes them).
    ComPtr<ID3D12RootSignature> clean_root_;
    ComPtr<ID3D12PipelineState> clean_pso_[6];   // gather, spread, smooth, finish; prepare (AMD's Ray Regeneration); add (mirror_clean)
    ComPtr<ID3D12RootSignature> pq_root_;   // look_pq.hlsl's (null: no NVIDIA frame generation with an HDR world)
    ComPtr<ID3D12PipelineState> pq_pso_;
    bool clean_missed_[2]{true, true};   // the last job did not run it on this view: its history starts afresh
    bool clean_pass(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, bool afresh);
    bool mirror_missed_[2]{true, true};   // ... ray tracing's reflections' (mirror_clean): the same
    int mirror_smooth_said_ = -1;          // whether they were smoothed, as the log last told
    bool mirror_clean(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, bool afresh, unsigned r);
#ifdef XI12_FFX_REGEN
    // AMD's Ray Regeneration in our own grain remover's place where the pictures ask for it (GenerationRegen) and it is
    // made: the flat view's or the left eye's, and the right eye's (each its own history); the camera's last place for it.
    FsrRegen regen_[2];
    float regen_camera_[2][3]{};
    bool regen_refused_[2]{};   // its last evaluate was refused (one log line at each change)
    void open_regen(const Generation &g, Opened &out, unsigned view);
#endif
    uint32_t truth_frames_ = 0;
    uint64_t truth_generation_ = 0, truth_epoch_ = 0, truth_n_ = 0;
    float truth_camera_[16]{};
    ComPtr<ID3D12Resource> bounce_light_, bounce_reach_, bounce_light_was_, bounce_reach_was_, bounce_spots_, bounce_constants_;
    ComPtr<ID3D12Resource> bounce_spot_fills_;   // per meter and ray: the game's light on what it met (look_bounce.hlsl)
    uint8_t *bounce_constant_values_ = nullptr;
    ComPtr<ID3D12Resource> bounce_lamp_constants_;   // the lamp block, a ring slot each, as the meters read it (b1)
    uint8_t *bounce_lamp_constant_values_ = nullptr;
    LookScene::Views bounce_views_;
    uint64_t bounce_epoch_ = UINT64_MAX - 1;   // the scene epoch the meters were measured in (none yet)
    float bounce_spacing_ = 0;                 // ... and at this spacing
    bool bounce_lit_ = false;                  // every row has been lit since then
    uint32_t bounce_arrived_ = 0;              // ... of the bounce_arrivals jobs that measure every meter on arriving, those done
    bool bounce_wiped_ = false;                // the pictures are empty (no scenery came yet)
    uint32_t bounce_turn_ = 0;                 // the jobs that lit a turn's rows so far
    int32_t bounce_first_[kBounceTurns][bounce_grids][3]{};   // per turn: the grids' first cells when its rows were last lit
    unsigned bounce_casters_ = 0, bounce_settle_ = 0;   // the scenery's size at the last job; jobs left measuring anew
    const char *bounce_why_ = "";              // the last pass's answer (one log line at each change)
    void open_bounce();
    // Each part is opened once (one that failed is not tried again): at the start, as XI12_LIGHT_EARLY names it, else for
    // the first generation that asks for it (open_parts). The check views and path tracing stand on bounce light's root.
    bool sun_tried_ = false, bounce_tried_ = false, views_tried_ = false, traced_tried_ = false, pq_tried_ = false;
    void open_parts(bool sun, bool bounce, bool traced, bool views);
    void open_views();
    void open_traced();
    void open_pq();
    // The shadow maps go once no hand-off has asked for them for kMapsKeepMs and our queue is past their last job (a
    // later ask opens them again, in its job, as the first did).
    static constexpr ULONGLONG kMapsKeepMs = 30000;   // (a cutscene or a menu between does not make them go)
    ULONGLONG maps_asked_ = 0;
    uint64_t maps_last_use_ = 0;
    bool bounce_pass(ID3D12GraphicsCommandList2 *list, const Slot &slot, unsigned r);
    bool bounce_view(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, uint32_t width, uint32_t height, unsigned r);
    bool truth_start(Opened &g, const Slot &slot, uint32_t width, uint32_t height, BounceJob &j, UINT64 at);
    void bounce_bind(ID3D12GraphicsCommandList2 *list, const Slot &slot, D3D12_GPU_VIRTUAL_ADDRESS tlas, UINT64 at, unsigned r, const Opened *g);
    void sun_view_log();
    void sun_turned_log();
#endif
    HANDLE owner_ = nullptr, wake_ = nullptr, event_ = nullptr;
    FILE *log_ = nullptr;
    ComPtr<ID3D12Device> dev_;
    ComPtr<ID3D12InfoQueue> info_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12Fence> fence_, inputs_, done_;
    // Under Wine (Control::cpu_fences) inputs_, done_ and between_done_ are our own, unshared, and the relay carries
    // their values across (look_relay.hpp). (After every fence: it stops before they go.)
    HANDLE to_helper_ = nullptr, to_game_ = nullptr;
    FenceRelay relay_;
    ComPtr<ID3D12RootSignature> root_;
    ComPtr<ID3D12PipelineState> pso_;
    ComPtr<ID3D12CommandAllocator> alloc_[kRing];
    ComPtr<ID3D12GraphicsCommandList2> list_[kRing];   // 2: the sun pass clears its counts with WriteBufferImmediate
    ComPtr<ID3D12QueryHeap> queries_;
    ComPtr<ID3D12Resource> readback_;
    const uint64_t *ticks_ = nullptr;
    uint64_t ring_value_[kRing]{};
    bool timed_[kRing]{};
    // Per-pass timestamps (times_, read once at start): kTimePoints queries a ring slot instead of the job's two. A
    // pass's end is stamped right after the barrier that follows it (ended, then stamp), where the GPU waits for it
    // anyway, so the stamps add no waits; marks go only where a barrier was just recorded. collect turns each job's into
    // a row of spans in ms (by hand-off n); every 30th hand-off, once answered, look-times.flag beside us has a thread
    // write them to look-times.csv from a copy (formatting them here would hold the renderer's queue, which waits on us
    // with a one-second rescue).
    bool times_ = false;
    unsigned time_stride_ = 2;
    uint8_t time_order_[kRing][kTimePoints]{};   // the points the slot's job marked, in order
    unsigned time_marked_[kRing]{}, time_eyes_[kRing]{};
    uint64_t time_n_[kRing]{};
    unsigned time_pending_ = kNoPoint;           // a pass ended, stamped at the next barrier
    struct TimeRow { uint64_t n; uint32_t eyes; float job, span[kTimePoints]; };
    std::vector<TimeRow> time_rows_, time_copy_;   // a ring of kTimeRows; the writer's copy, oldest first
    size_t time_count_ = 0;
    std::wstring time_flag_, time_csv_;
    std::thread time_writer_;
    std::atomic<bool> time_written_{true};       // the writer is done with time_copy_
    // `barrier` false: none just before (a point right after another, or VR's right eye after unbarriered work): a pass
    // still pending is then dropped, not stamped.
    void mark(ID3D12GraphicsCommandList *list, unsigned r, unsigned point, bool barrier = true);
    // A pass ended; one still pending had no barrier since its end (VR's right eye with nothing before its final): it is
    // dropped, its span empty, and this one's covers both.
    void ended(unsigned point) {
        if (times_)
            time_pending_ = point;
    }
    void stamp(ID3D12GraphicsCommandList *list, unsigned r) {
        if (time_pending_ != kNoPoint)
            mark(list, r, time_pending_);
    }
    void time_row(unsigned r);
    void time_poll();
    bool time_dump() const;
    unsigned ring_ = 0;
    uint64_t fence_value_ = 0, served_ = 0, seen_ = 0, debug_seen_ = 0;
    // Per view (the flat view or the left eye, the right eye):
    bool sr_missed_[2]{};   // a served job asked for DLSS and got none: the next evaluate starts DLSS's history afresh
    bool viewed_before_[2]{};   // the last served job drew the sun check view, which DLSS did not see
#ifdef XI12_SUN
    // The bodies built at this job's start, which both views trace (built once a job).
    D3D12_GPU_VIRTUAL_ADDRESS job_bodies_ = 0;
    D3D12_GPU_VIRTUAL_ADDRESS job_maps_ = 0;   // ... and the shadow maps drawn then (their description), when asked for
    bool lamp_soft_job_ = true;   // every view served this job has soft lamp shadows' pictures (they share one lamp block)
#endif
    UINT srv_size_ = 0;
    std::vector<Opened> open_;   // the newest acknowledged generation last
};

// The helper's own folder, without its last backslash (AMD's DLLs are found there).
static std::wstring own_folder() {
    wchar_t path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    wchar_t *slash = length && length < MAX_PATH ? wcsrchr(path, L'\\') : nullptr;
    if (!slash)
        return L".";
    *slash = 0;
    return path;
}

FILE *Helper::log() {
    if (!log_)
        log_ = helper_log();
    return log_;
}

// NGX for the process, started by the first feature that needs it (and again after a failure, from clean).
bool Helper::ngx_up() {
#ifdef XI12_NGX
    if (ngx_.started())
        return true;
    const wchar_t *folders[] = {nvidia_folder_.c_str()};
    if (ngx_.init(dev_.Get(), folders, nvidia_folder_.empty() ? 0 : 1, log()))
        return true;
    const unsigned result = ngx_.result();
    if (log())
        fprintf(log_, "ngx: %s (0x%08X)\n", ngx_.why(), result), fflush(log_);
    ngx_.shutdown(dev_.Get());   // whatever part of it did start (the callers report the failure)
    return false;
#else
    return false;
#endif
}

// After a feature failed to start: with no feature alive, NGX goes down, so the next try starts it (and finds its DLLs)
// from clean.
void Helper::ngx_idle_down() {
#ifdef XI12_NGX
    if (!sr_[0].started() && !sr_[1].started() && !rr_[0].started() && !rr_[1].started() && !fg_.started() && !nr_.started() && ngx_.started())
        ngx_.shutdown(dev_.Get());
#endif
}

// A feature made on a list of its own (`create` records it), run and finished before anything else: false when it could
// not be made (released, `failed` told why) or the game has gone.
template <class Feature, class Create, class Failed> bool Helper::make_alone(Feature &f, Create &&create, Failed &&failed) {
    const unsigned r = ring_++ % kRing;
    if (!wait_own(ring_value_[r]))
        return false;
    collect(r);
    alloc_[r]->Reset();
    list_[r]->Reset(alloc_[r].Get(), nullptr);
    const bool made = create(list_[r].Get());
    const HRESULT closed = list_[r]->Close();
    if (!made || FAILED(closed)) {   // nothing of the creation runs: a failed or unclosable list is never executed
        const unsigned result = made ? unsigned(closed) : f.result();
        f.release();
        failed(result);
        return false;
    }
    ID3D12CommandList *lists[] = {list_[r].Get()};
    queue_->ExecuteCommandLists(1, lists);
    ring_value_[r] = ++fence_value_;
    queue_->Signal(fence_.Get(), fence_value_);
    timed_[r] = false;
    wait_own(fence_value_);
    return true;
}

// The upscaler for a generation that asks for one (DLSS's or FSR's, Generation::upscaler): the feature made (or made
// again for another size, mode or upscaler) on its own list, finished before any evaluate. A failure leaves the copy
// until the next generation that asks for it.
void Helper::open_sr(const Generation &g, unsigned view) {
    const auto failed = [&](unsigned result) {
        InterlockedExchange(&c_->sr_result, LONG(result));
        InterlockedExchange(&c_->sr_state, PartFailed);
    };
    Upscaler *up = nullptr;
    if (generation_upscaler(g) == UpscalerFsr) {
#ifdef XI12_FFX
        Fsr &fsr = fsr_[view & 1];
        if (!fsr.started() && !fsr.start(dev_.Get(), own_folder().c_str(), log())) {
            const unsigned result = fsr.result();
            fsr.shutdown();
            return failed(result);
        }
        up = &fsr;
#endif
    } else {
#ifdef XI12_NGX
        Sr &sr = sr_[view & 1];
        if (!ngx_up())
            return failed(ngx_.result());
        if (!sr.started() && !sr.start(ngx_)) {
            const unsigned result = sr.result();
            sr.shutdown();
            ngx_idle_down();
            return failed(result);
        }
        up = &sr;
#endif
    }
    if (!up)
        return failed(0xBAD00001);   // FeatureNotSupported: built without that upscaler's SDK
    Upscaler *&in_use = up_[view & 1];
    // (The right eye's is made after the left's: the shared state is the left's then, so it is not taken as made.)
    if (in_use == up && up->fits(g) && (view || InterlockedCompareExchange(&c_->sr_state, 0, 0) == PartReady))
        return;
    // The other upscaler's feature, or this one's made before (after a failure), goes once our queue is past it.
    for (Upscaler *old : {in_use, up})
        if (old && old->ready()) {
            if (!wait_own(fence_value_))
                return;
            old->release();
        }
    in_use = up;
    if (!make_alone(*up, [&](ID3D12GraphicsCommandList *list) {
            return up->create(list, g.render_width, g.render_height, g.result_width, g.result_height, g.dlss, (g.before & GenerationHdr) != 0);
        }, failed))
        return;
    InterlockedExchange(&c_->sr_result, LONG(up->result()));
    InterlockedExchange(&c_->sr_state, PartReady);
    if (log()) {
        char which[96] = "";
#ifdef XI12_NGX
        if (up->kind() == UpscalerDlss)
            snprintf(which, sizeof which, "preset %u", sr_[view & 1].preset());
#endif
#ifdef XI12_FFX
        if (up->kind() == UpscalerFsr)
            snprintf(which, sizeof which, "AMD's %s", fsr_[view & 1].version());
#endif
        fprintf(log_, "sr: %s made%s, mode %u, %ux%u to %ux%u, %s, %.0f MB of video memory\n", up->name(),
                g.views == 2 ? (view ? " for the right eye" : " for the left eye") : "", g.dlss, g.render_width,
                g.render_height, g.result_width, g.result_height, which, double(up->memory()) / 1048576.0);
        fflush(log_);
    }
}

#ifdef XI12_NGX
// DLSS 5 for a flat generation that asks for it: its feature made for the result's size (or made again for another) on
// its own list, finished before any evaluate, as the upscaler's is. A failure leaves our picture until the next
// generation that asks for it (Control::nr_state tells the renderer).
void Helper::open_nr(const Generation &g) {
    // Its model as the pictures ask (0: NVIDIA's default, which is its newest in its file of October 2026), and its passes.
    const unsigned network = (g.before & GenerationNrModel) >> GenerationNrModelShift;
    const unsigned passes = 1 + ((g.before & GenerationNrPasses) >> GenerationNrPassesShift);
    const auto failed = [&](unsigned result) {
        InterlockedExchange(&c_->nr_result, LONG(result));
        InterlockedExchange(&c_->nr_state, PartFailed);
    };
    uint32_t width = 0, height = 0;   // its model's size: the result's, or smaller (Generation::before's bits 16 and 17)
    nr_model_size(g, width, height);
    if (nr_.fits(width, height, network) && nr_asked_ == passes && InterlockedCompareExchange(&c_->nr_state, 0, 0) == PartReady)
        return;
    if (!ngx_up())
        return failed(ngx_.result());
    if (!nr_.started() && !nr_.start(ngx_)) {
        const unsigned result = nr_.result();
        nr_.shutdown();
        ngx_idle_down();
        return failed(result);
    }
    if (nr_.ready()) {   // made for another size (or before a failure): it goes once our queue is past it
        if (!wait_own(fence_value_))
            return;
        nr_.release();
    }
    // (More passes than the card has room for: one pass, said in the log, sooner than no DLSS 5 for the session.)
    for (unsigned want = passes;; want = 1) {
        bool again = false;
        if (make_alone(nr_, [&](ID3D12GraphicsCommandList *list) { return nr_.create(list, width, height, network, want); },
                       [&](unsigned result) {
                           if (want == 1)
                               return failed(result);
                           if (log())
                               fprintf(log_, "nr: %u passes of DLSS 5 could not be made (0x%08X): one pass\n", want, result), fflush(log_);
                           again = true;
                       }))
            break;
        if (!again)   // (made with one pass and still refused, or the game ended)
            return;
    }
    nr_asked_ = passes;
    nr_missed_ = true;
    InterlockedExchange(&c_->nr_result, LONG(nr_.result()));
    InterlockedExchange(&c_->nr_state, PartReady);
    if (log())
        fprintf(log_, "nr: DLSS 5 made at %ux%u for pictures of %ux%u, model %u (0: NVIDIA's default), %u pass%s\n", width, height, g.result_width,
                g.result_height, network, nr_.passes(), nr_.passes() == 1 ? "" : "es"),
            fflush(log_);
}

// DLSS 5 on the flat view's finished result, when the hand-off asks: the result copied to its input (and made its model's
// size where that is smaller), its picture made, and its change mixed back onto the result by our own pass (how much of
// it each kind of pixel takes, its colours, our own broad light kept, the limits: kNrShader's `mix`). A refused evaluate
// leaves the result as it was (our picture); the next frame tries again.
// (shortcut: a whole copy of the result each frame; the final pass could write the input itself if the copy ever shows.)
void Helper::nr_job(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot) {
    uint32_t mw = 0, mh = 0;
    nr_model_size(g.desc, mw, mh);
    if (!slot.nr || !g.nr_heap || !nr_.ready() || nr_.width() != mw || nr_.height() != mh) {
        nr_missed_ = true;
        return;
    }
    constexpr D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                    kShared = D3D12_RESOURCE_STATE_COMMON;
    NrJob j{};
    j.width = g.desc.result_width, j.height = g.desc.result_height, j.model_width = mw, j.model_height = mh;
    j.render_width = g.desc.render_width, j.render_height = g.desc.render_height;
    // (Characters are told only where our scenery wrote its pictures this frame: the sun pass's inputs.)
    j.flags = (slot.nr_flags & 3u) | (g.effects ? 4u : 0u) | (slot.sun && g.sun_depth && g.sun_surface ? 8u : 0u) |
              (g.desc.before & GenerationHdr ? 16u : 0u);
    j.colours = slot.nr_colours, j.brighten = slot.nr_brighten, j.darken = slot.nr_darken, j.keep = slot.nr_keep;
    j.characters = slot.nr_characters, j.effects = slot.nr_effects, j.sky = slot.nr_sky;
    j.depth_step = depth_step(slot);
    j.depth_x = slot.projection[14], j.depth_y = slot.projection[11] * slot.projection[10];
    // An amount past 1 is ours to lay on (NVIDIA's own stops at 1: its file gives the same picture for any amount above).
    j.boost = slot.nr_amount > 1.f ? slot.nr_amount : 1.f;
    const auto pass = [&](unsigned which, uint32_t w, uint32_t h) {   // (NVIDIA's evaluate leaves the list's state its own: set anew each time)
        ID3D12DescriptorHeap *heaps[] = {g.nr_heap.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(nr_root_.Get());
        list->SetComputeRoot32BitConstants(0, sizeof j / 4, &j, 0);
        list->SetComputeRootDescriptorTable(1, g.nr_heap->GetGPUDescriptorHandleForHeapStart());
        list->SetPipelineState(nr_pso_[which].Get());
        list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    };
    turn(list, g.result.Get(), kWrite, D3D12_RESOURCE_STATE_COPY_SOURCE);
    turn(list, g.nr_in.Get(), kRead, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyResource(g.nr_in.Get(), g.result.Get());
    turn(list, g.nr_in.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kRead);
    turn(list, g.result.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, kWrite);
    if (g.nr_small) {
        pass(0, mw, mh);
        turn(list, g.nr_small.Get(), kWrite, kRead);
    }
    NrControls c;
    c.intensity = slot.nr_amount < 1.f ? slot.nr_amount : 1.f, c.tone = slot.nr_tone, c.structure = slot.nr_detail, c.skin = slot.nr_skin, c.style = slot.nr_look;
    c.auto_mask = slot.nr_flags & 4u ? 0 : 1;
    // Its passes, each on the picture the one before made; the last one writes nr_out, which the mix reads.
    const unsigned passes = g.nr_more ? nr_.passes() : 1;
    ID3D12Resource *from = g.nr_small ? g.nr_small.Get() : g.nr_in.Get(), *read = nullptr;   // (read: a pass's picture turned for reading)
    bool done = true;
    for (unsigned k = 0; k < passes && done; ++k) {
        ID3D12Resource *const to = (passes - 1 - k) & 1 ? g.nr_more.Get() : g.nr_out.Get();
        done = nr_.evaluate(list, from, g.motion.Get(), g.depth.Get(), to, nullptr, g.desc.render_width, g.desc.render_height,
                            slot.reset != 0 || nr_missed_, c, k);
        turn(list, read, kRead, kWrite), read = nullptr;
        if (done && k + 1 < passes)
            turn(list, to, kWrite, kRead), from = read = to;
    }
    if (done) {
        ID3D12Resource *const shared[3] = {g.effects.Get(), g.sun_depth.Get(), g.sun_surface.Get()};
        turn(list, g.nr_out.Get(), kWrite, kRead);
        pass(1, (mw + 7) / 8, (mh + 7) / 8);
        turn(list, g.nr_broad.Get(), kWrite, kRead);
        for (ID3D12Resource *r : shared)
            turn(list, r, kShared, kRead);
        pass(2, j.width, j.height);
        for (ID3D12Resource *r : shared)
            turn(list, r, kRead, kShared);
        turn(list, g.nr_broad.Get(), kRead, kWrite);
        turn(list, g.nr_out.Get(), kRead, kWrite);
    }
    turn(list, g.nr_small.Get(), kRead, kWrite);
    nr_missed_ = !done;
    nr_done_ = done;
    const LONG state = done ? PartReady : PartStalled;
    if (InterlockedExchange(&c_->nr_state, state) != state) {   // one line in the helper's log at each change
        InterlockedExchange(&c_->nr_result, LONG(nr_.result()));
        if (log())
            fprintf(log_, done ? "nr: DLSS 5 in use (0x%08X)\n" : "nr: DLSS 5 refused an evaluate; our picture meanwhile (0x%08X)\n",
                    nr_.result()), fflush(log_);
    }
}
#endif

// Ray Reconstruction for a generation whose job asks for traced light: made (or made again for another size or mode) on
// its own list, finished before any evaluate, the first time such a job comes (a pause of a moment, once). A failure
// leaves today's light until the next generation (Control::traced_state tells the renderer).
#ifdef XI12_NGX
void Helper::open_rr(const Generation &g, unsigned preset, unsigned view) {
    Rr &rr = rr_[view & 1];
    const auto failed = [&](unsigned result) {
        InterlockedExchange(&c_->traced_result, LONG(result));
        InterlockedExchange(&c_->traced_state, PartFailed);
    };
    if (rr.ready() && rr.mode() == g.dlss && rr.render_width() == g.render_width && rr.render_height() == g.render_height &&
        rr.output_width() == g.result_width && rr.output_height() == g.result_height && rr.preset() == preset)
        return;
    if (rr_tried_[view & 1] == g.number && rr_tried_preset_[view & 1] == preset)
        return;   // (it failed for these pictures: not again every frame)
    rr_tried_[view & 1] = g.number;
    rr_tried_preset_[view & 1] = preset;
    if (!ngx_up())
        return failed(ngx_.result());
    if (!rr.started() && !rr.start(ngx_)) {
        const unsigned result = rr.result();
        if (log())
            fprintf(log_, "rr: unavailable: %s\n", rr.why()), fflush(log_);
        rr.shutdown();
        ngx_idle_down();
        return failed(result);
    }
    if (rr.ready()) {   // made for another size or mode: the old feature goes once our queue is past it
        if (!wait_own(fence_value_))
            return;
        rr.release();
    }
    const auto not_made = [&](unsigned result) {   // (release leaves its why)
        if (log())
            fprintf(log_, "rr: not made: %s\n", rr.why()), fflush(log_);
        failed(result);
    };
    if (!make_alone(rr, [&](ID3D12GraphicsCommandList *list) {
            return rr.create(list, g.render_width, g.render_height, g.result_width, g.result_height, g.dlss, preset);
        }, not_made))
        return;
    rr_missed_[view & 1] = true;
    InterlockedExchange(&c_->traced_result, LONG(rr.result()));
    InterlockedExchange(&c_->traced_state, PartReady);
    if (log())
        fprintf(log_, "rr: Ray Reconstruction made%s, mode %u, model %u (0 NVIDIA's default, 1 D, 2 E, 3 F), %ux%u to %ux%u, %.0f MB of video memory\n",
                g.views == 2 ? (view ? " for the right eye" : " for the left eye") : "", g.dlss, preset, g.render_width,
                g.render_height, g.result_width, g.result_height, double(rr.memory()) / 1048576.0),
            fflush(log_);
}
#endif

#ifdef XI12_NGX
// Frame generation for a generation that asks for it (Generation::before's bit 8, flat): NVIDIA's, or AMD's (bit 13), made
// (or made again for another size or maker) on its own list, finished before the generation is acknowledged. A failure
// leaves `between` unwritten (Control::between_state says why) until the next generation that asks for it.
void Helper::open_fg(const Generation &g) {
    const auto failed = [&](unsigned result) {
        InterlockedExchange(&c_->between_result, LONG(result));
        InterlockedExchange(&c_->between_state, PartFailed);
    };
    Framegen *maker = nullptr;
    if (g.before & GenerationBetweenFsr) {
#ifdef XI12_FFX
        maker = &fsr_fg_;
#endif
    } else
        maker = &fg_;
    if (!maker)
        return failed(0xBAD00001);   // FeatureNotSupported: built without AMD's SDK
    if (fg_in_ == maker && maker->fits(g.result_width, g.result_height, g.render_width, g.render_height, between_format(g)))
        return;
    if (maker == &fg_) {
        if (!ngx_up())
            return failed(ngx_.result());
        if (!fg_.started() && !fg_.start(ngx_)) {
            const unsigned result = fg_.result();
            fg_.shutdown();
            ngx_idle_down();
            return failed(result);
        }
    }
#ifdef XI12_FFX
    else if (!fsr_fg_.started() && !fsr_fg_.start(dev_.Get(), own_folder().c_str(), log())) {
        const unsigned result = fsr_fg_.result();
        fsr_fg_.shutdown();
        return failed(result);
    }
#endif
    InterlockedExchange(&c_->between_most, LONG(maker->most()));   // (the renderer offers 3x and 4x by it)
    // The other maker's feature, or this one's made for another size, goes once our queue is past it.
    for (Framegen *old : {fg_in_, maker})
        if (old && old->ready()) {
            if (!wait_own(fence_value_))
                return;
            old->release();
        }
    fg_in_ = maker;
    if (!make_alone(*maker, [&](ID3D12GraphicsCommandList *list) {
            return maker->create(list, g.result_width, g.result_height, between_format(g), g.render_width, g.render_height);
        }, failed))
        return;
    fg_missed_ = true;
    InterlockedExchange(&c_->between_result, LONG(maker->result()));
    InterlockedExchange(&c_->between_state, PartReady);
    if (log()) {
        char which[96] = "";
#ifdef XI12_FFX
        if (maker == &fsr_fg_)
            snprintf(which, sizeof which, " (AMD's %s, %.0f MB of video memory)", fsr_fg_.version(), double(fsr_fg_.memory()) / 1048576.0);
#endif
        fprintf(log_, "fg: %s frame generation made%s, %ux%u (motion and depth %ux%u), up to %u frames between two\n", maker->name(),
                which, g.result_width, g.result_height, g.render_width, g.render_height, maker->most());
        fflush(log_);
    }
}

// The job's frame generation (the flat view, after its final pass): whether it runs, and what it needs from the slot
// (between_job runs it after the job). No camera this frame (or the feature not for these pictures): none, and the next
// evaluate is a reset.
bool Helper::between_take(Opened &g, const Slot &slot, unsigned r) {
    Framegen::Camera camera{};
    Framegen *fg = fg_in_;
    if (!fg || !fg->fits(g.desc.result_width, g.desc.result_height, g.desc.render_width, g.desc.render_height, between_format(g.desc)) ||
        (between_pq(g.desc.before) && !g.pq_heap) || !between_camera(slot, camera)) {
        fg_missed_ = true;
        fg_job_ = {&g, {}, {}, false, slot.n, r, 0};   // (no evaluate: only the skip buffer says so)
        return false;
    }
    const unsigned most = fg->most() ? fg->most() : 1;
    unsigned count = slot.between < g.between_count ? slot.between : g.between_count;
    if (count > most)
        count = most;
    fg_job_ = {&g, camera, {slot.jitter[0], slot.jitter[1]}, slot.reset != 0, slot.n, r, count ? count : 1};
    return true;
}

// The frames between the last job's result and this one's (one at 2x, into `between`; at 3x and 4x the others into
// `between_more`, an evaluate each), in a list of its own on our queue after the job's (everything back in COMMON
// there); it reads `result`, motion and depth while the renderer reads `result` too (both only read). The skip buffer
// first: its first word cleared (NVIDIA sets its first byte when the made frames should not be shown) and its second
// set, cleared again once every evaluate was recorded (a job without one, or one NVIDIA refused, leaves the last made
// frames in the pictures: not to be shown). A refused evaluate leaves the next evaluate a reset.
void Helper::between_job() {
    FgJob job = fg_job_;
    fg_job_ = {};
    Opened &g = *job.g;
    const unsigned r = job.r;
    ID3D12GraphicsCommandList2 *list = fg_list_[r].Get();
    fg_alloc_[r]->Reset();
    list->Reset(fg_alloc_[r].Get(), nullptr);
    const D3D12_GPU_VIRTUAL_ADDRESS skip = fg_skip_ ? fg_skip_->GetGPUVirtualAddress() : 0;
    const auto skip_to = [&](D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES state) {
        const D3D12_RESOURCE_BARRIER t{D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, D3D12_RESOURCE_BARRIER_FLAG_NONE,
                                       {fg_skip_.Get(), 0, from, state}};
        list->ResourceBarrier(1, &t);
    };
    if (skip) {
        skip_to(D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER words[2]{{skip, 0}, {skip + 4, 1}};
        list->WriteBufferImmediate(2, words, nullptr);
    }
    bool done = false;
    if (job.count) {
        ID3D12Resource *made[max_between] = {g.between.Get(), g.between_more[0].Get(), g.between_more[1].Get()};
        D3D12_RESOURCE_BARRIER b[3 + max_between]{};
        ID3D12Resource *read[3] = {g.result.Get(), g.motion.Get(), g.depth.Get()};
        unsigned n = 0;
        const auto to = [&](ID3D12Resource *res, D3D12_RESOURCE_STATES state) { b[n++] = transition(res, D3D12_RESOURCE_STATE_COMMON, state); };
        for (ID3D12Resource *res : read)
            to(res, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        for (unsigned i = 0; i < job.count; ++i)
            to(made[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list->ResourceBarrier(n, b);
        if (skip)
            skip_to(D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        // NVIDIA's with an HDR world: the result in HDR10's form (look_pq.hlsl) is what it reads.
        ID3D12Resource *picture = g.result.Get();
        D3D12_RESOURCE_BARRIER pq_read = transition(g.pq.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (between_pq(g.desc.before)) {
            ID3D12DescriptorHeap *own[] = {g.pq_heap.Get()};
            list->SetDescriptorHeaps(1, own);
            list->SetComputeRootSignature(pq_root_.Get());
            const float white = between_pq_white / 10000.f;
            list->SetComputeRoot32BitConstants(0, 1, &white, 0);
            list->SetComputeRootDescriptorTable(1, g.pq_heap->GetGPUDescriptorHandleForHeapStart());
            list->SetPipelineState(pq_pso_.Get());
            list->Dispatch((g.desc.result_width + 7) / 8, (g.desc.result_height + 7) / 8, 1);
            list->ResourceBarrier(1, &pq_read);
            picture = g.pq.Get();
        }
        done = true;
        for (unsigned i = 0; i < job.count && done; ++i)
            done = fg_in_->evaluate(list, picture, g.motion.Get(), g.depth.Get(), made[i], job.camera, job.jitter[0], job.jitter[1],
                                    job.reset || fg_missed_, job.n, fg_skip_.Get(), job.count, i + 1);
        if (picture == g.pq.Get()) {
            std::swap(pq_read.Transition.StateBefore, pq_read.Transition.StateAfter);
            list->ResourceBarrier(1, &pq_read);
        }
        for (unsigned i = 0; i < n; ++i)
            std::swap(b[i].Transition.StateBefore, b[i].Transition.StateAfter);
        list->ResourceBarrier(n, b);
        if (skip)
            skip_to(D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
    }
    if (skip) {
        if (done) {
            const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER made_word{skip + 4, 0};
            list->WriteBufferImmediate(1, &made_word, nullptr);
        }
        skip_to(D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    }
    // The job's time runs on to here; with the timestamps on, the evaluate's span from the job's last point. The slot's
    // timestamps are resolved again.
    if (times_ && time_marked_[r] < kTimePoints) {
        list->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, r * time_stride_ + TimeBetween);
        time_order_[r][time_marked_[r]++] = uint8_t(TimeBetween);
    }
    list->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, r * time_stride_ + TimeJobEnd);
    list->ResolveQueryData(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, r * time_stride_, time_stride_, readback_.Get(),
                           r * time_stride_ * sizeof(uint64_t));
    bool closed = SUCCEEDED(list->Close());
    if (!closed && skip) {   // NVIDIA's evaluate left the list unusable: nothing of it runs but "do not show the made frames"
        done = false;
        list->Reset(fg_alloc_[r].Get(), nullptr);
        skip_to(D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER missing{skip + 4, 1};
        list->WriteBufferImmediate(1, &missing, nullptr);
        skip_to(D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        closed = SUCCEEDED(list->Close());
    }
    if (!closed)
        done = false;
    else {
        ID3D12CommandList *lists[] = {list};
        queue_->ExecuteCommandLists(1, lists);
        ring_value_[r] = ++fence_value_;   // (the ring slot, its timestamps and the pictures' last use wait for this list too)
        queue_->Signal(fence_.Get(), fence_value_);
        g.last_use = fence_value_;
    }
    if (!job.count)
        return;   // (no evaluate was asked of NVIDIA: its state stays as it was)
    fg_missed_ = !done;
    const LONG state = done ? PartReady : PartStalled;
    if (InterlockedCompareExchange(&c_->between_state, 0, 0) != state) {
        InterlockedExchange(&c_->between_result, LONG(fg_in_->result()));
        InterlockedExchange(&c_->between_state, state);
        if (log())
            fprintf(log_, done ? "fg: %s's evaluates taken (0x%08X)\n" : "fg: %s refused an evaluate; the next one starts afresh (0x%08X)\n",
                    fg_in_->name(), fg_in_->result()),
                fflush(log_);
    }
}
#endif

// Each frame's upscaler evaluate: the shared state follows it, with one line in the helper's log at each change.
void Helper::sr_frame(bool evaluated, unsigned result) {
    const LONG state = evaluated ? PartReady : PartStalled;   // still made: the next frame that asks tries again
    if (InterlockedCompareExchange(&c_->sr_state, 0, 0) == state)
        return;
    InterlockedExchange(&c_->sr_result, LONG(result));
    InterlockedExchange(&c_->sr_state, state);
    if (log())
        fprintf(log_, evaluated ? "sr: evaluates work again (0x%08X)\n" : "sr: an evaluate failed (0x%08X); the copy until one works\n",
                result), fflush(log_);
}

HRESULT Helper::open_shared(const wchar_t *kind, uint64_t generation, REFIID iid, void **out) {
    wchar_t name[128];
    object_name(name, mapping_, kind, generation);
    if (!generation)   // the objects opened once, at start
        start_line("the renderer's %ls", kind);
    return open_shared_name(dev_.Get(), name, iid, out, generation ? nullptr : helper_log());
}

// A start-up step's line, unless an earlier step failed (it is skipped then).
static void step(HRESULT hr, const char *what) {
    if (SUCCEEDED(hr))
        start_line("%s", what);
}

HRESULT Helper::start() {
    start_line("the game's process");
    owner_ = OpenProcess(SYNCHRONIZE, FALSE, c_->owner_pid);
    HRESULT hr = owner_ ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    if (c_->debug && SUCCEEDED(hr)) {
        start_line("the debug layer");
        ComPtr<ID3D12Debug> debug;
        hr = D3D12GetDebugInterface(IID_PPV_ARGS(&debug));
        if (SUCCEEDED(hr)) {
            debug->EnableDebugLayer();
            ComPtr<ID3D12Debug1> validation;
            if (c_->debug > 1 && SUCCEEDED(hr = debug.As(&validation)))
                validation->SetEnableGPUBasedValidation(TRUE);
        }
        log();
    }
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> adapter;
    const LUID luid{c_->adapter_low, c_->adapter_high};
    step(hr, "the graphics card");
    if (SUCCEEDED(hr))
        hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr))
        hr = factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter));
    step(hr, "the device");
    if (SUCCEEDED(hr))
        hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev_));
    if (SUCCEEDED(hr) && c_->debug && SUCCEEDED(dev_.As(&info_))) {
        info_->SetMessageCountLimit(4096);
        InterlockedExchange(&c_->debug_active, LONG(c_->debug));
    }
    step(hr, "the queue, its fence and the renderer's wake event");
    if (SUCCEEDED(hr)) {
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        hr = dev_->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_));
    }
    if (SUCCEEDED(hr))
        hr = dev_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
    if (SUCCEEDED(hr) && !(event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr)))
        hr = HRESULT_FROM_WIN32(GetLastError());
    if (SUCCEEDED(hr)) {
        wchar_t name[128];
        object_name(name, mapping_, L"wake");
        if (!(wake_ = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name)))
            hr = HRESULT_FROM_WIN32(GetLastError());
    }
    if (InterlockedCompareExchange(&c_->cpu_fences, 0, 0)) {   // under Wine: our own three, and the relay
        step(hr, "the fences' relay (no shared fences)");
        if (SUCCEEDED(hr))
            hr = dev_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&inputs_));
        if (SUCCEEDED(hr))
            hr = dev_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done_));
        if (SUCCEEDED(hr))
            hr = dev_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&between_done_));
        wchar_t name[128];
        object_name(name, mapping_, L"tohelper");
        if (SUCCEEDED(hr) && !(to_helper_ = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name)))
            hr = HRESULT_FROM_WIN32(GetLastError());
        object_name(name, mapping_, L"togame");
        if (SUCCEEDED(hr) && !(to_game_ = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name)))
            hr = HRESULT_FROM_WIN32(GetLastError());
        if (SUCCEEDED(hr) && !relay_.start({{done_.Get(), &c_->relay_done}, {between_done_.Get(), &c_->relay_between}},
                                           {{inputs_.Get(), &c_->relay_inputs}}, to_game_, to_helper_))
            hr = E_OUTOFMEMORY;
    } else {
        if (SUCCEEDED(hr))
            hr = open_shared(L"inputs", 0, IID_PPV_ARGS(&inputs_));
        if (SUCCEEDED(hr))
            hr = open_shared(L"done", 0, IID_PPV_ARGS(&done_));
        if (SUCCEEDED(hr))
            hr = open_shared(L"fgdone", 0, IID_PPV_ARGS(&between_done_));
    }
    if (SUCCEEDED(hr) && FAILED(open_shared(L"fgskip", 0, IID_PPV_ARGS(&fg_skip_))))
        fg_skip_.Reset();   // (the renderer could not make it: made frames shown as they come)
    ComPtr<ID3DBlob> code, errors;
    step(hr, "the copy's shader (d3dcompiler_47)");
    if (SUCCEEDED(hr))
        hr = D3DCompile(kShader, sizeof kShader - 1, "look_copy", nullptr, nullptr, "main", "cs_5_0",
                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    step(hr, "the copy's pipeline");
    if (SUCCEEDED(hr)) {
        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[0].NumDescriptors = 3;   // colour, DLSS's output, the sun pass's picture
        ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        ranges[1].NumDescriptors = 1;
        ranges[1].OffsetInDescriptorsFromTableStart = 3;
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.Num32BitValues = 6;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 2;
        params[1].DescriptorTable.pDescriptorRanges = ranges;
        D3D12_ROOT_SIGNATURE_DESC rd{};
        rd.NumParameters = 2;
        rd.pParameters = params;
        hr = make_root(dev_.Get(), rd, root_, &errors);
    }
    if (SUCCEEDED(hr))
        hr = make_pipeline(dev_.Get(), root_.Get(), {code->GetBufferPointer(), code->GetBufferSize()}, pso_);
    step(hr, "the command lists");
    for (unsigned i = 0; i < kRing && SUCCEEDED(hr); ++i) {
        hr = dev_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc_[i]));
        if (SUCCEEDED(hr))
            hr = dev_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc_[i].Get(), nullptr, IID_PPV_ARGS(&list_[i]));
        if (SUCCEEDED(hr))
            hr = list_[i]->Close();
#ifdef XI12_NGX
        if (SUCCEEDED(hr))
            hr = dev_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&fg_alloc_[i]));
        if (SUCCEEDED(hr))
            hr = dev_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, fg_alloc_[i].Get(), nullptr, IID_PPV_ARGS(&fg_list_[i]));
        if (SUCCEEDED(hr))
            hr = fg_list_[i]->Close();
#endif
    }
    wchar_t times[4]{};   // the per-pass timestamps: asked for once, here
    times_ = GetEnvironmentVariableW(L"XI12_LOOK_TIMES", times, 4) == 1 && times[0] == L'1';
    if (times_) {
        wchar_t path[MAX_PATH];
        const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
        if (wchar_t *slash = length && length < MAX_PATH ? wcsrchr(path, L'\\') : nullptr) {
            *slash = 0;
            time_flag_ = std::wstring(path) + L"\\look-times.flag";
            time_csv_ = std::wstring(path) + L"\\look-times.csv";
            time_rows_.resize(kTimeRows);
            time_copy_.reserve(kTimeRows);
            time_stride_ = kTimePoints;
        } else
            times_ = false;
        if (log())
            fprintf(log_, times_ ? "times: per-pass timestamps on (look-times.flag here writes look-times.csv)\n"
                                 : "times: asked for, but our folder is not known; off\n"), fflush(log_);
    }
    step(hr, "the timestamps");
    if (SUCCEEDED(hr)) {
        D3D12_QUERY_HEAP_DESC qd{};
        qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        qd.Count = time_stride_ * kRing;
        hr = dev_->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries_));
    }
    if (SUCCEEDED(hr)) {
        hr = make_buffer(dev_.Get(), time_stride_ * kRing * sizeof(uint64_t), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, readback_);
        if (SUCCEEDED(hr))
            hr = readback_->Map(0, nullptr, reinterpret_cast<void **>(const_cast<uint64_t **>(&ticks_)));
    }
    UINT64 frequency = 0;
    if (SUCCEEDED(hr))
        hr = queue_->GetTimestampFrequency(&frequency);
    if (SUCCEEDED(hr)) {
        write64(c_->gpu_frequency, frequency);
        srv_size_ = dev_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    if (FAILED(hr) && errors && log())
        fprintf(log_, "shader or root signature: %.*s\n", int(errors->GetBufferSize()), static_cast<const char *>(errors->GetBufferPointer()));
#ifdef XI12_SUN
    if (SUCCEEDED(hr)) {   // the parts the look in use (or the last game's) wants, now; the rest at their first use
        wchar_t early[8]{};
        const DWORD length = GetEnvironmentVariableW(L"XI12_LIGHT_EARLY", early, 8);
        const unsigned parts = length && length < 8 ? unsigned(wcstoul(early, nullptr, 10)) : 0u;
        open_parts((parts & EarlySun) != 0, (parts & EarlyBounce) != 0, (parts & EarlyTraced) != 0, false);
    }
#else
    InterlockedExchange(&c_->sun_result, LONG(0xBAD00001));   // built without the sun pass (no dxc)
    InterlockedExchange(&c_->sun_state, PartFailed);
    InterlockedExchange(&c_->bounce_result, LONG(0xBAD00001));
    InterlockedExchange(&c_->bounce_state, PartFailed);
#endif
    return hr;
}

#ifdef XI12_NGX
// DLSS 5's own passes, for the first generation that asks for DLSS 5 (open_generation); without them no DLSS 5 here (that
// generation and every later one is told so).
void Helper::open_nr_programs() {
    nr_tried_ = true;
    {
        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[0].NumDescriptors = kNrViews;
        ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        ranges[1].NumDescriptors = kNrWrites;
        ranges[1].OffsetInDescriptorsFromTableStart = kNrViews;
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.Num32BitValues = sizeof(NrJob) / 4;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 2;
        params[1].DescriptorTable.pDescriptorRanges = ranges;
        D3D12_STATIC_SAMPLER_DESC smooth{};
        smooth.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        smooth.AddressU = smooth.AddressV = smooth.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        smooth.MaxLOD = D3D12_FLOAT32_MAX;
        D3D12_ROOT_SIGNATURE_DESC rd{};
        rd.NumParameters = 2, rd.pParameters = params, rd.NumStaticSamplers = 1, rd.pStaticSamplers = &smooth;
        ComPtr<ID3DBlob> program;
        bool made = SUCCEEDED(make_root(dev_.Get(), rd, nr_root_));
        static const char *const entries[3] = {"down", "spread", "mix"};
        for (unsigned i = 0; i < 3 && made; ++i)
            made = SUCCEEDED(D3DCompile(kNrShader, sizeof kNrShader - 1, "look_nr", nullptr, nullptr, entries[i], "cs_5_0",
                                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &program, nullptr)) &&
                   SUCCEEDED(make_pipeline(dev_.Get(), nr_root_.Get(), {program->GetBufferPointer(), program->GetBufferSize()}, nr_pso_[i]));
        if (!made) {
            for (auto &pso : nr_pso_)
                pso.Reset();
            if (log())
                fprintf(log_, "nr: DLSS 5's own passes could not be made; no DLSS 5 here\n"), fflush(log_);
        }
    }
}
#endif

#ifdef XI12_SUN
// The scene ring and the sun pass's pipeline. A card or driver without ray tracing tier 1.1 here (or a failure) leaves
// the sun off with its reason in sun_state and sun_result; the rest of the helper is unaffected.
void Helper::open_sun() {
    HRESULT hr = S_OK;
    if (!scene_.open(mapping_, dev_.Get(), queue_.Get(), fence_.Get(), &fence_value_))
        hr = HRESULT(scene_.result() ? scene_.result() : unsigned(E_FAIL));
    // Without ray tracing tier 1.1 here: the sun from the shadow maps alone; no lamps, contact shading or bounce light.
    const bool rays = SUCCEEDED(hr) && scene_.rays();
    if (SUCCEEDED(hr)) {
        // All on the scene's heap: the generation's own views (t1..t4: colour, depth, the sun term, our scenery's depth;
        // u0: the picture; t7: our scenery's surface), and from the heap's start the alpha-tested shapes' buffers (space
        // 1) and textures (space 2).
        D3D12_DESCRIPTOR_RANGE ranges[5]{};
        ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 4, 1, 0, 0};
        ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 4};
        ranges[2] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 7, 0, 5};
        ranges[3] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 1, 0};
        ranges[4] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 2, 0};
        // ... and, for soft edges, u2 and u3 after them: the hard shadow and the tiles' bits (read only with gate.y).
        // ... and t8 after those: our scenery's lamp surface (read only by the `lamps` program).
        // ... and u4 after that: the lamps' whole light (written only by `lamps` with soft lamp shadows).
        // ... and u5 after that: light shafts' walks (written only by `shafts`).
        // ... and t9 after that: each pixel's own colour as layered (read only by `lamps`; flat).
        const D3D12_DESCRIPTOR_RANGE own[7] = {ranges[0], ranges[1], ranges[2], {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 2, 0, 6},
                                               {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 8, 0, 8}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 4, 0, 9},
                                               {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 9, 0, 11}};
        D3D12_ROOT_PARAMETER params[9]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.Num32BitValues = sizeof(SunJob) / 4;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;   // t0: the scene
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable = {7, own};
        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;   // u1: the pass's counts
        params[3].Descriptor.ShaderRegister = 1;
        params[4].ParameterType = params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[4].DescriptorTable = {1, ranges + 3};
        params[5].DescriptorTable = {1, ranges + 4};
        params[6].ParameterType = params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;   // t5 the bodies, t6 their fades
        params[6].Descriptor.ShaderRegister = 5;
        params[7].Descriptor.ShaderRegister = 6;
        params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;   // b1: the lamps (the `lamps` program only)
        params[8].Descriptor.ShaderRegister = 1;
        D3D12_STATIC_SAMPLER_DESC wrap{};   // s0: linear and wrapped, every level
        wrap.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        wrap.AddressU = wrap.AddressV = wrap.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        wrap.MaxLOD = D3D12_FLOAT32_MAX;
        D3D12_ROOT_SIGNATURE_DESC rd{};
        rd.NumParameters = 9;
        rd.pParameters = params;
        rd.NumStaticSamplers = 1;
        rd.pStaticSamplers = &wrap;
        ComPtr<ID3DBlob> errors;
        hr = make_root(dev_.Get(), rd, sun_root_, &errors);
        if (FAILED(hr) && errors && log())
            fprintf(log_, "sun: root signature: %.*s\n", int(errors->GetBufferSize()), static_cast<const char *>(errors->GetBufferPointer()));
    }
    if (SUCCEEDED(hr) && rays)
        make_pipeline(dev_.Get(), sun_root_.Get(), {kLookSunCs, sizeof kLookSunCs}, sun_pso_);   // the map pipeline can still serve if this one fails
    if (SUCCEEDED(hr)) {   // the shadow maps on every card (without them and without rays: no sun)
        HRESULT maps = make_pipeline(dev_.Get(), sun_root_.Get(), {kLookSunMaps_main, sizeof kLookSunMaps_main}, map_sun_pso_);
        if (SUCCEEDED(maps) && !sun_pso_)
            maps = maps_.open(dev_.Get(), scene_);   // ray tracing can start without the four depth maps
        if (SUCCEEDED(maps) && FAILED(make_pipeline(dev_.Get(), sun_root_.Get(), {kLookSunMaps_shafts, sizeof kLookSunMaps_shafts}, map_shaft_pso_)))
            map_shaft_pso_.Reset();   // (no light shafts from the maps)
        if (FAILED(maps)) {
            maps_.close();
            map_sun_pso_.Reset();
            if (!sun_pso_)
                hr = maps;
            if (log())
                fprintf(log_, "sun: shadow maps unavailable (0x%08X)\n", unsigned(maps)), fflush(log_);
        }
    }
    if (SUCCEEDED(hr) && rays) {
        // Lamps and torches as our own lights (not needed for the sun: without it the game's lamp light stays). The
        // program reads the picture it writes, which this format allows only on some hardware.
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{DXGI_FORMAT_R8G8B8A8_UNORM};
        HRESULT lamps = rays ? dev_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof support) : E_NOTIMPL;
        if (SUCCEEDED(lamps) && !(support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD))
            lamps = E_NOTIMPL;
        if (SUCCEEDED(lamps))
            lamps = make_pipeline(dev_.Get(), sun_root_.Get(), {kLookSunLampsCs, sizeof kLookSunLampsCs}, lamp_pso_);
        if (SUCCEEDED(lamps))
            lamps = make_buffer(dev_.Get(), kRing * kLampBlock, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, lamp_constants_);
        if (SUCCEEDED(lamps))
            lamps = lamp_constants_->Map(0, nullptr, reinterpret_cast<void **>(&lamp_constant_values_));
        InterlockedExchange(&c_->lamp_state, SUCCEEDED(lamps) ? PartReady : PartOff);
        if (FAILED(lamps)) {
            lamp_pso_.Reset();
            lamp_constants_.Reset();
            lamp_constant_values_ = nullptr;
            if (log())
                fprintf(log_, "sun: lamps and torches as our own lights unavailable (0x%08X); the game's lamp light stays\n", unsigned(lamps)), fflush(log_);
        }
    }
    if (SUCCEEDED(hr) && rays) {   // contact shading's ray pass; without it, none
        if (FAILED(make_pipeline(dev_.Get(), sun_root_.Get(), {kLookSunOcclusionCs, sizeof kLookSunOcclusionCs}, ao_pso_)))
            ao_pso_.Reset();
        if (FAILED(make_pipeline(dev_.Get(), sun_root_.Get(), {kLookSunShaftsCs, sizeof kLookSunShaftsCs}, shaft_pso_)))   // ... and light shafts' walk
            shaft_pso_.Reset();
    }
    if (SUCCEEDED(hr)) {
        // Soft shadow edges, contact shading's filter and the picture's last steps: one table each (t0 to t12: colour,
        // depth, the sun term, our depth, the hard shadow, the half-softened one, the tiles, the edge tiles, then
        // `compose`'s: the lamps' whole light, their half-softened shadow and edge tiles, contact shading's mean along the
        // rows, shafts' walks; u0 to u3: the picture, the half-softened one, the tiles, the edge tiles), the job's
        // constants, and `compose`'s steps (b1). A failure here leaves the hard shadow, no contact shading and no shafts.
        const D3D12_DESCRIPTOR_RANGE table[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 13, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 4, 0, 0, 13}};
        D3D12_ROOT_PARAMETER params[3]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.Num32BitValues = sizeof(SoftJob) / 4;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {2, table};
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[2].Descriptor.ShaderRegister = 1;
        D3D12_ROOT_SIGNATURE_DESC rd{};
        rd.NumParameters = 3;
        rd.pParameters = params;
        HRESULT soft = make_root(dev_.Get(), rd, soft_root_);
        const D3D12_SHADER_BYTECODE code[6] = {{kLookSoft_tidy, sizeof kLookSoft_tidy}, {kLookSoft_spread, sizeof kLookSoft_spread},
                                               {kLookSoft_across, sizeof kLookSoft_across},
                                               {kLookSoft_occlude_across, sizeof kLookSoft_occlude_across},
                                               {kLookSoft_compose, sizeof kLookSoft_compose}, {kLookSoft_air, sizeof kLookSoft_air}};
        for (unsigned i = 0; i < 6 && SUCCEEDED(soft); ++i)
            soft = make_pipeline(dev_.Get(), soft_root_.Get(), code[i], soft_pso_[i]);
        if (SUCCEEDED(soft)) {
            soft = make_buffer(dev_.Get(), kRing * kComposeSlots * kComposeBlock, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                               compose_constants_);
            if (SUCCEEDED(soft))
                soft = compose_constants_->Map(0, nullptr, reinterpret_cast<void **>(&compose_constant_values_));
        }
        if (FAILED(soft)) {
            for (auto &p : soft_pso_)
                p.Reset();
            compose_constants_.Reset();
            if (log())
                fprintf(log_, "sun: soft edges unavailable (0x%08X); hard shadows\n", unsigned(soft)), fflush(log_);
        }
    }
    // The counts: each ring slot's own, and a mapped copy the CPU reads once the slot's job is done.
    if (SUCCEEDED(hr))
        hr = make_buffer(dev_.Get(), kRing * 2 * kSunCounts, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, sun_counts_);
    if (SUCCEEDED(hr))
        hr = make_buffer(dev_.Get(), kRing * 2 * kSunCounts, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, sun_counts_back_);
    if (SUCCEEDED(hr))
        hr = sun_counts_back_->Map(0, nullptr, reinterpret_cast<void **>(const_cast<uint32_t **>(&sun_counted_)));
    // the bodies' builds, on the job lists (without them the sun works on, bodies casting nothing). Without rays the
    // bodies cast in the shadow maps.
    if (SUCCEEDED(hr) && rays) {
        HRESULT bodies = bodies_.open(dev_.Get(), fence_.Get(), &fence_value_, c_);
        for (unsigned i = 0; i < kRing && SUCCEEDED(bodies); ++i)
            bodies = list_[i].As(&list4_[i]);
        if (FAILED(bodies)) {   // the renderer is told, and does no bodies' work for this link
            bodies_.close();
            for (auto &l : list4_)
                l.Reset();
            write64(c_->bodies_refused, bodies_refused_all);
        }
        if (log())
            fprintf(log_, SUCCEEDED(bodies) ? "sun: bodies can cast here\n" : "sun: bodies cannot cast here (0x%08X)\n", unsigned(bodies)),
                fflush(log_);
    }
    const unsigned features = (sun_pso_ ? SunRays : 0) | (map_sun_pso_ ? SunMaps : 0) | (soft_pso_[0] ? SunSoft : 0)
        | (soft_pso_[5] && shaft_pso_ ? RayShafts : 0) | (soft_pso_[5] && map_shaft_pso_ ? MapShafts : 0);
    InterlockedExchange(&c_->sun_features, SUCCEEDED(hr) ? LONG(features) : 0);
    InterlockedExchange(&c_->sun_result, LONG(hr));
    InterlockedExchange(&c_->sun_state, SUCCEEDED(hr) ? PartReady : PartFailed);
    if (log()) {
        if (FAILED(hr))
            fprintf(log_, "sun: unavailable: %s (0x%08X)\n", scene_.result() ? scene_.why() : "the pass's pipeline", unsigned(hr));
        else
            fprintf(log_, rays ? "sun: the scene ring is open; ray tracing here%s\n" : "sun: the scene ring is open; no ray tracing on this card: shadow maps%s\n",
                    map_sun_pso_ ? (rays ? " (shadow maps too, when asked for)" : "") : "");
        fflush(log_);
    }
    if (FAILED(hr)) {
        maps_.close();
        map_sun_pso_.Reset();
        map_shaft_pso_.Reset();
        scene_.close();
        bodies_.close();
        sun_pso_.Reset();
        lamp_pso_.Reset();
        lamp_constants_.Reset();
        lamp_constant_values_ = nullptr;
        InterlockedExchange(&c_->lamp_state, PartOff);
        sun_counted_ = nullptr;
        sun_counts_.Reset();
        sun_counts_back_.Reset();
    }
}

// The sun pass: `width` x `height` of the game's picture into the generation's sun picture, the shadows taken off; its
// counts into ring slot `r`'s, this eye's.
bool Helper::sun_pass(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, uint32_t width, uint32_t height, unsigned r,
                      bool air) {
    const unsigned eye = TimeEye + (g.view & 1) * kEyePoints;   // this eye's timestamps
    const UINT64 counts_at = (2 * r + (g.view & 1)) * kSunCounts;
    float mip_bias = 0;
    const D3D12_GPU_VIRTUAL_ADDRESS tlas = scene_.tlas(slot.scene_frame, mip_bias);   // the casters sent with this picture
    // The camera: Stage 2's rebuild (look_motion.cpp), unshifted, and the view's inverse back to the world.
    const float *p = slot.projection;
    SunJob j{};
    const float lx = -slot.sun_light[0], ly = -slot.sun_light[1], lz = -slot.sun_light[2];   // toward the light
    const float len = sqrtf(lx * lx + ly * ly + lz * lz);
    const bool camera = invert4(slot.view, j.inverse_view) && len > 1e-6f && p[14] != 0;
    // The shadow maps in place of rays: on a card without them, or where the renderer asks (record drew them).
    const bool maps = map_sun_pso_ && (!sun_pso_ || slot.sun_maps);
    ID3D12PipelineState *const sun_program = maps ? map_sun_pso_.Get() : sun_pso_.Get();
    ID3D12PipelineState *const shaft_program = maps ? map_shaft_pso_.Get() : shaft_pso_.Get();
    const bool can = sun_program && g.sun_lit && slot.motion_valid && camera;
    const D3D12_GPU_VIRTUAL_ADDRESS bodies = can ? job_bodies_ : 0;   // this job's bodies (record built them; lamps' and contact shading's rays)
    const char *why = !sun_program ? "no pipeline" : !g.sun_lit ? "no picture for it" : !slot.motion_valid ? "no motion this frame" :
                      !camera ? "no camera or light this frame" : maps ? (job_maps_ ? "shadow maps" : "no shadow maps this job") :
                      !tlas && !bodies ? "no casters built yet" : "traced";
    if (strcmp(why, sun_why_) && (sun_why_ = why, log())) {
        fprintf(log_, "sun: %s (hand-off %llu, scene frame %llu, %u casters, %u shapes, %u bodies)\n", why,
                static_cast<unsigned long long>(slot.n), static_cast<unsigned long long>(slot.scene_frame), scene_.instances(),
                scene_.assets(), slot.bodies_pool ? slot.bodies : 0u);
        fflush(log_);
    }
    if (!can || (maps ? !job_maps_ : !tlas && !bodies))
        return false;
    slot_camera(slot, j);
    j.depth_map[3] = depth_step(slot);
    j.size[0] = float(width), j.size[1] = float(height), j.size[2] = 1.f / float(width), j.size[3] = 1.f / float(height);
    j.jitter[2] = slot.sun_strength < 0.f ? 0.f : slot.sun_strength > 1.f ? 1.f : slot.sun_strength;   // the strength
    j.jitter[3] = mip_bias;
    j.light[0] = lx / len, j.light[1] = ly / len, j.light[2] = lz / len;
    j.casters[0] = maps || tlas != 0, j.casters[1] = bodies != 0;   // (the maps hold both)
    // The view: L6 step A's check view (1); with our own light also sun only (2) and no sun (3), without it the picture.
    j.casters[2] = slot.sun_own ? (slot.sun_view <= 3 ? slot.sun_view : 0u) : slot.sun_view == 1 ? 1u : 0u;
    j.casters[3] = slot.sun_own != 0;   // our own sun and moon light
    j.light[3] = j.casters[2] == 0 ? hdr_dials(g.desc, slot) : 0.f;   // an HDR world's dials, in the picture (0: none)
    // the turned faces' rule, its gate within the command's range (0, or not a number: off; never with our own
    // light, which has no turned faces).
    const float gate = slot.sun_own ? 0.f : slot.sun_turned;
    j.gate[0] = gate > 0.f ? (gate < 0.25f ? 0.25f : gate > 20.f ? 20.f : gate) : 0.f;
    if (j.gate[0] > 0.f)
        sun_gate_ = j.gate[0];
    // Soft edges: with our own light, in the picture (no check view), where this generation has the filter's pictures.
    const bool soft = slot.sun_own && slot.sun_soft > 0.f && j.casters[2] == 0 && g.soft_heap;
    // Its value: 2 tan(half the light's size), which the shadow maps' build needs too (look_sun.hlsl's map_shadow).
    const float soft_degrees = slot.sun_soft < 2.f ? slot.sun_soft : 2.f;
    j.gate[1] = soft ? 2 * tanf(soft_degrees * 0.00872664626f) : 0.f;
    // A's fork: small shadows' softness: slot.small_soft is the widest a small blocker's shadow edge may spread, in units
    // (0 to 0.5); a character's or cut-out's blocker counts at least that over 2 tan(half the light's size) away, so the
    // spread does not hang on the light's size (at 0.3 degrees, 0.4 units is about 76 units off). Sent as a negative
    // gate.x, which our own light leaves unused (look_sun.hlsl's nearest(), the sun pass only). (Test 6, Live: as a
    // plain distance of at most 16 units it softened by under 2 pixels at A's 0.3 degrees: no visible change.)
    if (soft && slot.small_soft > 0.f && j.gate[0] == 0.f && j.gate[1] > 0.f) {
        const float floor_units = slot.small_soft / j.gate[1];
        j.gate[0] = -(floor_units < 400.f ? floor_units : 400.f);
    }
    {   // A's fork: what small shadows' softness does, each time it changes (the helper's log)
        static float said = -2.f;
        const float now = soft && slot.small_soft > 0.f ? j.gate[0] : -1.f;
        if (log_ && std::fabs(now - said) > 0.01f) {
            if (slot.small_soft <= 0.f)
                std::fprintf(log_, "look: small shadows' softness off\n");
            else if (!soft)
                std::fprintf(log_, "look: small shadows' softness %.2f units, but no soft edges now (own light %u, size %.2f degrees, view %u)\n",
                             slot.small_soft, unsigned(slot.sun_own), slot.sun_soft, unsigned(j.casters[2]));
            else
                std::fprintf(log_, "look: small shadows' softness %.2f units: bodies and cards count at least %.1f units away (gate %.4f)\n",
                             slot.small_soft, -j.gate[0], j.gate[1]);
            std::fflush(log_);
            said = now;
        }
    }
    // Lens-edge lighting (VR): the sun's, lamps' and contact shading's rays where their filter fills the pixels between,
    // light shafts' walks (look_sun.hlsl's thin()); never in a check view.
    j.edge = slot.edge > 0.f && j.casters[2] == 0 ? slot.edge * slot.edge : 0.f;
    // Contact shading: with our own light, in the picture (no check view of the sun's), where this generation has the
    // filter's pictures (its ray pass writes `shade`, its mean along the rows runs on its own table, the rest in `compose`).
    const bool ao = ao_pso_ && g.ao_heap && slot.sun_own && slot.ao_strength > 0.f && j.casters[2] == 0;
    j.gate[2] = slot.ao_radius < 0.25f ? 0.25f : slot.ao_radius > 4.f ? 4.f : slot.ao_radius;
    j.gate[3] = 160.f;   // on surfaces nearer than this (it fades out over the last third; path tracing's the same: look_bounce.hlsl)
    if (ao != ao_said_ && (ao_said_ = ao, log())) {
        fprintf(log_, "sun: contact shading %s from hand-off %llu\n", ao ? "on" : "off", static_cast<unsigned long long>(slot.n));
        fflush(log_);
    }
    // Light shafts and ground mist: in the picture, where this generation has their small picture (`compose` spreads it
    // into the picture).
    // (halos: with this job's lamps in its block, fill_lamps)
    const bool halos = slot.halos > 0.f && lamp_block_.set[0] && lamp_constant_values_;
    const bool air_wanted = shaft_program && g.shaft_raw && (slot.shaft_strength > 0.f || slot.mist > 0.f || slot.streaks > 0.f || halos) &&
                            j.casters[2] == 0;
    const bool shafts = air_wanted && air;   // (else the caller lays them on: traced_air)
    j.streaks = shafts && slot.streaks > 0.f ? 1.f : 0.f;
    j.halos = shafts && halos ? (slot.halos < 1.f ? slot.halos : 1.f) : 0.f;
    if (air_wanted != shaft_said_ && (shaft_said_ = air_wanted, log())) {
        fprintf(log_, "sun: the air's walk (light shafts %.2f, ground mist %.2f, thickness %.2f) %s from hand-off %llu\n",
                double(slot.shaft_strength), double(slot.mist), double(slot.air_thick), air_wanted ? "on" : "off",
                static_cast<unsigned long long>(slot.n));
        fflush(log_);
    }
    if (soft != soft_logged_ && (soft_logged_ = soft, log())) {
        if (soft)
            fprintf(log_, "sun: soft edges on (the light %.2f degrees wide) from hand-off %llu\n", double(slot.sun_soft),
                    static_cast<unsigned long long>(slot.n));
        else
            fprintf(log_, "sun: soft edges off from hand-off %llu\n", static_cast<unsigned long long>(slot.n));
        fflush(log_);
    }
    SoftJob sj{};
    const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    const UINT tiles_x = ((g.desc.render_width + 15) / 16 + 7) / 8, tiles_y = ((g.desc.render_height + 15) / 16 + 7) / 8;
    std::memcpy(sj.depth_map, j.depth_map, sizeof sj.depth_map);
    std::memcpy(sj.size, j.size, sizeof sj.size);
    sj.soft[1] = 64.f * float(height) / 2160.f;         // the widest half-width: 64 pixels at 2 160 rows
    if (sj.soft[1] < 8.f)
        sj.soft[1] = 8.f;
    sj.pixel[0] = 2.f / (float(width) * j.projection[0]);
    sj.pixel[1] = 2.f / (float(height) * j.projection[1]);
    if (soft) {
        sj.soft[0] = j.gate[1];   // 2 tan(half the size)
        sj.soft[2] = j.jitter[2];
    }
    const UINT64 counted = j.casters[2] == 1 ? kSunCounts : kSunPassCounts;
    // Lamps and torches as our own lights, in the picture only: this slot's lamps into its block.
    const bool lamps = lamp_pso_ && g.sun_lamps && slot.sun_own && slot.lamp_direct > 0 && slot.lamp_count && j.casters[2] == 0;
    if (lamps != lamps_said_ && (lamps_said_ = lamps, log())) {
        fprintf(log_, "sun: lamps and torches as our own lights %s from hand-off %llu (%u near the character)\n", lamps ? "on" : "off",
                static_cast<unsigned long long>(slot.n), slot.lamp_count < max_lamps ? slot.lamp_count : max_lamps);
        fflush(log_);
    }
    bool lamp_soft = false;   // soft lamp shadows: a lamp with a width, where this generation has the filter's pictures
    if (lamps) {   // (this job's lamp block, fill_lamps; the picture's own two flags)
        lamp_soft = lamp_block_soft_ && lamp_soft_job_ && g.lamp_soft_heap;
        lamp_block_.set[2] = (slot.lamp_marked != 0 ? 1u : 0u) | (g.paint ? 2u : 0u);   // (bit 1: the layered own colour, t9)
        lamp_block_.set[3] = lamp_soft;
        std::memcpy(lamp_constant_values_ + r * kLampBlock, &lamp_block_, sizeof lamp_block_);
    } else if (j.halos > 0.f)   // (the walk reads the lamps' places and colours)
        std::memcpy(lamp_constant_values_ + r * kLampBlock, &lamp_block_, sizeof lamp_block_);
    // The filters' constants and `compose`'s steps: the sun's; the lamps' (the penumbra's width comes as the distance,
    // the whole shadow); contact shading's; light shafts'.
    SoftJob lsj = sj, aj = sj;
    lsj.soft[0] = lsj.soft[2] = 1.f;
    aj.soft[0] = (slot.ao_view & 1) ? 1.f : 0.f;
    aj.soft[2] = slot.ao_strength < 1.f ? slot.ao_strength : 1.f;
    aj.soft[3] = j.gate[3];
    ComposeSteps steps{};
    steps.sun = sj, steps.lamp = lsj, steps.ao = aj;
    air_steps(slot, j, sj, steps);
    if (g.desc.before & GenerationHdr) steps.mask[3] |= 2;   // an HDR world: nothing clipped at white
    hdr_dials(g.desc, slot, steps.hdr);
    // Lamps that write the picture themselves (hard lamp shadows, the lamp ball check) follow the sun's last step; else
    // every ray pass runs back to back, each into its own pictures (they read the same depth and surfaces, and fill the
    // card's idle time), and the filters after them.
    const bool split = lamps && (!lamp_soft || lamp_block_.more[0]);
    D3D12_RESOURCE_BARRIER b[6]{};
    ID3D12Resource *res[6] = {g.sun_term.Get(), g.sun_depth.Get(), g.sun_lit.Get(), sun_counts_.Get(), g.sun_surface.Get(), g.sun_lamps.Get()};
    const unsigned pictures = lamps ? 6 : 5;
    const D3D12_RESOURCE_STATES before[6] = {D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON};
    const D3D12_RESOURCE_STATES during[6] = {D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                             D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    for (unsigned i = 0; i < 6; ++i)
        b[i] = transition(res[i], before[i], during[i]);
    D3D12_RESOURCE_BARRIER counts = transition(res[3], D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list->ResourceBarrier(1, &counts);
    // The sun's span from here (VR's right eye: the left eye's final stamped first): with the tiles' clears and every
    // ray pass but split lamps'.
    mark(list, r, eye + EyeSunBegin);
    const D3D12_GPU_VIRTUAL_ADDRESS at = sun_counts_->GetGPUVirtualAddress() + counts_at;
    D3D12_WRITEBUFFERIMMEDIATE_PARAMETER zero[kSunCounts / 4];
    for (UINT i = 0; i < kSunCounts / 4; ++i)
        zero[i] = {at + 4 * i, 0};
    list->WriteBufferImmediate(UINT(counted / 4), zero, nullptr);
    list->ResourceBarrier(pictures, b);
    ID3D12DescriptorHeap *heaps[] = {scene_.heap()};
    const D3D12_GPU_DESCRIPTOR_HANDLE start = scene_.heap()->GetGPUDescriptorHandleForHeapStart();
    // The filters' programs on a table of theirs (look_soft.hlsl); the ray programs on the sun's root with the scene's
    // table `table` (kSunTable, kLampTable, kAoTable: the same but for the `shade` and `tiles` each writes).
    const auto filters = [&](ID3D12DescriptorHeap *own_table, const SoftJob &job) {
        ID3D12DescriptorHeap *own[] = {own_table};
        list->SetDescriptorHeaps(1, own);
        list->SetComputeRootSignature(soft_root_.Get());
        list->SetComputeRoot32BitConstants(0, sizeof job / 4, &job, 0);
        list->SetComputeRootDescriptorTable(1, own_table->GetGPUDescriptorHandleForHeapStart());
    };
    const auto sun_root = [&](uint32_t table) {
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(sun_root_.Get());
        list->SetComputeRoot32BitConstants(0, sizeof j / 4, &j, 0);
        // Each structure in its slot; a slot without its own takes the other's (never traced: `casters` says so). The
        // maps' programs: their description at t0 (look_maps.hpp), in every slot (the rest never read).
        const D3D12_GPU_VIRTUAL_ADDRESS any = tlas ? tlas : bodies ? bodies : job_maps_;
        list->SetComputeRootShaderResourceView(1, maps && table == kSunTable ? job_maps_ : any);
        list->SetComputeRootShaderResourceView(6, bodies ? bodies : any);
        list->SetComputeRootShaderResourceView(7, bodies_.ready() ? bodies_.fades(r) : any);
        list->SetComputeRootDescriptorTable(2, {start.ptr + UINT64(g.sun_views.first + table) * srv_size_});
        list->SetComputeRootUnorderedAccessView(3, at);
        list->SetComputeRootDescriptorTable(4, start);
        list->SetComputeRootDescriptorTable(5, start);
        list->SetComputeRootConstantBufferView(8, lamp_constants_ ? lamp_constants_->GetGPUVirtualAddress() + r * kLampBlock : 0);
    };
    const auto lit_written = [&] {
        D3D12_RESOURCE_BARRIER w{};
        w.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        w.UAV.pResource = g.sun_lit.Get();
        list->ResourceBarrier(1, &w);
    };
    // The picture's last steps (`compose`, on the sun filter's table: it reads every filter's pictures), each step's
    // constants as its own pass once had them; `mask`: where it starts from and which steps run (ComposeSun ...).
    unsigned composed = 0;
    const auto compose = [&](uint32_t mask) {
        steps.mask[0] = mask;
        const UINT64 offset = (UINT64(r) * kComposeSlots + (g.view & 1) * 3 + composed++) * kComposeBlock;
        std::memcpy(compose_constant_values_ + offset, &steps, sizeof steps);
        filters(g.soft_heap.Get(), sj);
        list->SetComputeRootConstantBufferView(2, compose_constants_->GetGPUVirtualAddress() + offset);
        list->SetPipelineState(soft_pso_[4].Get());
        list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    };
    // The ray programs' threads: a pixel each, or with lens-edge lighting a 2 x 2 block each (look_sun.hlsl's edge_block).
    const UINT rays_x = j.edge > 0.f ? ((width + 1) / 2 + 7) / 8 : (width + 7) / 8;
    const UINT rays_y = j.edge > 0.f ? ((height + 1) / 2 + 7) / 8 : (height + 7) / 8;
    const auto lamp_rays = [&] {
        sun_root(kLampTable);
        list->SetPipelineState(lamp_pso_.Get());
        list->Dispatch(rays_x, rays_y, 1);
    };
    // The tiles emptied (the sun's, the lamps'), then written with the hard shadows by the ray passes.
    if (soft) {
        turn(list, g.soft_tiles.Get(), kRead, kWrite);
        turn(list, g.soft_shade.Get(), kRead, kWrite);
        filters(g.soft_heap.Get(), sj);
        list->SetPipelineState(soft_pso_[0].Get());
        list->Dispatch(tiles_x, tiles_y, 1);
    }
    if (lamp_soft) {
        turn(list, g.lamp_tiles.Get(), kRead, kWrite);
        turn(list, g.lamp_shade.Get(), kRead, kWrite);
        turn(list, g.lamp_term.Get(), kRead, kWrite);
        filters(g.lamp_soft_heap.Get(), lsj);
        list->SetPipelineState(soft_pso_[0].Get());
        list->Dispatch(tiles_x, tiles_y, 1);
    }
    D3D12_RESOURCE_BARRIER emptied[2]{};
    UINT cleared = 0;
    for (ID3D12Resource *t : {soft ? g.soft_tiles.Get() : nullptr, lamp_soft ? g.lamp_tiles.Get() : nullptr})
        if (t) {
            emptied[cleared].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            emptied[cleared++].UAV.pResource = t;
        }
    if (cleared)
        list->ResourceBarrier(cleared, emptied);
    if (ao)
        turn(list, g.ao_shade.Get(), kRead, kWrite);
    if (shafts)
        turn(list, g.shaft_raw.Get(), kRead, kWrite);
    // The ray passes, back to back: the sun's (into the picture without soft edges), the lamps' (unless they write the
    // picture), contact shading's one short ray a pixel, light shafts' walks through the air.
    sun_root(kSunTable);
    list->SetPipelineState(sun_program);
    list->Dispatch(rays_x, rays_y, 1);
    if (lamps && !split)
        lamp_rays();
    if (ao) {   // (gate.x, the turned faces' rule's, is the occlusion program's own here: the characters' normals)
        const float turned = j.gate[0];
        j.gate[0] = !(slot.ao_view & 2) && slot.lamp_marked != 0 && g.sun_lamps ? 1.f : 0.f;
        sun_root(kAoTable);
        list->SetPipelineState(ao_pso_.Get());
        list->Dispatch(rays_x, rays_y, 1);
        j.gate[0] = turned;
    }
    if (shafts) {
        sun_root(kSunTable);
        list->SetPipelineState(shaft_program);
        list->Dispatch(((width + 3) / 4 + 7) / 8, ((height + 3) / 4 + 7) / 8, 1);
    }
    // Their pictures to the filters (each transition waits for its writer).
    if (soft) {
        turn(list, g.soft_tiles.Get(), kWrite, kRead);
        turn(list, g.soft_shade.Get(), kWrite, kRead);
    }
    if (lamp_soft && !split) {
        turn(list, g.lamp_tiles.Get(), kWrite, kRead);
        turn(list, g.lamp_shade.Get(), kWrite, kRead);
        turn(list, g.lamp_term.Get(), kWrite, kRead);
    }
    if (ao)
        turn(list, g.ao_shade.Get(), kWrite, kRead);
    if (shafts)
        turn(list, g.shaft_raw.Get(), kWrite, kRead);
    if (!soft)
        lit_written();   // (the sun pass wrote the picture)
    mark(list, r, eye + EyeSunRays);
    if (soft) {
        // The sun's filter: the edge tiles, the shadow softened along the rows (down the columns in `compose`).
        turn(list, g.soft_edges.Get(), kRead, kWrite);
        turn(list, g.soft_crossed.Get(), kRead, kWrite);
        filters(g.soft_heap.Get(), sj);
        list->SetPipelineState(soft_pso_[1].Get());
        list->Dispatch(tiles_x, tiles_y, 1);
        turn(list, g.soft_edges.Get(), kWrite, kRead);
        list->SetPipelineState(soft_pso_[2].Get());
        list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
        turn(list, g.soft_crossed.Get(), kWrite, kRead);
        mark(list, r, eye + EyeSunSoft);
    }
    // Without soft edges the sun pass wrote the picture; with them `compose` writes it from the colour, unless lamps
    // write into it themselves: then the sun's step runs first, before them.
    bool on_lit = !soft;
    if (split) {
        if (soft) {
            compose(ComposeSun);
            on_lit = true;
            lit_written();
        }
        lamp_rays();
        if (lamp_soft) {
            turn(list, g.lamp_tiles.Get(), kWrite, kRead);
            turn(list, g.lamp_shade.Get(), kWrite, kRead);
            turn(list, g.lamp_term.Get(), kWrite, kRead);
        }
        lit_written();
        mark(list, r, eye + EyeLampRays);
    }
    if (lamp_soft) {
        // The lamps' filter: the edge tiles, along the rows (down the columns, adding the light that is left, in `compose`).
        turn(list, g.lamp_edges.Get(), kRead, kWrite);
        turn(list, g.lamp_crossed.Get(), kRead, kWrite);
        filters(g.lamp_soft_heap.Get(), lsj);
        list->SetPipelineState(soft_pso_[1].Get());
        list->Dispatch(tiles_x, tiles_y, 1);
        turn(list, g.lamp_edges.Get(), kWrite, kRead);
        list->SetPipelineState(soft_pso_[2].Get());
        list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
        turn(list, g.lamp_crossed.Get(), kWrite, kRead);
        mark(list, r, eye + EyeLampSoft);
    }
    if (ao) {
        // Contact shading's filter: the mean of the 8 x 8 along the rows (down the columns, darkening its light other than
        // the sun's and the lamps', in `compose`).
        turn(list, g.ao_crossed.Get(), kRead, kWrite);
        filters(g.ao_heap.Get(), aj);
        list->SetPipelineState(soft_pso_[3].Get());
        list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
        turn(list, g.ao_crossed.Get(), kWrite, kRead);
        mark(list, r, eye + EyeAoFilter);
    }
    // The picture's last steps, at once.
    const uint32_t last = (on_lit ? ComposeOnLit : ComposeSun) | (lamp_soft ? ComposeLamps : 0u) | (ao ? ComposeAo : 0u) |
                          (shafts ? ComposeShafts : 0u);
    if (last != ComposeOnLit) {
        compose(last);
        ended(eye + EyeCompose);
    }
    for (unsigned i = 0; i < 6; ++i) {
        b[i].Transition.StateBefore = during[i];
        b[i].Transition.StateAfter = i != 3 ? before[i] : D3D12_RESOURCE_STATE_COPY_SOURCE;
    }
    list->ResourceBarrier(pictures, b);
    stamp(list, r);
    list->CopyBufferRegion(sun_counts_back_.Get(), counts_at, sun_counts_.Get(), counts_at, counted);
    counts.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    counts.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    list->ResourceBarrier(1, &counts);
    return true;
}

// Bounce light's pictures, memory and pipelines. It stands on the sun's scene ring; without it, or on a failure here,
// bounce light is off with its reason in bounce_state and bounce_result, and the rest of the helper is unaffected.
void Helper::open_bounce() {
    HRESULT hr = sun_pso_ ? S_OK : E_NOTIMPL;
    const char *step = "the sun pass it stands on";
    const auto fits = [](ID3D12Resource *t, DXGI_FORMAT format, uint32_t width, uint32_t height) {
        const D3D12_RESOURCE_DESC d = t->GetDesc();
        return d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && d.Format == format && d.Width == width && d.Height == height &&
               d.DepthOrArraySize == 1 && d.MipLevels == 1 && (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    };
    if (SUCCEEDED(hr)) {
        step = "the renderer's two pictures";
        hr = open_shared(L"bouncelight", 0, IID_PPV_ARGS(&bounce_light_));
    }
    if (SUCCEEDED(hr))
        hr = open_shared(L"bouncereach", 0, IID_PPV_ARGS(&bounce_reach_));
    if (SUCCEEDED(hr) && !(fits(bounce_light_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, bounce_light_width, bounce_light_height) &&
                           fits(bounce_reach_.Get(), DXGI_FORMAT_R16G16_FLOAT, bounce_reach_width, bounce_reach_height)))
        hr = E_INVALIDARG;
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    const auto copy_of = [&](ID3D12Resource *shared, ComPtr<ID3D12Resource> &out) {
        D3D12_RESOURCE_DESC d = shared->GetDesc();
        d.Flags = D3D12_RESOURCE_FLAG_NONE;
        d.Alignment = 0;
        return dev_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                             IID_PPV_ARGS(&out));
    };
    ID3D12Device *const dev = dev_.Get();
    const UINT64 meters = UINT64(kBounceMeters) * kBounceRays * 8;
    if (SUCCEEDED(hr)) {
        step = "its memory";
        hr = copy_of(bounce_light_.Get(), bounce_light_was_);
    }
    if (SUCCEEDED(hr))
        hr = copy_of(bounce_reach_.Get(), bounce_reach_was_);
    if (SUCCEEDED(hr))   // (never read before a meter's first measuring writes it)
        hr = make_buffer(dev, meters, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, bounce_spots_);
    if (SUCCEEDED(hr))   // (written with the spots)
        hr = make_buffer(dev, meters, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, bounce_spot_fills_);
    if (SUCCEEDED(hr))
        hr = make_buffer(dev, kRing * kBounceBlock, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, bounce_constants_);
    if (SUCCEEDED(hr))
        hr = bounce_constants_->Map(0, nullptr, reinterpret_cast<void **>(&bounce_constant_values_));
    if (SUCCEEDED(hr))
        hr = make_buffer(dev, kRing * kLampBlock, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, bounce_lamp_constants_);
    if (SUCCEEDED(hr))
        hr = bounce_lamp_constants_->Map(0, nullptr, reinterpret_cast<void **>(&bounce_lamp_constant_values_));
    if (SUCCEEDED(hr)) {
        step = "its pipelines";
        // The scene's heap: our four views (t1, t2: our copies; u0, u1: the shared pictures); from the heap's start the
        // shapes' buffers (space 1) and the alpha-tested shapes' textures (space 2); for the views, the generation's own
        // block as the sun pass has it (space 3: colour, depth, the sun term, our depth; its picture).
        D3D12_DESCRIPTOR_RANGE ranges[13]{};
        ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 1, 0, 0};
        ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 0, 0, 2};
        ranges[2] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 1, 0};
        ranges[3] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 2, 0};
        ranges[4] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 4, 0, 3, 0};
        ranges[5] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 3, 4};
        ranges[6] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 5, 3, 5};   // (the true picture: our scenery's surface, t5)
        ranges[7] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 8, 3, 8};   // (... and the lamp surface, t8)
        ranges[8] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 7, 1, 3, kTraceTable};       // (path tracing's six pictures, u1 to u6; u7 our grain remover's mirror light, or none)
        ranges[9] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 9, 3, kTraceTable + 7};   // (the picture before effects, t9)
        ranges[10] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 10, 3, kTraceTable + 8};  // (each pixel's own colour as layered, t10)
        ranges[11] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 11, 3, kTraceTable + 9};  // (the game's sky round the eye, t11)
        ranges[12] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 12, 3, kTraceTable + 10}; // (the sun pass's hard shadow, t12)
        D3D12_ROOT_PARAMETER params[14]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;   // b0: the job
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;   // t0: the scene
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable = {2, ranges};
        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;   // u2: what the rays met
        params[3].Descriptor.ShaderRegister = 2;
        params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;   // t3: the shapes' parts
        params[4].Descriptor.ShaderRegister = 3;
        params[5].ParameterType = params[6].ParameterType = params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[5].DescriptorTable = {1, ranges + 2};
        params[6].DescriptorTable = {1, ranges + 3};
        params[7].DescriptorTable = {9, ranges + 4};
        params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;   // b1: the lamps (look_lamps.hlsli)
        params[8].Descriptor.ShaderRegister = 1;
        params[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;   // u3: the game's light on what the rays met
        params[9].Descriptor.ShaderRegister = 3;
        params[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;  // t4: each instance's game light (LookScene::fills)
        params[10].Descriptor.ShaderRegister = 4;
        // The true picture's: its sum (u0, space 4), this job's bodies and their fades (t0, t1, space 4).
        params[11].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        params[12].ParameterType = params[13].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[11].Descriptor = {0, 4};
        params[12].Descriptor = {0, 4};
        params[13].Descriptor = {1, 4};
        D3D12_STATIC_SAMPLER_DESC samplers[2]{};   // s0: linear and wrapped, every level; s1: linear and clamped
        for (unsigned i = 0; i < 2; ++i) {
            samplers[i].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
            samplers[i].AddressU = samplers[i].AddressV = samplers[i].AddressW = i ? D3D12_TEXTURE_ADDRESS_MODE_CLAMP : D3D12_TEXTURE_ADDRESS_MODE_WRAP;
            samplers[i].MaxLOD = D3D12_FLOAT32_MAX;
            samplers[i].ShaderRegister = i;
        }
        D3D12_ROOT_SIGNATURE_DESC rd{};
        rd.NumParameters = 14;
        rd.pParameters = params;
        rd.NumStaticSamplers = 2;
        rd.pStaticSamplers = samplers;
        ComPtr<ID3DBlob> errors;
        hr = make_root(dev_.Get(), rd, bounce_root_, &errors);
        if (FAILED(hr) && errors && log())
            fprintf(log_, "bounce: root signature: %.*s\n", int(errors->GetBufferSize()), static_cast<const char *>(errors->GetBufferPointer()));
    }
    if (SUCCEEDED(hr))
        hr = make_pipeline(dev, bounce_root_.Get(), {kLookBounce_meters, sizeof kLookBounce_meters}, bounce_pso_);
    if (SUCCEEDED(hr))
        hr = make_pipeline(dev, bounce_root_.Get(), {kLookBounce_wipe, sizeof kLookBounce_wipe}, bounce_wipe_pso_);
    // (the check views, the true picture and path tracing, on this root: open_views and open_traced, at their first use)
    if (SUCCEEDED(hr)) {
        step = "its views";
        bounce_views_ = scene_.take_views(4);
        if (bounce_views_.first == UINT32_MAX)
            hr = E_OUTOFMEMORY;
    }
    if (SUCCEEDED(hr)) {
        D3D12_CPU_DESCRIPTOR_HANDLE at = scene_.heap()->GetCPUDescriptorHandleForHeapStart();
        at.ptr += SIZE_T(bounce_views_.first) * srv_size_;
        ID3D12Resource *pictures[4] = {bounce_light_was_.Get(), bounce_reach_was_.Get(), bounce_light_.Get(), bounce_reach_.Get()};
        for (unsigned i = 0; i < 4; ++i, at.ptr += srv_size_) {
            const DXGI_FORMAT format = i & 1 ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
            if (i < 2) {
                const D3D12_SHADER_RESOURCE_VIEW_DESC sv = plain_view(format);
                dev_->CreateShaderResourceView(pictures[i], &sv, at);
            } else {
                D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
                uv.Format = format;
                uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                dev_->CreateUnorderedAccessView(pictures[i], nullptr, &uv, at);
            }
        }
    }
    InterlockedExchange(&c_->bounce_result, LONG(hr));
    InterlockedExchange(&c_->bounce_state, SUCCEEDED(hr) ? PartReady : PartFailed);
    if (log()) {
        if (SUCCEEDED(hr))
            fprintf(log_, "bounce: ready: %u light meters, %u rays each\n", kBounceMeters, kBounceRays);
        else
            fprintf(log_, "bounce: unavailable: %s (0x%08X)\n", step, unsigned(hr));
        fflush(log_);
    }
    if (FAILED(hr)) {
        bounce_pso_.Reset();
        bounce_wipe_pso_.Reset();
        bounce_view_pso_.Reset();
        truth_pso_.Reset();
        traced_pso_.Reset();
        bounce_constant_values_ = nullptr;
        bounce_lamp_constant_values_ = nullptr;
        bounce_light_.Reset(), bounce_reach_.Reset(), bounce_light_was_.Reset(), bounce_reach_was_.Reset();
        bounce_spots_.Reset(), bounce_spot_fills_.Reset(), bounce_constants_.Reset(), bounce_lamp_constants_.Reset();
    }
}

// The parts a generation (or the start) asks for, each opened once, in the order they stand on each other: the sun,
// bounce light on its rays, then the check views and path tracing on bounce light's root. A part asked for before the one
// it stands on is open waits for a later ask.
void Helper::open_parts(bool sun, bool bounce, bool traced, bool views) {
    if (sun && !sun_tried_) {
        sun_tried_ = true;
        start_line("the sun's pass");
        open_sun();      // without it the helper works on, with the sun reported unavailable
    }
    if (bounce && !bounce_tried_ && sun_tried_) {
        bounce_tried_ = true;
        start_line("bounce light");
        open_bounce();   // the same
    }
    if (views && !views_tried_ && bounce_pso_) {
        start_line("bounce light's check views");
        open_views();
    }
    if (traced && !traced_tried_ && bounce_pso_) {
        start_line("path tracing");
        open_traced();
    }
}

// Bounce light's check views and the true picture (debugging views, on its root), for the first generation that asks for
// them (Generation::before's bit 3). They read the sun pass's picture where they write it: only where the card reads such a
// picture through an unordered-access view (without it, no check views; the rest works).
void Helper::open_views() {
    views_tried_ = true;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT f{DXGI_FORMAT_R8G8B8A8_UNORM};
    if (SUCCEEDED(dev_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &f, sizeof f)) && (f.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) &&
        FAILED(make_pipeline(dev_.Get(), bounce_root_.Get(), {kLookBounce_view, sizeof kLookBounce_view}, bounce_view_pso_)))
        bounce_view_pso_.Reset();
    if (bounce_view_pso_ && FAILED(make_pipeline(dev_.Get(), bounce_root_.Get(), {kLookBounce_truth, sizeof kLookBounce_truth}, truth_pso_)))
        truth_pso_.Reset();
    if (log())
        fprintf(log_, "bounce: check views %s%s\n", bounce_view_pso_ ? "made" : "unavailable on this card", bounce_view_pso_ && !truth_pso_ ? " (not the true picture)" : ""),
            fflush(log_);
}

// Path tracing's program (on bounce light's root) and its own grain remover for FSR: made for the first generation that
// asks for path tracing (Generation::before's bit 1), or at the start (XI12_LIGHT_EARLY).
void Helper::open_traced() {
    traced_tried_ = true;
    if (!bounce_root_ ||
        FAILED(make_pipeline(dev_.Get(), bounce_root_.Get(), {kLookBounce_traced, sizeof kLookBounce_traced}, traced_pso_)))   // (it writes pictures of its own)
        traced_pso_.Reset();
    // Path tracing's own grain remover: its constants (12 values) and one table (t0 to t8, u0 to u14). Its pictures
    // are read back while written (a typed load of half floats), which every card with ray tracing does; a card that
    // says otherwise has no path tracing with FSR.
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    HRESULT clean = dev_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof options);
    if (SUCCEEDED(clean) && !options.TypedUAVLoadAdditionalFormats)
        clean = E_NOTIMPL;
    const D3D12_DESCRIPTOR_RANGE clean_table[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 9, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 15, 0, 0, 9}};
    D3D12_ROOT_PARAMETER clean_params[2]{};
    clean_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    clean_params[0].Constants.Num32BitValues = 12;
    clean_params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    clean_params[1].DescriptorTable = {2, clean_table};
    D3D12_ROOT_SIGNATURE_DESC clean_rd{};
    clean_rd.NumParameters = 2;
    clean_rd.pParameters = clean_params;
    if (SUCCEEDED(clean))
        clean = make_root(dev_.Get(), clean_rd, clean_root_);
    const D3D12_SHADER_BYTECODE clean_code[6] = {{kLookClean_gather, sizeof kLookClean_gather}, {kLookClean_spread, sizeof kLookClean_spread},
                                                 {kLookClean_smooth, sizeof kLookClean_smooth}, {kLookClean_finish, sizeof kLookClean_finish},
                                                 {kLookClean_prepare, sizeof kLookClean_prepare}, {kLookClean_add, sizeof kLookClean_add}};
    for (unsigned i = 0; i < 6 && SUCCEEDED(clean); ++i)
        clean = make_pipeline(dev_.Get(), clean_root_.Get(), clean_code[i], clean_pso_[i]);
    if (FAILED(clean)) {
        for (auto &p : clean_pso_)
            p.Reset();
        if (log())
            fprintf(log_, "traced: our own grain remover unavailable (0x%08X); no path tracing with FSR\n", unsigned(clean)), fflush(log_);
    }
    if (log())
        fprintf(log_, traced_pso_ ? "traced: its program made\n" : "traced: its program could not be made; no path tracing\n"), fflush(log_);
}

// NVIDIA's frame generation with an HDR world (between_pq): its HDR10 copy's program, made for the first generation that
// asks for it.
void Helper::open_pq() {
    pq_tried_ = true;
    // An HDR world's result in HDR10's form for NVIDIA's frame generation: one constant (b0) and one table (t0, u0).
    const D3D12_DESCRIPTOR_RANGE pq_table[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 1}};
    D3D12_ROOT_PARAMETER pq_params[2]{};
    pq_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    pq_params[0].Constants.Num32BitValues = 1;
    pq_params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    pq_params[1].DescriptorTable = {2, pq_table};
    D3D12_ROOT_SIGNATURE_DESC pq_rd{};
    pq_rd.NumParameters = 2;
    pq_rd.pParameters = pq_params;
    HRESULT pq = make_root(dev_.Get(), pq_rd, pq_root_);
    if (SUCCEEDED(pq))
        pq = make_pipeline(dev_.Get(), pq_root_.Get(), {kLookPq, sizeof kLookPq}, pq_pso_);
    if (FAILED(pq)) {
        pq_root_.Reset(), pq_pso_.Reset();
        if (log())
            fprintf(log_, "fg: the HDR10 copy unavailable (0x%08X); no NVIDIA frame generation with HDR\n", unsigned(pq)), fflush(log_);
    }
}

// Bounce light's job, before the sun pass: the meters whose turn it is are measured where they need it and re-lit, and
// our copies of the two pictures are brought up to date. In a zone whose scenery has not arrived the pictures are emptied
// once instead. True: the meters are lit (the check views can read them; ring slot `r`'s constants are written).
// This job's lamps and torches into lamp_block_ (look_lamps.hlsli's lamp_job), and the grid of world columns over their
// reach: square columns as narrow as the room for the columns' lists allows (64 x 64 at most), over the box of every
// lamp's reach. A lamp whose reach covers a quarter of the columns or more is a wide one, looked at everywhere (kLampWide
// at most; beyond that it is listed in its columns). Returns how many lamps.
uint32_t Helper::fill_lamps(const Slot &slot) {
    LampBlock &b = lamp_block_;
    std::memset(&b, 0, offsetof(LampBlock, cells));
    lamp_block_soft_ = false;
    if (!slot.lamp_count || !(slot.lamp_direct > 0 || slot.lamp_gain > 0))
        return 0;
    const uint32_t count = slot.lamp_count < max_lamps ? slot.lamp_count : max_lamps;
    for (uint32_t i = 0; i < count; ++i) {
        const Lamp &l = slot.lamp[i];
        if (!(l.reach > 0) || !std::isfinite(l.at[0] + l.at[1] + l.at[2] + l.reach + l.colour[0] + l.colour[1] + l.colour[2]))
            continue;
        const uint32_t n = b.set[0]++;
        for (int k = 0; k < 3; ++k) {
            b.at[n][k] = l.at[k];
            b.colour[n][k] = l.colour[k] > 0 ? l.colour[k] : 0.f;
        }
        b.at[n][3] = l.reach;
        b.colour[n][3] = l.size > 0 && l.size <= 4.f ? l.size : 0.f;
        lamp_block_soft_ = lamp_block_soft_ || b.colour[n][3] > 0;
        b.kinds[n / 16] |= ((slot.lamp_kinds[i / 16] >> (2 * (i % 16))) & 3) << (2 * (n % 16));
        b.own[n / 4] |= (slot.lamp_own[i] < max_bodies ? bodies_.geometry_of(slot.lamp_own[i]) : 255u) << (8 * (n % 4));
        b.peak[n / 4] |= uint32_t(slot.lamp_peak[i]) << (8 * (n % 4));
    }
    const uint32_t n = b.set[0];
    const float direct = slot.lamp_direct > 0 ? (slot.lamp_direct < 3.f ? slot.lamp_direct : 3.f) : 0.f;
    const float meters = slot.lamp_gain > 0 ? (slot.lamp_gain < 3.f ? slot.lamp_gain : 3.f) : 0.f;
    std::memcpy(&b.set[1], &direct, sizeof direct);
    std::memcpy(&b.more[1], &meters, sizeof meters);
    b.more[0] = slot.lamp_show != 0;
    b.more[3] = slot.lamp_body;   // (the lamp body's reach, a float's bits; 0: none)
    if (!n)
        return 0;
    float x0 = 1e30f, z0 = 1e30f, x1 = -1e30f, z1 = -1e30f;
    for (uint32_t i = 0; i < n; ++i) {
        x0 = (std::min)(x0, b.at[i][0] - b.at[i][3]), x1 = (std::max)(x1, b.at[i][0] + b.at[i][3]);
        z0 = (std::min)(z0, b.at[i][2] - b.at[i][3]), z1 = (std::max)(z1, b.at[i][2] + b.at[i][3]);
    }
    // A lamp's columns: those its reach's square covers (a pixel's column holds every lamp whose reach can touch it).
    float width = (std::max)((std::max)(x1 - x0, z1 - z0) / (kLampColumnsMost - 0.5f), 2.f);
    uint32_t nx = 1, nz = 1, entries = 0;
    bool wide[max_lamps]{};
    const auto span = [&](uint32_t i, uint32_t &cx0, uint32_t &cx1, uint32_t &cz0, uint32_t &cz1) {
        const auto column = [&](float v, float from, uint32_t most) {
            const float c = std::floor((v - from) / width);
            return c <= 0.f ? 0u : c >= float(most - 1) ? most - 1 : uint32_t(c);
        };
        cx0 = column(b.at[i][0] - b.at[i][3], x0, nx), cx1 = column(b.at[i][0] + b.at[i][3], x0, nx);
        cz0 = column(b.at[i][2] - b.at[i][3], z0, nz), cz1 = column(b.at[i][2] + b.at[i][3], z0, nz);
    };
    for (unsigned tries = 0; tries < 64; ++tries, width *= 1.25f) {
        nx = (std::min)(kLampColumnsMost, uint32_t((x1 - x0) / width) + 1);
        nz = (std::min)(kLampColumnsMost, uint32_t((z1 - z0) / width) + 1);
        entries = 0;
        b.more[2] = 0;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t cx0, cx1, cz0, cz1;
            span(i, cx0, cx1, cz0, cz1);
            const uint32_t cells = (cx1 - cx0 + 1) * (cz1 - cz0 + 1);
            wide[i] = nx * nz >= 16 && cells * 4 >= nx * nz && b.more[2] < kLampWide;
            if (wide[i])
                b.wide[b.more[2]++] = i;
            else
                entries += cells;
        }
        if (entries <= kLampIndex)
            break;
    }
    uint32_t most = 0;
    if (entries <= kLampIndex) {
        uint32_t counts[kLampCells]{}, first[kLampCells];
        for (uint32_t i = 0; i < n; ++i)
            if (!wide[i]) {
                uint32_t cx0, cx1, cz0, cz1;
                span(i, cx0, cx1, cz0, cz1);
                for (uint32_t z = cz0; z <= cz1; ++z)
                    for (uint32_t x = cx0; x <= cx1; ++x)
                        ++counts[z * nx + x];
            }
        for (uint32_t c = 0, at = 0; c < nx * nz; ++c) {
            first[c] = at;
            b.cells[c] = at << 10 | counts[c];
            at += counts[c];
            most = (std::max)(most, counts[c]);
        }
        for (uint32_t i = 0; i < n; ++i)
            if (!wide[i]) {
                uint32_t cx0, cx1, cz0, cz1;
                span(i, cx0, cx1, cz0, cz1);
                for (uint32_t z = cz0; z <= cz1; ++z)
                    for (uint32_t x = cx0; x <= cx1; ++x)
                        b.index[first[z * nx + x]++] = uint16_t(i);
            }
        b.columns[0] = nx, b.columns[1] = nz;
        b.grid[0] = x0, b.grid[1] = z0, b.grid[2] = 1.f / width, b.grid[3] = width;
    }   // (else, which the room makes impossible: no columns, only the wide lamps)
    ++lamp_fills_;
    // One line when the lamps' count moves by an eighth or more, at most one such line every 600 jobs (a camera moving
    // among lamps changes it nearly every job: a long session wrote 200 000 lines), or every 1 800 jobs.
    const uint32_t was = lamp_logged_;
    const bool moved = was == UINT32_MAX || ((n * 8 >= was * 9 || n * 9 <= was * 8) && lamp_fills_ >= lamp_logged_fill_ + 600);
    if ((moved || lamp_fills_ % 1800 == 0) && log()) {
        lamp_logged_ = n;
        lamp_logged_fill_ = lamp_fills_;
        fprintf(log_, "lamps: %u lamps and torches into %u x %u columns %.1f units wide (%u entries, %u wide lamps, at most %u in a "
                "column%s)\n", n, b.columns[0], b.columns[1], width, entries, b.more[2], most,
                entries > kLampIndex ? "; MORE THAN FIT: only the wide lamps are lit" : "");
        fflush(log_);
    }
    return n;
}
bool Helper::bounce_pass(ID3D12GraphicsCommandList2 *list, const Slot &slot, unsigned r) {
    if (!bounce_pso_)
        return false;
    float mip_bias = 0;
    const D3D12_GPU_VIRTUAL_ADDRESS tlas = scene_.tlas(slot.scene_frame, mip_bias);
    const float spacing = slot.bounce_spacing;
    BounceJob j{};
    const float lx = -slot.sun_light[0], ly = -slot.sun_light[1], lz = -slot.sun_light[2];   // toward the light
    const float len = sqrtf(lx * lx + ly * ly + lz * lz);
    const char *why = !(spacing >= 0.25f && spacing <= 16.f) ? "a spacing outside 0.25 to 16 units" : !tlas ? "no scenery yet: emptied" :
                      "lit";
    if (strcmp(why, bounce_why_) && (bounce_why_ = why, log())) {
        fprintf(log_, "bounce: %s (hand-off %llu, %u casters, spacing %.2f; the light toward (%.3f %.3f %.3f) of colour (%.3f %.3f %.3f), "
                "the sky's (%.3f %.3f %.3f); the grids' first cells (%d %d %d) (%d %d %d) (%d %d %d))\n", why,
                static_cast<unsigned long long>(slot.n), scene_.instances(), double(spacing), double(lx), double(ly), double(lz),
                double(slot.bounce_sun[0]), double(slot.bounce_sun[1]), double(slot.bounce_sun[2]), double(slot.bounce_sky[0]),
                double(slot.bounce_sky[1]), double(slot.bounce_sky[2]), slot.bounce_first[0][0], slot.bounce_first[0][1],
                slot.bounce_first[0][2], slot.bounce_first[1][0], slot.bounce_first[1][1], slot.bounce_first[1][2],
                slot.bounce_first[2][0], slot.bounce_first[2][1], slot.bounce_first[2][2]);
        fflush(log_);
    }
    if (!(spacing >= 0.25f && spacing <= 16.f))
        return false;
    if (scene_.epoch() != bounce_epoch_ || spacing != bounce_spacing_) {   // a new zone, or another spacing: nothing kept holds
        bounce_epoch_ = scene_.epoch();
        bounce_spacing_ = spacing;
        bounce_lit_ = bounce_wiped_ = false;
        bounce_arrived_ = 0;
        InterlockedExchange(&c_->bounce_ready, 0);   // the renderer stops reading the meters until they are all lit again
    }
    if (!tlas && bounce_wiped_)
        return false;   // already empty
    float grid_spacing = spacing;
    for (unsigned g = 0; g < bounce_grids; ++g, grid_spacing *= float(bounce_step)) {
        for (unsigned k = 0; k < 3; ++k)
            j.grid[g][k] = float(slot.bounce_first[g][k]);
        j.grid[g][3] = grid_spacing;
    }
    std::memcpy(j.middle, slot.bounce_middle, sizeof j.middle);
    const bool lit = len > 1e-6f && (slot.bounce_sun[0] > 0 || slot.bounce_sun[1] > 0 || slot.bounce_sun[2] > 0);
    if (lit)
        j.sun[0] = lx / len, j.sun[1] = ly / len, j.sun[2] = lz / len, j.sun[3] = 1;
    const auto unit = [](float v) { return v > 0.f ? (v < 1.f ? v : 1.f) : 0.f; };
    for (unsigned k = 0; k < 3; ++k) {
        j.sun_colour[k] = slot.bounce_sun[k] > 0 ? slot.bounce_sun[k] : 0.f;
        j.sky[k] = slot.bounce_sky[k] > 0 ? slot.bounce_sky[k] : 0.f;
    }
    j.sun_colour[3] = unit(slot.bounce_back);
    j.sky[3] = unit(slot.bounce_colour);
    j.tune[0] = 0.5f;   // (a meter moves half way toward its new light each time it is re-lit)
    j.tune[1] = slot.bounce_fill > 0.f ? (slot.bounce_fill < 3.f ? slot.bounce_fill : 3.f) : 0.f;   // the game's light made ours
    j.tune[2] = slot.bounce_fill_edge > 0.005f ? (slot.bounce_fill_edge < 1.f ? slot.bounce_fill_edge : 1.f) : 0.005f;
    j.cave[0] = unit(slot.cave);   // (a cave's light: every spot closed in by that share)
    j.cave[1] = j.cave[2] = 1.f;   // (an HDR world's dials: path tracing's job sets them)
    // Lamps and torches: this job's lamp block (fill_lamps), at the meters' own dial (0: none).
    std::memcpy(bounce_lamp_constant_values_ + r * kLampBlock, &lamp_block_, sizeof lamp_block_);
    // The camera, for the check views (as the sun pass's).
    const float *p = slot.projection;
    if (invert4(slot.view, j.inverse_view) && p[14] != 0) {
        slot_camera(slot, j);
        j.size[0] = float(slot.render_width), j.size[1] = float(slot.render_height);
        j.size[2] = 1.f / float(slot.render_width ? slot.render_width : 1), j.size[3] = 1.f / float(slot.render_height ? slot.render_height : 1);
        j.view[0] = slot.bounce_view;
    }
    // This job's z layers: on arriving, a sixteenth of every grid's (every meter new) until all are lit; then one turn's.
    const bool arriving = !bounce_lit_;
    const uint32_t turn = bounce_turn_ % kBounceTurns;
    const uint32_t first_layer = arriving ? bounce_arrived_ : turn, step = arriving ? bounce_arrivals : kBounceTurns;
    if (scene_.instances() != bounce_casters_) {   // the scenery changed: each turn's meters measure once more, over sixteen jobs
        bounce_casters_ = scene_.instances();
        bounce_settle_ = kBounceSettle;
    }
    if (tlas) {
        j.rows[0] = first_layer;
        j.rows[1] = step;
        j.rows[2] = bounce_turn_ / kBounceTurns;
        j.rows[3] = arriving ? 1u : bounce_settle_ ? 8u | (((kBounceSettle - bounce_settle_) / kBounceTurns) << 4) : 0u;
        for (unsigned g = 0; g < bounce_grids; ++g)
            for (unsigned k = 0; k < 3; ++k)
                j.before[g][k] = arriving ? slot.bounce_first[g][k] : bounce_first_[turn][g][k];
    }
    // How much of the shade in our scenery's painted colours is taken out (the picture's dial), for the meters' rays too;
    // the least light (minimum brightness) for the true picture and path tracing, bounced light at its full strength
    // (path tracing sets its own dial).
    j.tune[3] = slot.paint_out > 0.f ? (slot.paint_out < 1.f ? slot.paint_out : 1.f) : 0.f;
    j.truth[0] = slot.fog_colour;   // the sky's haze without a dome (truth_sky: the meters' rays and path tracing's)
    j.truth[3] = (slot.traced_flags & 0xFFFF0000u) | (slot.traced_flags & TracedSurfaces ? 128u : 0u);   // (closed-in places' edge; bit 7: shine by the surface)
    // The game's own sky by height (the dome's rings): each ring's colour over the dome's mean colour as a level floor
    // takes it (weighed by the cosine), so the sky's light by direction leaves a level floor's light exactly as one
    // colour gave it; bits 2 to 6: how many rings (under 2: none).
    if (const uint32_t rings = slot.sky_rings <= 16 ? slot.sky_rings : 0; rings >= 2) {
        float at[16], colour[16][3];
        bool rising = true;
        for (uint32_t i = 0; i < rings; ++i) {
            const float h = slot.sky_height[i];
            at[i] = asinf(h > 0.f ? (h < 1.f ? h : 1.f) : 0.f) * (2.f / 3.14159265f);
            rising = rising && std::isfinite(h) && (!i || at[i] > at[i - 1]);
            for (int k = 0; k < 3; ++k)
                colour[i][k] = float((slot.sky_colour[i] >> (16 - 8 * k)) & 255) / 255.f;
        }
        const auto ring_colour = [&](float e, int k) {
            if (e <= at[0]) return colour[0][k];
            for (uint32_t i = 1; i < rings; ++i)
                if (e <= at[i]) return colour[i - 1][k] + (colour[i][k] - colour[i - 1][k]) * (e - at[i - 1]) / (at[i] - at[i - 1]);
            return colour[rings - 1][k];
        };
        float mean[3]{};
        constexpr int kBands = 64;
        for (int b = 0; b < kBands; ++b) {   // (2 x the integral of colour x sin x cos over the elevation: 1 for one colour of 1)
            const float e = (b + 0.5f) / kBands, angle = e * (0.5f * 3.14159265f);
            const float weight = 2.f * sinf(angle) * cosf(angle) * (0.5f * 3.14159265f / kBands);
            for (int k = 0; k < 3; ++k)
                mean[k] += weight * ring_colour(e, k);
        }
        if (rising) {
            for (uint32_t i = 0; i < rings; ++i) {
                for (int k = 0; k < 3; ++k)
                    j.sky_ring[i][k] = mean[k] > 0.004f ? colour[i][k] / mean[k] : 1.f;
                j.sky_ring[i][3] = at[i];
            }
            j.truth[3] |= rings << 2;
        }
        static uint32_t said = UINT32_MAX;   // one line at each change of how many
        if (const uint32_t now = rising ? rings : 0; now != said && (said = now, log())) {
            fprintf(log_, "sky: the game's dome: %u rings from hand-off %llu (the horizon %06x, overhead %06x; a level floor's mean %.3f %.3f %.3f)\n",
                    now, static_cast<unsigned long long>(slot.n), slot.sky_colour[0], slot.sky_colour[rings - 1], double(mean[0]), double(mean[1]),
                    double(mean[2]));
            fflush(log_);
        }
    }
    for (unsigned k = 0; k < 3; ++k)
        j.least[k] = slot.traced_least[k] > 0.f ? (slot.traced_least[k] < 8.f ? slot.traced_least[k] : 8.f) : 0.f;
    j.least[3] = 1.f;
    j.traced[0] = 1;
    // (contact shading's own dials shape the corners of the light from all round, in the true picture too)
    j.traced_dials[0] = slot.ao_strength > 0.f ? (slot.ao_strength < 1.f ? slot.ao_strength : 1.f) : 0.f;
    j.traced_dials[1] = slot.ao_radius >= 0.25f && slot.ao_radius <= 4.f ? slot.ao_radius : 1.5f;
    memcpy(&j.traced_more[1], slot.traced_fog, sizeof slot.traced_fog);   // (each area's fog colour, as bits)
    {   // surface shine and its roughness (path tracing's dials; the true picture shows them too)
        const float shine = slot.traced_set[TracedShine], rough = slot.traced_set[TracedRough];
        j.traced_dials[2] = shine > 0.f ? (shine < 1.f ? shine : 1.f) : 0.f;
        j.traced_dials[3] = rough >= 0.05f && rough <= 1.f ? rough : 0.35f;
    }
    if (slot.water > 0.f && (slot.water_count || (slot.traced_flags & TracedWaterDepth))) {   // water's mirror: on the pieces, on our own water
        const uint32_t count = slot.water_count < 16 ? slot.water_count : 16;
        std::memcpy(j.water_box, slot.water_box, sizeof j.water_box);
        std::memcpy(j.water_height, slot.water_height, sizeof j.water_height);
        j.water_set[0] = float(count), j.water_set[1] = slot.water < 1.f ? slot.water : 1.f;
    }
    {   // (the true picture: no check view, characters as every surface)
        const float one = 1.f;
        std::memcpy(&j.traced[2], &one, sizeof one);
    }
    std::memcpy(bounce_constant_values_ + r * kBounceBlock, &j, sizeof j);
    D3D12_RESOURCE_BARRIER b[4]{};
    ID3D12Resource *res[4] = {bounce_light_.Get(), bounce_reach_.Get(), bounce_light_was_.Get(), bounce_reach_was_.Get()};
    for (unsigned i = 0; i < 4; ++i)
        b[i] = i < 2 ? transition(res[i], D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                     : transition(res[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    list->ResourceBarrier(2, b);
    mark(list, r, TimeMetersBegin);
    bounce_bind(list, slot, tlas, r * kBounceBlock, r, nullptr);
    if (tlas) {
        list->SetPipelineState(bounce_pso_.Get());
        list->SetComputeRootUnorderedAccessView(3, bounce_spots_->GetGPUVirtualAddress());
        list->Dispatch(bounce_count[0][0] * bounce_count[0][1], kBounceLayers / step, bounce_grids);
        std::memcpy(bounce_first_[first_layer % kBounceTurns], slot.bounce_first, sizeof bounce_first_[0]);
        if (arriving) {
            if (++bounce_arrived_ == bounce_arrivals) {   // every meter lit: the renderer may read them from this hand-off on
                bounce_lit_ = true;
                InterlockedExchange(&c_->bounce_ready, LONG(uint32_t(slot.n) ? uint32_t(slot.n) : 1u));
            }
        } else {
            ++bounce_turn_;
            if (bounce_settle_)
                --bounce_settle_;
        }
        bounce_wiped_ = false;
    } else {
        list->SetPipelineState(bounce_wipe_pso_.Get());
        list->Dispatch((bounce_reach_width + 7) / 8, (bounce_reach_height + 7) / 8, 1);
        bounce_wiped_ = true;
        bounce_lit_ = false;
        bounce_arrived_ = 0;
        InterlockedExchange(&c_->bounce_ready, 0);
    }
    // Our copies follow: the whole pictures (emptied), or this job's layers' rows of squares.
    b[0].Transition.StateBefore = b[1].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    b[0].Transition.StateAfter = b[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    list->ResourceBarrier(4, b);
    mark(list, r, TimeMetersEnd);
    if (!tlas) {
        list->CopyResource(bounce_light_was_.Get(), bounce_light_.Get());
        list->CopyResource(bounce_reach_was_.Get(), bounce_reach_.Get());
    } else
        for (unsigned picture = 0; picture < 2; ++picture) {
            const UINT tile = picture ? bounce_reach_tile : bounce_light_tile, width = picture ? bounce_reach_width : bounce_light_width;
            D3D12_TEXTURE_COPY_LOCATION to{}, from{};
            to.pResource = res[2 + picture];
            from.pResource = res[picture];
            to.Type = from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            for (unsigned g = 0; g < bounce_grids; ++g)
                for (unsigned z = first_layer; z < bounce_count[g][2]; z += step) {
                    const UINT y = (bounce_row_base[g] + z * bounce_rows_per_z(g)) * tile;
                    const D3D12_BOX box{0, y, 0, width, y + bounce_rows_per_z(g) * tile, 1};
                    list->CopyTextureRegion(&to, 0, y, 0, &from, &box);
                }
        }
    for (unsigned i = 0; i < 4; ++i) {
        b[i].Transition.StateBefore = i < 2 ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COPY_DEST;
        b[i].Transition.StateAfter = i < 2 ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }
    list->ResourceBarrier(4, b);
    mark(list, r, TimeRowsEnd);
    return tlas != 0;
}

// Bounce light's root and what every program on it reads: the job's constants at `at`, its lamps, the meters' views; with
// the scenery's structure, its parts, tables and fills too; with a generation `g`, the sun pass's views.
void Helper::bounce_bind(ID3D12GraphicsCommandList2 *list, const Slot &slot, D3D12_GPU_VIRTUAL_ADDRESS tlas, UINT64 at, unsigned r, const Opened *g) {
    ID3D12DescriptorHeap *heaps[] = {scene_.heap()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(bounce_root_.Get());
    const D3D12_GPU_DESCRIPTOR_HANDLE start = scene_.heap()->GetGPUDescriptorHandleForHeapStart();
    list->SetComputeRootConstantBufferView(0, bounce_constants_->GetGPUVirtualAddress() + at);
    list->SetComputeRootConstantBufferView(8, bounce_lamp_constants_->GetGPUVirtualAddress() + r * kLampBlock);
    list->SetComputeRootDescriptorTable(2, {start.ptr + UINT64(bounce_views_.first) * srv_size_});
    if (!tlas)
        return;
    list->SetComputeRootShaderResourceView(1, tlas);
    list->SetComputeRootShaderResourceView(4, scene_.parts());
    list->SetComputeRootDescriptorTable(5, start);
    list->SetComputeRootDescriptorTable(6, start);
    list->SetComputeRootUnorderedAccessView(9, bounce_spot_fills_->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(10, scene_.fills(slot.scene_frame));
    if (g)
        list->SetComputeRootDescriptorTable(7, {start.ptr + UINT64(g->sun_views.first) * srv_size_});
}

// Bounce light's check views, over the sun pass's picture (after both passes of the job): the meters as dots, or the
// world as a meter's ray sees it.
bool Helper::bounce_view(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, uint32_t width, uint32_t height, unsigned r) {
    float mip_bias = 0;
    const D3D12_GPU_VIRTUAL_ADDRESS tlas = scene_.tlas(slot.scene_frame, mip_bias);
    BounceJob j;
    std::memcpy(&j, bounce_constant_values_ + r * kBounceBlock, sizeof j);
    UINT64 at = r * kBounceBlock;
    if (g.view) {   // VR: the right eye's camera (its slot copy's), in a second copy of the job's block
        const float *p = slot.projection;
        if (invert4(slot.view, j.inverse_view) && p[14] != 0)
            slot_camera(slot, j);
        at += kBounceSecond;   // (room for both, each 256-aligned)
        std::memcpy(bounce_constant_values_ + at, &j, sizeof j);
    }
    const bool truth = j.view[0] == BounceViewTrue;
    if (!bounce_view_pso_ || !g.sun_lit || !tlas || !j.view[0] || j.view[0] > BounceViewTrue || !(j.size[0] > 0))
        return false;
    // The true picture: the flat view only (one sum), its sum made at the picture's size on first use.
    if (truth && (g.view || slot.right.present || !truth_pso_ || !truth_start(g, slot, width, height, j, at)))
        return false;
    D3D12_RESOURCE_BARRIER b = transition(g.sun_lit.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->ResourceBarrier(1, &b);
    bounce_bind(list, slot, tlas, at, r, &g);
    list->SetPipelineState(truth ? truth_pso_.Get() : bounce_view_pso_.Get());
    if (truth) {   // (a slot without bodies takes the scenery's structure: never traced, view.w says so)
        list->SetComputeRootUnorderedAccessView(11, g.truth_sum->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(12, job_bodies_ ? job_bodies_ : tlas);
        list->SetComputeRootShaderResourceView(13, job_bodies_ && bodies_.ready() ? bodies_.fades(r) : tlas);
        D3D12_RESOURCE_BARRIER added{};   // the last job's sum written before this one reads it
        added.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        added.UAV.pResource = g.truth_sum.Get();
        list->ResourceBarrier(1, &added);
    }
    list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list->ResourceBarrier(1, &b);
    return true;
}
#endif

#ifdef XI12_SUN
// The true picture's job (bounce_view): its sum made on these pictures the first time, and whether this frame adds to it
// or starts it over: on another camera (the view matrix; the draws' own shift is not in it), another generation or zone,
// or after a hand-off that did not show it. Its constants into the job's block at `at`. False: no memory for the sum.
bool Helper::truth_start(Opened &g, const Slot &slot, uint32_t width, uint32_t height, BounceJob &j, UINT64 at) {
    if (!g.truth_sum &&
        FAILED(make_buffer(dev_.Get(), UINT64(width) * height * 16, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, g.truth_sum)))
        return false;
    bool same = truth_frames_ && truth_generation_ == g.desc.number && truth_epoch_ == scene_.epoch() && truth_n_ + 1 == slot.n;
    for (unsigned i = 0; same && i < 16; ++i)
        same = std::fabs(slot.view[i] - truth_camera_[i]) <= 1e-4f * (1.f + std::fabs(truth_camera_[i]));
    if (!same)
        truth_frames_ = 0;
    std::memcpy(truth_camera_, slot.view, sizeof truth_camera_);
    truth_generation_ = g.desc.number, truth_epoch_ = scene_.epoch(), truth_n_ = slot.n;
    j.depth_map[3] = depth_step(slot);
    j.view[1] = truth_frames_ ? 1u : 0u;   // add to the sum (else start it)
    j.view[2] = truth_frames_;             // this frame's random numbers
    j.view[3] = job_bodies_ ? 1u : 0u;     // characters cast
    j.truth[2] = slot.lamp_marked != 0;   // characters and cut-outs wrote the lamp surface
    j.truth[3] = (j.truth[3] & 0xFFFFFFFCu) | (g.before && (slot.traced_flags & TracedBefore) ? 1u : 0u) |   // the picture before effects
                 (slot.traced_flags & TracedScreen ? 2u : 0u);
    // The sun's or moon's radius: half its size (soft shadow edges' setting, in degrees; 0: a point, hard edges).
    // (at most 2 degrees wide, as ray tracing's soft edges take it: soft_degrees)
    const float radius = slot.sun_soft > 0.f ? (slot.sun_soft < 2.f ? slot.sun_soft : 2.f) * (0.5f * 3.14159265f / 180.f) : 0.f;
    std::memcpy(&j.truth[1], &radius, sizeof radius);
    j.traced[0] = (j.traced[0] & 255u) | (g.paint ? 256u : 0u) |   // each pixel's own colour as layered is there
                  (g.paint && (slot.traced_flags & TracedWaterDepth) ? 512u : 0u) |   // ... and its depth under our own water
                  (g.sky && (slot.traced_flags & TracedSkyRound) ? 1024u : 0u);       // the game's sky round the eye, this frame's
    std::memcpy(bounce_constant_values_ + at, &j, sizeof j);
    if (truth_frames_ < 0x7FFFFFFF)
        ++truth_frames_;
    return true;
}

// Path tracing's pass (look_bounce.hlsl's `traced`), in the sun pass's place: every pixel's light traced for this frame
// into the traced picture, with the three pictures Ray Reconstruction is told each surface by. The flat view, or each eye
// (VR). It needs the job's meters (bounce_pass ran: the job's constants and lamps are its), the scenery's structure, and
// this generation's own pictures. Its constants are a copy of the job's block with this view's camera: at kBounceSecond
// for the flat view or the left eye (as VR's right eye has its for the check views), at kBounceThird for the right eye.
void Helper::traced_said(const char *why, const Slot &slot) {
    if (!strcmp(why, traced_why_))
        return;
    traced_why_ = why;
    if (log())
        fprintf(log_, "traced: %s (hand-off %llu)\n", why, static_cast<unsigned long long>(slot.n)), fflush(log_);
}
bool Helper::traced_pass(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, uint32_t width, uint32_t height, unsigned r) {
    float mip_bias = 0;
    const D3D12_GPU_VIRTUAL_ADDRESS tlas = scene_.tlas(slot.scene_frame, mip_bias);
    BounceJob j;
    std::memcpy(&j, bounce_constant_values_ + r * kBounceBlock, sizeof j);
    const char *why = !traced_pso_ ? "its program could not be made" : !g.trace_colour ? "no pictures of its own on this generation" :
                      !tlas ? "no scenery yet" : !(j.size[0] > 0) ? "no camera" : !g.sun_lamps || !g.sun_surface ? "no surfaces to start from" :
                      "tracing";
    traced_said(why, slot);
    if (strcmp(why, "tracing"))
        return false;
    const UINT64 at = r * kBounceBlock + (g.view & 1 ? kBounceThird : kBounceSecond);
    if (g.view & 1) {   // the right eye's camera (its slot copy's; the job's block has the left eye's)
        const float *p = slot.projection;
        if (!invert4(slot.view, j.inverse_view) || p[14] == 0)
            return false;
        slot_camera(slot, j);
    }
    j.depth_map[3] = depth_step(slot);
    j.view[0] = 4;                         // (no check view)
    j.view[1] = 0;
    j.view[2] = uint32_t(slot.n);          // this frame's random numbers
    j.view[3] = job_bodies_ ? 1u : 0u;     // characters cast
    j.truth[2] = slot.lamp_marked != 0;    // characters and cut-outs wrote the lamp surface
    j.truth[3] = (j.truth[3] & 0xFFFFFFFCu) | (g.before && (slot.traced_flags & TracedBefore) ? 1u : 0u) |
                 (slot.traced_flags & TracedScreen ? 2u : 0u);
    // (at most 2 degrees wide, as ray tracing's soft edges take it: soft_degrees)
    const float radius = slot.sun_soft > 0.f ? (slot.sun_soft < 2.f ? slot.sun_soft : 2.f) * (0.5f * 3.14159265f / 180.f) : 0.f;
    std::memcpy(&j.truth[1], &radius, sizeof radius);
    const float dial = slot.traced_set[TracedBounce];
    j.least[3] = dial > 0.f ? (dial < 3.f ? dial : 3.f) : 0.f;
    const float bounces = slot.traced_set[TracedBounces];
    j.traced[0] = (bounces >= 2.5f ? 3u : bounces >= 1.5f ? 2u : 1u) | (g.paint ? 256u : 0u) |   // (bit 8: the layered own colour)
                  (g.paint && (slot.traced_flags & TracedWaterDepth) ? 512u : 0u) |              // (bit 9: its depth under our own water)
                  (g.sky && (slot.traced_flags & TracedSkyRound) ? 1024u : 0u);                  // (bit 10: the game's sky round the eye)
    const float view = slot.traced_set[TracedView], characters = slot.traced_set[TracedCharacters];
    j.traced[1] = view >= 0.5f && view < float(TracedViews) ? uint32_t(view + 0.5f) : 0u;   // a check view
    const float body_dial = characters >= 0.5f && characters <= 3.f ? characters : 1.f;
    std::memcpy(&j.traced[2], &body_dial, sizeof body_dial);
    const float picked = slot.traced_set[TracedLamps];
    j.traced[3] = picked >= 0.5f ? (picked >= 1.5f ? 2u : 1u) : 0u;
    float dials[4] = {1.f, 1.f, 0.f, 0.f};
    if (!j.traced[1]) hdr_dials(g.desc, slot, dials);   // an HDR world's dials, in the picture (no check view)
    j.cave[1] = dials[0], j.cave[2] = dials[1];
    std::memcpy(bounce_constant_values_ + at, &j, sizeof j);
    D3D12_RESOURCE_BARRIER b[6]{};
    ID3D12Resource *written[6] = {g.trace_colour.Get(), g.trace_albedo.Get(), g.trace_normal.Get(), g.trace_specular.Get(), g.trace_far.Get(),
                                  g.trace_under.Get()};
    for (unsigned i = 0; i < 6; ++i)
        b[i] = transition(written[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->ResourceBarrier(6, b);
    const unsigned eye = TimeEye + (g.view & 1) * kEyePoints;   // this eye's timestamps
    mark(list, r, eye + EyeSunBegin);
    bounce_bind(list, slot, tlas, at, r, &g);
    list->SetPipelineState(traced_pso_.Get());
    list->SetComputeRootShaderResourceView(12, job_bodies_ ? job_bodies_ : tlas);   // (no bodies: never traced, view.w says so)
    list->SetComputeRootShaderResourceView(13, job_bodies_ && bodies_.ready() ? bodies_.fades(r) : tlas);
    list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    for (unsigned i = 0; i < 6; ++i)
        std::swap(b[i].Transition.StateBefore, b[i].Transition.StateAfter);
    list->ResourceBarrier(6, b);
    mark(list, r, eye + EyeSunRays);   // (the traced pass's time is read in the sun rays' column)
    return true;
}

// Ray tracing's reflections (look_bounce.hlsl's `mirrors`) over the sun pass's picture, before the air is laid on
// (view_job): path tracing's water and surface shine, with path tracing's constants (traced_pass's) in this view's block.
bool Helper::mirror_pass(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, uint32_t width, uint32_t height, unsigned r,
                         bool apart) {
    if (!mirror_tried_) {
        mirror_tried_ = true;
        D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
        if (bounce_root_ && SUCCEEDED(dev_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof options)) &&
            options.TypedUAVLoadAdditionalFormats &&
            FAILED(make_pipeline(dev_.Get(), bounce_root_.Get(), {kLookBounce_mirrors, sizeof kLookBounce_mirrors}, mirror_pso_)))
            mirror_pso_.Reset();
        if (log())
            fprintf(log_, mirror_pso_ ? "mirrors: its program made\n" : "mirrors: its program could not be made; no reflections in ray tracing\n"),
                fflush(log_);
    }
    float mip_bias = 0;
    const D3D12_GPU_VIRTUAL_ADDRESS tlas = scene_.tlas(slot.scene_frame, mip_bias);
    BounceJob j;
    std::memcpy(&j, bounce_constant_values_ + r * kBounceBlock, sizeof j);
    if (!mirror_pso_ || !tlas || !(j.size[0] > 0) || !g.sun_lit || !g.sun_lamps || !g.sun_surface)
        return false;
    const UINT64 at = r * kBounceBlock + (g.view & 1 ? kBounceThird : kBounceSecond);   // (traced_pass's: never in the same job)
    if (g.view & 1) {   // the right eye's camera (its slot copy's; the job's block has the left eye's)
        const float *p = slot.projection;
        if (!invert4(slot.view, j.inverse_view) || p[14] == 0)
            return false;
        slot_camera(slot, j);
    }
    j.depth_map[3] = depth_step(slot);
    j.view[0] = 4;                         // (no check view)
    j.view[1] = 0;
    j.view[2] = uint32_t(slot.n);          // this frame's random numbers
    j.view[3] = job_bodies_ ? 1u : 0u;     // characters in its rays
    j.truth[2] = slot.lamp_marked != 0;    // characters and cut-outs wrote the lamp surface
    j.truth[3] = (j.truth[3] & 0xFFFFFFFCu) | (g.before && (slot.traced_flags & TracedBefore) ? 1u : 0u) |
                 (slot.traced_flags & TracedScreen ? 2u : 0u);
    const float radius = slot.sun_soft > 0.f ? (slot.sun_soft < 2.f ? slot.sun_soft : 2.f) * (0.5f * 3.14159265f / 180.f) : 0.f;
    std::memcpy(&j.truth[1], &radius, sizeof radius);
    const float dial = slot.traced_set[TracedBounce];   // (the light from all round on what it sees, at bounce light's dial)
    j.least[3] = dial > 0.f ? (dial < 3.f ? dial : 3.f) : 0.f;
    j.traced[0] = (g.paint ? 256u : 0u) | (g.paint && (slot.traced_flags & TracedWaterDepth) ? 512u : 0u) |
                  (g.sky && (slot.traced_flags & TracedSkyRound) ? 1024u : 0u) | (apart ? 2048u : 0u) |   // (2048: smoothed after)
                  (slot.sun_own && slot.sun_soft > 0.f && g.soft_heap && g.soft_shade ? 4096u : 0u);   // (4096: the sun pass wrote its hard shadow, as sun_pass's `soft`)
    j.traced[1] = 0;                       // (no check view)
    float dials[4] = {1.f, 1.f, 0.f, 0.f};
    hdr_dials(g.desc, slot, dials);        // an HDR world's dials
    j.cave[1] = dials[0], j.cave[2] = dials[1];
    std::memcpy(bounce_constant_values_ + at, &j, sizeof j);
    D3D12_RESOURCE_BARRIER b = transition(g.sun_lit.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->ResourceBarrier(1, &b);
    bounce_bind(list, slot, tlas, at, r, &g);
    list->SetPipelineState(mirror_pso_.Get());
    list->SetComputeRootShaderResourceView(12, job_bodies_ ? job_bodies_ : tlas);   // (no bodies: never traced, view.w says so)
    list->SetComputeRootShaderResourceView(13, job_bodies_ && bodies_.ready() ? bodies_.fades(r) : tlas);
    list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list->ResourceBarrier(1, &b);
    return true;
}

// Path tracing: the air (ground mist and light shafts) over the traced picture, before the upscaler, as under ray
// tracing. The sun pass, whose rays walk the air and whose `compose` lays it on, does not run under path tracing: the
// same walk here (look_sun.hlsl's `shafts`, on the sun's root as the sun pass binds it), then look_soft.hlsl's `air` on
// `onto` at the render size: the traced picture before Ray Reconstruction (`air_heap`; the picture without effects
// stays without it, so it is taken as a layer like them), or our grain remover's before FSR (`soft_heap`).
// False: none this frame (off, or something it needs is missing).
bool Helper::traced_air(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, uint32_t width, uint32_t height, unsigned r,
                        ID3D12DescriptorHeap *heap, ID3D12Resource *onto) {
    if (!shaft_pso_ || !soft_pso_[5] || !sun_root_ || !g.shaft_raw || !heap || !onto || !compose_constant_values_ ||
        g.sun_views.first == UINT32_MAX)
        return false;
    const bool halos = slot.halos > 0.f && lamp_block_.set[0] && lamp_constant_values_;
    if (!(slot.shaft_strength > 0.f || slot.mist > 0.f || slot.streaks > 0.f || halos))
        return false;
    float mip_bias = 0;
    const D3D12_GPU_VIRTUAL_ADDRESS tlas = scene_.tlas(slot.scene_frame, mip_bias), bodies = job_bodies_;
    const float *p = slot.projection;
    SunJob j{};
    const float lx = -slot.sun_light[0], ly = -slot.sun_light[1], lz = -slot.sun_light[2];   // toward the light
    const float len = sqrtf(lx * lx + ly * ly + lz * lz);
    if (!invert4(slot.view, j.inverse_view) || !(len > 1e-6f) || p[14] == 0 || !slot.motion_valid || (!tlas && !bodies))
        return false;
    slot_camera(slot, j);
    j.depth_map[3] = depth_step(slot);
    j.size[0] = float(width), j.size[1] = float(height), j.size[2] = 1.f / float(width), j.size[3] = 1.f / float(height);
    j.jitter[3] = mip_bias;
    j.light[0] = lx / len, j.light[1] = ly / len, j.light[2] = lz / len;   // (light[3] 0: no dials, the walk alone)
    j.casters[0] = tlas != 0, j.casters[1] = bodies != 0;
    j.casters[3] = slot.sun_own != 0;
    j.streaks = slot.streaks > 0.f ? 1.f : 0.f;
    if (halos) {   // (the sun pass, which copies the job's lamps to its block, does not run under path tracing)
        j.halos = slot.halos < 1.f ? slot.halos : 1.f;
        std::memcpy(lamp_constant_values_ + r * kLampBlock, &lamp_block_, sizeof lamp_block_);
    }
    SoftJob sj{};
    std::memcpy(sj.depth_map, j.depth_map, sizeof sj.depth_map);
    std::memcpy(sj.size, j.size, sizeof sj.size);
    ComposeSteps steps{};
    air_steps(slot, j, sj, steps);
    if (g.desc.before & GenerationHdr) steps.mask[3] |= 2;   // an HDR world: nothing clipped at white
    steps.mask[1] = width, steps.mask[2] = height;
    const UINT64 offset = (UINT64(r) * kComposeSlots + (g.view & 1) * 3 + 2) * kComposeBlock;   // (this view's own: after the sun pass's two)
    std::memcpy(compose_constant_values_ + offset, &steps, sizeof steps);
    const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    // The walk (the sun pass's own bindings: the same depth and casters).
    turn(list, g.shaft_raw.Get(), kRead, kWrite);
    ID3D12DescriptorHeap *heaps[] = {scene_.heap()};
    const D3D12_GPU_DESCRIPTOR_HANDLE start = scene_.heap()->GetGPUDescriptorHandleForHeapStart();
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(sun_root_.Get());
    list->SetComputeRoot32BitConstants(0, sizeof j / 4, &j, 0);
    list->SetComputeRootShaderResourceView(1, tlas ? tlas : bodies);
    list->SetComputeRootShaderResourceView(6, bodies ? bodies : tlas);
    list->SetComputeRootShaderResourceView(7, bodies_.ready() ? bodies_.fades(r) : tlas);
    list->SetComputeRootDescriptorTable(2, {start.ptr + UINT64(g.sun_views.first + kSunTable) * srv_size_});
    list->SetComputeRootUnorderedAccessView(3, sun_counts_->GetGPUVirtualAddress() + 2 * r * kSunCounts);   // (not written by the walk)
    list->SetComputeRootDescriptorTable(4, start);
    list->SetComputeRootDescriptorTable(5, start);
    list->SetComputeRootConstantBufferView(8, lamp_constants_ ? lamp_constants_->GetGPUVirtualAddress() + r * kLampBlock : 0);
    list->SetPipelineState(shaft_pso_.Get());
    list->Dispatch(((width + 3) / 4 + 7) / 8, ((height + 3) / 4 + 7) / 8, 1);
    turn(list, g.shaft_raw.Get(), kWrite, kRead);
    // Its last step, in place on the picture.
    turn(list, onto, kRead, kWrite);
    ID3D12DescriptorHeap *own[] = {heap};
    list->SetDescriptorHeaps(1, own);
    list->SetComputeRootSignature(soft_root_.Get());
    list->SetComputeRoot32BitConstants(0, sizeof sj / 4, &sj, 0);
    list->SetComputeRootDescriptorTable(1, heap->GetGPUDescriptorHandleForHeapStart());
    list->SetComputeRootConstantBufferView(2, compose_constants_->GetGPUVirtualAddress() + offset);
    list->SetPipelineState(soft_pso_[5].Get());
    list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    turn(list, onto, kWrite, kRead);
    return true;
}

// Path tracing's own grain remover (look_clean.hlsl), after the traced pass: its four programs at the render size, the
// last one writing the sun pass's picture, which FSR then upscales as it does the game's. The matte light and the mirror
// light are smoothed apart, the mirror's only while something can mirror (surface shine, or water's mirror). `afresh`: no
// history (a cut, a check view or a job without it before this one).
bool Helper::clean_pass(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, bool afresh) {
    if (!g.clean_heap || !clean_root_ || !clean_pso_[3] || !g.sun_lit || slot.projection[14] == 0)
        return false;
    const uint32_t w = g.desc.render_width, h = g.desc.render_height;
    struct {
        float size[4], depth_map[4];
        uint32_t step[4];
    } j{};
    static_assert(sizeof j == 12 * 4, "look_clean.hlsl's Job");
    j.size[0] = float(w), j.size[1] = float(h), j.size[2] = 1.f / float(w), j.size[3] = 1.f / float(h);
    const float *p = slot.projection;
    j.depth_map[0] = p[14], j.depth_map[1] = p[11] * p[10], j.depth_map[2] = p[11];
    j.step[0] = uint32_t(g.clean_frames & 1);
    const uint32_t fresh = afresh || !g.clean_frames ? 1u : 0u;
    j.step[1] = fresh;
    ++g.clean_frames;
    // (as the job's constants switch them on: surface shine's dial, or water's mirror where the frame has water)
    const bool mirrors = slot.traced_set[TracedShine] > 0.f ||
                         (slot.water > 0.f && (slot.water_count || (slot.traced_flags & TracedWaterDepth)));
    const uint32_t mirror_fresh = fresh || !g.clean_mirror ? 1u : 0u;
    g.clean_mirror = mirrors;
    const uint32_t effects = g.before && (slot.traced_flags & TracedBefore) ? 2u : 0u;
    D3D12_RESOURCE_BARRIER between{};   // (every unordered access done before the next program reads it)
    between.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    ID3D12DescriptorHeap *own[] = {g.clean_heap.Get()};
    list->SetDescriptorHeaps(1, own);
    list->SetComputeRootSignature(clean_root_.Get());
    list->SetComputeRootDescriptorTable(1, g.clean_heap->GetGPUDescriptorHandleForHeapStart());
    list->ResourceBarrier(1, &between);   // (the traced pass wrote the mirror light)
    const UINT gx = (w + 7) / 8, gy = (h + 7) / 8;
    const auto run = [&](unsigned program) {
        list->SetComputeRoot32BitConstants(0, sizeof j / 4, &j, 0);
        list->SetPipelineState(clean_pso_[program].Get());
        list->Dispatch(gx, gy, 1);
        list->ResourceBarrier(1, &between);
    };
    bool amd = false;   // AMD's Ray Regeneration ran in our grain remover's place (its result the first smoothing picture)
#ifdef XI12_FFX_REGEN
    const unsigned v = g.view & 1;
    if (FsrRegen &regen = regen_[v]; (g.desc.before & GenerationRegen) && regen.ready() && regen.width() == w && regen.height() == h &&
                                      g.clean[8] && clean_pso_[4]) {
        run(4);   // prepare: AMD's pictures from ours
        float inverse[16], camera[3] = {};
        if (invert4(slot.view, inverse))
            camera[0] = inverse[12], camera[1] = inverse[13], camera[2] = inverse[14];
        float projection[16];
        std::memcpy(projection, slot.projection, sizeof projection);
        projection[8] = projection[9] = 0.f;   // (row 2's x and y: the camera shift, given to AMD apart)
        FsrRegen::Inputs in{};
        in.signal = g.clean[0].Get(), in.output = g.clean[6].Get(), in.depth = g.clean[8].Get(), in.normals = g.clean[1].Get();
        in.albedo = g.clean[7].Get(), in.motion = g.motion.Get();
        in.render_w = w, in.render_h = h, in.jitter_x = slot.jitter[0], in.jitter_y = slot.jitter[1];
        in.view = slot.view, in.projection = projection;
        for (unsigned k = 0; k < 3; ++k)
            in.camera_delta[k] = j.step[1] ? 0.f : regen_camera_[v][k] - camera[k], regen_camera_[v][k] = camera[k];
        in.reset = j.step[1] != 0;
        amd = regen.evaluate(list, in);
        list->SetDescriptorHeaps(1, own);   // (AMD's own table and root were bound: ours again)
        list->SetComputeRootSignature(clean_root_.Get());
        list->SetComputeRootDescriptorTable(1, g.clean_heap->GetGPUDescriptorHandleForHeapStart());
        list->ResourceBarrier(1, &between);
        if (amd == regen_refused_[v]) {   // one line at each change, never one a frame
            regen_refused_[v] = !amd;
            if (log() && amd)
                fprintf(log_, "regen: AMD's Ray Regeneration takes its frames again\n"), fflush(log_);
            else if (log())
                fprintf(log_, "regen: AMD's Ray Regeneration refused a frame (%u); our own grain remover until it takes one\n", regen.result()),
                    fflush(log_);
        }
    }
#endif
    if (!amd) {
        // The matte light's gather reads the mirror light as traced, so it runs before the mirror light's smoothing, whose
        // last step leaves its result in that picture; the smoothing's two pictures serve the mirror light, then the matte.
        run(0);   // gather
        for (unsigned turn = mirrors ? 0 : 1; turn < 2; ++turn) {   // the mirror light (lane 1), then the matte light
            const unsigned lane = 1 - turn;
            j.step[1] = lane ? mirror_fresh : fresh;
            j.step[3] = lane << 4;
            if (lane)
                run(0);
            run(1);   // spread (into the first smoothing picture)
            for (unsigned k = 0; k < 4; ++k) {   // smooth: 1, 2, 4 and 8 pixels apart, back and forth (the last into the first; the mirror light's into its own picture)
                j.step[2] = 1u << k;
                j.step[3] = effects | (k & 1) << 2 | ((k & 1) ^ 1) << 3 | lane << 4 | (lane && k == 3 ? 32u : 0u);
                run(2);
            }
        }
    }
    D3D12_RESOURCE_BARRIER t = transition(g.sun_lit.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->ResourceBarrier(1, &t);
    j.step[3] = effects | (amd ? 0u : 16u);   // finish: from the first smoothing picture (AMD's: the two lights as one)
    run(3);
    std::swap(t.Transition.StateBefore, t.Transition.StateAfter);
    list->ResourceBarrier(1, &t);
    return true;
}

// Ray tracing's reflections smoothed by our own grain remover (GenerationMirrors), after the reflection pass wrote their
// light apart (look_bounce.hlsl's `mirrors`): the mirror light's lane alone, as clean_pass runs it (its gather, which
// writes the surfaces too; the spread; its smoothing steps, the last into the mirror light), then `add` lays it back on
// the sun pass's picture by its share. `afresh`: no history.
bool Helper::mirror_clean(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot &slot, bool afresh, unsigned r) {
    if (!g.clean_heap || !clean_root_ || !clean_pso_[5] || !g.sun_lit || slot.projection[14] == 0)
        return false;
    const uint32_t w = g.desc.render_width, h = g.desc.render_height;
    struct {
        float size[4], depth_map[4];
        uint32_t step[4];
    } j{};
    static_assert(sizeof j == 12 * 4, "look_clean.hlsl's Job");
    j.size[0] = float(w), j.size[1] = float(h), j.size[2] = 1.f / float(w), j.size[3] = 1.f / float(h);
    const float *p = slot.projection;
    j.depth_map[0] = p[14], j.depth_map[1] = p[11] * p[10], j.depth_map[2] = p[11];
    j.step[0] = uint32_t(g.clean_frames & 1);
    j.step[1] = afresh || !g.clean_frames ? 1u : 0u;
    ++g.clean_frames;
    D3D12_RESOURCE_BARRIER between{};   // (every unordered access done before the next program reads it)
    between.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    ID3D12DescriptorHeap *own[] = {g.clean_heap.Get()};
    list->SetDescriptorHeaps(1, own);
    list->SetComputeRootSignature(clean_root_.Get());
    list->SetComputeRootDescriptorTable(1, g.clean_heap->GetGPUDescriptorHandleForHeapStart());
    list->ResourceBarrier(1, &between);   // (the reflection pass wrote the mirror light)
    const UINT gx = (w + 7) / 8, gy = (h + 7) / 8;
    const auto run = [&](unsigned program) {
        list->SetComputeRoot32BitConstants(0, sizeof j / 4, &j, 0);
        list->SetPipelineState(clean_pso_[program].Get());
        list->Dispatch(gx, gy, 1);
        list->ResourceBarrier(1, &between);
    };
    const unsigned eye = TimeEye + (g.view & 1) * kEyePoints;
    j.step[3] = 16u | 64u;
    run(0);   // gather (and the surfaces)
    mark(list, r, eye + EyeMirrorGather);
    j.step[3] = 16u;
    run(1);   // spread
    mark(list, r, eye + EyeMirrorSpread);
    // Smooth: 1 and 2 pixels apart, the last into the mirror light. Two steps, not path tracing's four: the history
    // carries most of the grain away, and each step costs about 0.6 ms at 5120 x 2160 with DLSS (measured December 11).
    constexpr unsigned kSteps = 2;
    for (unsigned k = 0; k < kSteps; ++k) {
        j.step[2] = 1u << k;
        j.step[3] = (k & 1) << 2 | ((k & 1) ^ 1) << 3 | 16u | (k == kSteps - 1 ? 32u : 0u);
        run(2);
    }
    D3D12_RESOURCE_BARRIER t = transition(g.sun_lit.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->ResourceBarrier(1, &t);
    run(5);   // add
    std::swap(t.Transition.StateBefore, t.Transition.StateAfter);
    list->ResourceBarrier(1, &t);
    return true;
}

#ifdef XI12_FFX_REGEN
// AMD's Ray Regeneration for pictures that ask for it (GenerationRegen, with path tracing before FSR): made, or made again
// for another size, once, before the generation is acknowledged; not made (not on this card, AMD's DLL missing, no room):
// our own grain remover runs instead. Control::regen_state tells the renderer.
void Helper::open_regen(const Generation &g, Opened &out, unsigned view) {
    FsrRegen &regen = regen_[view & 1];
    const char *const eye = g.views == 2 ? (view ? " for the right eye" : " for the left eye") : "";
    const auto failed = [&](const char *why) {
        InterlockedExchange(&c_->regen_state, PartFailed);
        if (log())
            fprintf(log_, "regen: AMD's Ray Regeneration not made%s: %s; our own grain remover instead\n", eye, why), fflush(log_);
    };
    if (!out.clean_heap || !out.clean[8] || !clean_pso_[4])
        return failed("no room for its pictures");
    if (regen.ready() && regen.width() == g.render_width && regen.height() == g.render_height) {
        InterlockedExchange(&c_->regen_state, PartReady);
        return;
    }
    if (!regen.started() && !regen.start(dev_.Get(), own_folder().c_str(), log()))
        return failed(regen.why());
    if (!regen.available())
        return failed(regen.why());
    if (regen.ready()) {   // made for another size: the old one goes once our queue is past it
        if (!wait_own(fence_value_))
            return;
        regen.release();
    }
    if (!regen.create(g.render_width, g.render_height))
        return failed(regen.why());
    regen_refused_[view & 1] = false;
    InterlockedExchange(&c_->regen_state, PartReady);
    if (log())
        fprintf(log_, "regen: AMD's Ray Regeneration made%s, %ux%u, %.0f MB of video memory\n", eye, g.render_width, g.render_height,
                double(regen.memory()) / 1048576.0),
            fflush(log_);
}
#endif
#endif

HRESULT Helper::open_generation(const Generation &g, Opened &out, unsigned view) {
    out.desc = g;
    out.view = view;
    // The right eye's textures carry an "r-" before their kind (look_protocol.hpp, Generation::views).
    std::wstring kind_buffer;
    const auto kind = [&](const wchar_t *k) -> const wchar_t * { kind_buffer = (view ? L"r-" : L"") + std::wstring(k); return kind_buffer.c_str(); };
    HRESULT hr = open_shared(kind(L"colour"), g.number, IID_PPV_ARGS(&out.colour));
    if (SUCCEEDED(hr))
        hr = open_shared(kind(L"motion"), g.number, IID_PPV_ARGS(&out.motion));
    if (SUCCEEDED(hr))
        hr = open_shared(kind(L"depth"), g.number, IID_PPV_ARGS(&out.depth));
    if (SUCCEEDED(hr))
        hr = open_shared(kind(L"result"), g.number, IID_PPV_ARGS(&out.result));
    // Each texture is what the generation says it is (`slices`: the sun pass's inputs have one a view).
    auto fits = [](ID3D12Resource *r, uint32_t format, uint32_t width, uint32_t height, bool uav, UINT16 slices = 1) {
        const D3D12_RESOURCE_DESC d = r->GetDesc();
        return d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && d.Format == DXGI_FORMAT(format) && d.Width == width &&
               d.Height == height && d.DepthOrArraySize == slices && d.MipLevels == 1 &&
               ((d.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0) == uav;
    };
    // DLSS's effects mask (version 32; VR: each eye's own); without it (or at another size) DLSS gets none.
    if (SUCCEEDED(hr) && (!view || g.views == 2) && (FAILED(open_shared(kind(L"effects"), g.number, IID_PPV_ARGS(&out.effects))) ||
                                                !fits(out.effects.Get(), DXGI_FORMAT_R8_UNORM, g.render_width, g.render_height, false)))
        out.effects.Reset();
    // The picture before effects (version 34; VR, 39: each eye's own); without it (or not as the colour is) no traced light here.
    if (SUCCEEDED(hr) && (g.before & 1) && (FAILED(open_shared(kind(L"before"), g.number, IID_PPV_ARGS(&out.before))) ||
                                            !fits(out.before.Get(), g.colour_format, g.render_width, g.render_height, false)))
        out.before.Reset();
    // Frame generation's made frame (version 40, flat): without it (or not as the result is) no frame generation here.
    if (SUCCEEDED(hr) && !view && g.views != 2 && (g.before & GenerationBetween) &&
        (FAILED(open_shared(L"between", g.number, IID_PPV_ARGS(&out.between))) ||
         !fits(out.between.Get(), between_format(g), g.result_width, g.result_height, true)))
        out.between.Reset();
    // ... and its others at 3x and 4x (version 41): only as many as all open (fewer made frames otherwise).
    out.between_count = out.between ? 1 : 0;
    for (unsigned i = 0; out.between && i < ((g.before & GenerationBetweenMore) >> GenerationBetweenShift) && i < max_between - 1; ++i) {
        const wchar_t *more[] = {L"between2", L"between3"};
        if (FAILED(open_shared(more[i], g.number, IID_PPV_ARGS(&out.between_more[i]))) ||
            !fits(out.between_more[i].Get(), between_format(g), g.result_width, g.result_height, true)) {
            out.between_more[i].Reset();
            break;
        }
        out.between_count = i + 2;
    }
    // Each pixel's own colour as layered, with the sun pass's inputs (a slice per view from 39, the plain name, as theirs);
    // without it the lamp surface's own colour.
    if (SUCCEEDED(hr) && g.sun && (FAILED(open_shared(L"paint", g.number, IID_PPV_ARGS(&out.paint))) ||
                                   !fits(out.paint.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, g.render_width, g.render_height, false,
                                         UINT16(g.views == 2 ? 2 : 1))))
        out.paint.Reset();
    if (SUCCEEDED(hr) && g.sun && (FAILED(open_shared(L"sky", g.number, IID_PPV_ARGS(&out.sky))) ||
                                   !fits(out.sky.Get(), g.colour_format, sky_face, sky_face, false, 6)))
        out.sky.Reset();
    if (SUCCEEDED(hr) && g.sun) {   // (both views open the same four, the plain names: version 29)
        const UINT16 slices = UINT16(g.views == 2 ? 2 : 1);
        hr = open_shared(L"sunterm", g.number, IID_PPV_ARGS(&out.sun_term));
        if (SUCCEEDED(hr))
            hr = open_shared(L"sundepth", g.number, IID_PPV_ARGS(&out.sun_depth));
        if (SUCCEEDED(hr))
            hr = open_shared(L"sunsurface", g.number, IID_PPV_ARGS(&out.sun_surface));
        // The lamp surface: without it (or at another size) these pictures have no lamps of our own.
        if (SUCCEEDED(hr) && (FAILED(open_shared(L"sunlamps", g.number, IID_PPV_ARGS(&out.sun_lamps))) ||
                              !fits(out.sun_lamps.Get(), DXGI_FORMAT_R32G32_UINT, g.render_width, g.render_height, false, slices)))
            out.sun_lamps.Reset();
        if (SUCCEEDED(hr) && !(fits(out.sun_term.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, g.render_width, g.render_height, false, slices) &&
                               fits(out.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, g.render_width, g.render_height, false, slices) &&
                               fits(out.sun_surface.Get(), DXGI_FORMAT_R32G32_UINT, g.render_width, g.render_height, false, slices)))
            hr = E_INVALIDARG;
    }
    if (SUCCEEDED(hr) &&
        !(fits(out.colour.Get(), g.colour_format, g.render_width, g.render_height, false) &&
          fits(out.motion.Get(), DXGI_FORMAT_R16G16_FLOAT, g.render_width, g.render_height, false) &&
          fits(out.depth.Get(), DXGI_FORMAT_R32_FLOAT, g.render_width, g.render_height, false) &&
          fits(out.result.Get(), g.result_format, g.result_width, g.result_height, true)))
        hr = E_INVALIDARG;
    // The upscaler's feature made for another size, mode or upscaler goes before this generation's output is allocated
    // (a lower peak, and nothing else frees it if that allocation fails); older slots then get the copy. So does one no
    // longer asked for (upscaling switched off: mode 0 fits none), or its video memory stayed taken until the helper ended.
    if (Upscaler *up = up_[view & 1]; SUCCEEDED(hr) && up && up->ready() && !up->fits(g)) {
        if (!wait_own(fence_value_))
            return E_ABORT;
        up->release();
        if (!g.dlss && log())
            fprintf(log_, "sr: the upscaler let go (not asked for on these pictures)\n"), fflush(log_);
    }
    // DLSS's output, when the generation asks for it (without the memory for it, no DLSS here: the copy).
    HRESULT sr_hr = S_OK;
    if (SUCCEEDED(hr) && g.dlss) {
        sr_hr = make_picture(dev_.Get(), DXGI_FORMAT(g.result_format), g.result_width, g.result_height,
                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, out.sr_out);
        if (FAILED(sr_hr))
            out.sr_out.Reset();
    }
#ifdef XI12_SUN
    // One of this view's slice of the sun pass's inputs (their programs read Texture2DArray).
    const auto slice_view = [](DXGI_FORMAT format, unsigned slice) {
        D3D12_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format = format;
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        v.Texture2DArray.MipLevels = 1;
        v.Texture2DArray.FirstArraySlice = slice;
        v.Texture2DArray.ArraySize = 1;
        return v;
    };
    // NVIDIA's frame generation with an HDR world: the result's HDR10 copy and its table (without them, none).
    if (SUCCEEDED(hr) && out.between && between_pq(g.before) && pq_pso_) {
        if (SUCCEEDED(make_picture(dev_.Get(), DXGI_FORMAT(between_format(g)), g.result_width, g.result_height,
                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS, out.pq)) &&
            SUCCEEDED(make_table(dev_.Get(), 2, out.pq_heap))) {
            D3D12_CPU_DESCRIPTOR_HANDLE at = out.pq_heap->GetCPUDescriptorHandleForHeapStart();
            const D3D12_SHADER_RESOURCE_VIEW_DESC sv = plain_view(DXGI_FORMAT(g.result_format));
            dev_->CreateShaderResourceView(out.result.Get(), &sv, at);
            at.ptr += srv_size_;
            dev_->CreateUnorderedAccessView(out.pq.Get(), nullptr, nullptr, at);
        } else {
            out.pq.Reset(), out.pq_heap.Reset();
            if (log())
                fprintf(log_, "fg: no room for the HDR10 copy; no NVIDIA frame generation on these pictures\n"), fflush(log_);
        }
    }
    // The sun pass's picture (without the memory for it, or without the pass, no sun here: the game's picture).
    if (SUCCEEDED(hr) && g.sun && (sun_pso_ || map_sun_pso_)) {
        if (FAILED(make_picture(dev_.Get(), lit_format(g), g.render_width, g.render_height, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                out.sun_lit)))
            out.sun_lit.Reset();
        // The pass's views, in the scene's heap (the one it binds): colour, depth, the sun term, our scenery's depth; the
        // picture; our scenery's surface. Without room there, no sun here either.
        if (out.sun_lit)
            out.sun_views = scene_.take_views(kGenerationViews);
        // Soft edges' pictures (all four and their table, or none: then hard shadows on these pictures, and neither
        // contact shading nor shafts, whose last steps run in the filter's `compose`).
        const auto picture = [&](DXGI_FORMAT format, UINT64 w, UINT h, ComPtr<ID3D12Resource> &made, UINT16 pictures = 1) {
            return SUCCEEDED(make_picture(dev_.Get(), format, w, h, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, made, pictures));
        };
        const auto table_heap = [&](ComPtr<ID3D12DescriptorHeap> &made) { return SUCCEEDED(make_table(dev_.Get(), 17, made)); };
        const UINT tw = (g.render_width + 15) / 16, th = (g.render_height + 15) / 16;
        if (out.sun_lit && out.sun_views.first != UINT32_MAX && soft_pso_[4] &&
            !(picture(DXGI_FORMAT_R16G16_FLOAT, g.render_width, g.render_height, out.soft_shade) &&
              picture(DXGI_FORMAT_R16G16_FLOAT, g.render_width, g.render_height, out.soft_crossed) &&
              picture(DXGI_FORMAT_R32_UINT, tw, th, out.soft_tiles) && picture(DXGI_FORMAT_R32_UINT, tw, th, out.soft_edges) &&
              table_heap(out.soft_heap))) {
            out.soft_shade.Reset(), out.soft_crossed.Reset(), out.soft_tiles.Reset(), out.soft_edges.Reset();
            out.soft_heap.Reset();
        }
        // Soft lamp shadows: the lamps' whole light, their own half-softened shadow and edge tiles, their table.
        if (out.soft_heap && lamp_pso_ && out.sun_lamps &&
            !(picture(DXGI_FORMAT_R11G11B10_FLOAT, g.render_width, g.render_height, out.lamp_term) &&
              picture(DXGI_FORMAT_R16G16_FLOAT, g.render_width, g.render_height, out.lamp_shade) &&
              picture(DXGI_FORMAT_R32_UINT, tw, th, out.lamp_tiles) &&
              picture(DXGI_FORMAT_R16G16_FLOAT, g.render_width, g.render_height, out.lamp_crossed) &&
              picture(DXGI_FORMAT_R32_UINT, tw, th, out.lamp_edges) && table_heap(out.lamp_soft_heap))) {
            out.lamp_term.Reset(), out.lamp_shade.Reset(), out.lamp_tiles.Reset(), out.lamp_crossed.Reset(), out.lamp_edges.Reset();
            out.lamp_soft_heap.Reset();
        }
        // Contact shading: its own rays' answers and mean along the rows, its table.
        if (out.soft_heap && ao_pso_ &&
            !(picture(DXGI_FORMAT_R16G16_FLOAT, g.render_width, g.render_height, out.ao_shade) &&
              picture(DXGI_FORMAT_R16G16_FLOAT, g.render_width, g.render_height, out.ao_crossed) && table_heap(out.ao_heap))) {
            out.ao_shade.Reset(), out.ao_crossed.Reset();
            out.ao_heap.Reset();
        }
        // Path tracing's pictures (all or none), where this generation asks for it and has the picture before effects, and
        // their views after the ray passes' tables (empty views without them: the true picture's program names the last).
        if ((g.before & 2) && out.sun_lit && out.sun_views.first != UINT32_MAX && out.before && traced_pso_ && out.sun_lamps &&
            !(picture(DXGI_FORMAT_R16G16B16A16_FLOAT, g.render_width, g.render_height, out.trace_colour) &&
              picture(DXGI_FORMAT_R8G8B8A8_UNORM, g.render_width, g.render_height, out.trace_albedo) &&
              picture(DXGI_FORMAT_R16G16B16A16_FLOAT, g.render_width, g.render_height, out.trace_normal) &&
              picture(DXGI_FORMAT_R8G8B8A8_UNORM, g.render_width, g.render_height, out.trace_specular) &&
              picture(DXGI_FORMAT_R16_FLOAT, g.render_width, g.render_height, out.trace_far) &&
              picture(DXGI_FORMAT_R16G16B16A16_FLOAT, g.render_width, g.render_height, out.trace_under)))
            out.trace_colour.Reset(), out.trace_albedo.Reset(), out.trace_normal.Reset(), out.trace_specular.Reset(), out.trace_far.Reset(),
                out.trace_under.Reset();
        // Light shafts: the walks' small picture (a quarter of the size each way).
        if (out.soft_heap && (shaft_pso_ || map_shaft_pso_) && !picture(DXGI_FORMAT_R16G16B16A16_FLOAT, (g.render_width + 3) / 4, (g.render_height + 3) / 4, out.shaft_raw, 2))
            out.shaft_raw.Reset();
        if (out.shaft_raw && out.trace_colour && soft_pso_[5] && !table_heap(out.air_heap))
            out.air_heap.Reset();
        // The three tables (look_soft.hlsl's t0 to t12 and u0 to u3): the same but for each filter's own hard shadow,
        // tiles, half-softened shadow and edge tiles (t4 to t7, u1 to u3). And a fourth, path tracing's for the air before
        // Ray Reconstruction: the sun filter's, with the traced picture as the picture (u0).
        for (unsigned which = 0; which < 4; ++which) {
            const unsigned table = which == 3 ? 0 : which;
            ID3D12DescriptorHeap *into = which == 3 ? out.air_heap.Get() : table == 2 ? out.ao_heap.Get() : table ? out.lamp_soft_heap.Get() : out.soft_heap.Get();
            if (!into)
                continue;
            ID3D12Resource *crossed = table == 2 ? out.ao_crossed.Get() : table ? out.lamp_crossed.Get() : out.soft_crossed.Get();
            ID3D12Resource *edges = table == 1 ? out.lamp_edges.Get() : out.soft_edges.Get();
            ID3D12Resource *shade = table == 2 ? out.ao_shade.Get() : table ? out.lamp_shade.Get() : out.soft_shade.Get();
            ID3D12Resource *tiles = table == 1 ? out.lamp_tiles.Get() : out.soft_tiles.Get();
            D3D12_CPU_DESCRIPTOR_HANDLE at = into->GetCPUDescriptorHandleForHeapStart();
            ID3D12Resource *read[13] = {out.colour.Get(), out.depth.Get(), out.sun_term.Get(), out.sun_depth.Get(), shade,
                                        crossed, tiles, edges, out.lamp_term.Get(), out.lamp_crossed.Get(),
                                        out.lamp_edges.Get(), out.ao_crossed.Get(), out.shaft_raw.Get()};
            const DXGI_FORMAT read_format[13] = {DXGI_FORMAT(g.colour_format), DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM,
                                                 DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16_FLOAT,
                                                 DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R11G11B10_FLOAT,
                                                 DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R16G16_FLOAT,
                                                 DXGI_FORMAT_R16G16B16A16_FLOAT};
            for (unsigned i = 0; i < 13; ++i, at.ptr += srv_size_) {   // (t2 and t3: this view's slice; t12: the walks and the halos)
                D3D12_SHADER_RESOURCE_VIEW_DESC sv = i == 2 || i == 3 ? slice_view(read_format[i], view) : i == 12 ? slice_view(read_format[i], 0) : plain_view(read_format[i]);
                if (i == 12) sv.Texture2DArray.ArraySize = 2;
                dev_->CreateShaderResourceView(read[i], &sv, at);
            }
            ID3D12Resource *written[4] = {which == 3 ? out.trace_colour.Get() : out.sun_lit.Get(), crossed, tiles, edges};
            const DXGI_FORMAT written_format[4] = {which == 3 ? DXGI_FORMAT_R16G16B16A16_FLOAT : lit_format(g), DXGI_FORMAT_R16G16_FLOAT,
                                                   DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_UINT};
            D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
            uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            for (unsigned i = 0; i < 4; ++i, at.ptr += srv_size_) {
                uv.Format = written_format[i];
                dev_->CreateUnorderedAccessView(written[i], nullptr, &uv, at);
            }
        }
        // Our own grain remover's pictures and table, where path tracing runs before FSR (all or none); or, for ray tracing's
        // reflections (GenerationMirrors, no path tracing), the mirror light's alone and the normal the reflection pass
        // writes beside it (the matte light's history and moments, and AMD's view distance, none: views of nothing).
        const bool mirror_light_only = !(g.before & 2) && (g.before & GenerationMirrors) && clean_pso_[5] && out.sun_lit &&
                                       out.sun_views.first != UINT32_MAX;
        if (mirror_light_only && FAILED(make_picture(dev_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, g.render_width, g.render_height,
                                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS, out.trace_normal)))
            out.trace_normal.Reset();
        if ((out.trace_colour && clean_pso_[3] && (g.before & 2) && generation_upscaler(g) == UpscalerFsr) || (mirror_light_only && out.trace_normal)) {
            const DXGI_FORMAT kept[14] = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16_FLOAT,
                                          DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                          DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_FLOAT,
                                          DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16_FLOAT,
                                          DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT};
            bool made = true;
            for (unsigned i = 0; i < 14 && made; ++i) {
                if ((i == 8 && !(g.before & GenerationRegen)) || (mirror_light_only && i < 4))   // (AMD's view distance: only where asked for)
                    continue;
                made = SUCCEEDED(make_picture(dev_.Get(), kept[i], g.render_width, g.render_height, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                              out.clean[i]));
            }
            if (made)
                made = SUCCEEDED(make_table(dev_.Get(), 24, out.clean_heap));
            if (made) {
                D3D12_CPU_DESCRIPTOR_HANDLE at = out.clean_heap->GetCPUDescriptorHandleForHeapStart();
                ID3D12Resource *read[9] = {out.trace_under.Get(), out.trace_colour.Get(), out.trace_albedo.Get(), out.trace_specular.Get(),
                                           out.trace_normal.Get(), out.depth.Get(), out.motion.Get(), out.colour.Get(), out.before.Get()};
                const DXGI_FORMAT read_format[9] = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM,
                                                    DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_FLOAT,
                                                    DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT(g.colour_format), DXGI_FORMAT(g.colour_format)};
                for (unsigned i = 0; i < 9; ++i, at.ptr += srv_size_) {
                    const D3D12_SHADER_RESOURCE_VIEW_DESC sv = plain_view(read_format[i]);
                    dev_->CreateShaderResourceView(read[i], &sv, at);
                }
                D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
                uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                // look_clean.hlsl's u0 to u14: the history (the matte light's two, the mirror light's two), the moments
                // the same way, the surfaces, the smoothing's two, the picture (-1), AMD's view distance (or none), the
                // mirror light.
                const int order[15] = {0, 1, 9, 10, 2, 3, 11, 12, 4, 5, 6, 7, -1, 8, 13};
                for (unsigned i = 0; i < 15; ++i, at.ptr += srv_size_) {
                    uv.Format = order[i] < 0 ? lit_format(g) : kept[order[i]];   // (the picture: float in an HDR world)
                    dev_->CreateUnorderedAccessView(order[i] < 0 ? out.sun_lit.Get() : out.clean[order[i]].Get(), nullptr, &uv, at);   // (none made: a view of nothing)
                }
            } else {
                for (auto &c : out.clean)
                    c.Reset();
                out.clean_heap.Reset();
            }
        }
        if (out.sun_views.first != UINT32_MAX) {
            D3D12_CPU_DESCRIPTOR_HANDLE h = scene_.heap()->GetCPUDescriptorHandleForHeapStart();
            h.ptr += SIZE_T(out.sun_views.first + kTraceTable) * srv_size_;
            // (the seventh: our own grain remover's mirror light, always in unordered access; without the grain remover,
            // an empty view: the write goes nowhere)
            ID3D12Resource *traced[7] = {out.trace_colour.Get(), out.trace_albedo.Get(), out.trace_normal.Get(), out.trace_specular.Get(),
                                         out.trace_far.Get(), out.trace_under.Get(), out.clean[13].Get()};
            D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
            uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            for (unsigned i = 0; i < 7; ++i, h.ptr += srv_size_) {
                uv.Format = i == 4 ? DXGI_FORMAT_R16_FLOAT : i == 1 || i == 3 ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R16G16B16A16_FLOAT;
                dev_->CreateUnorderedAccessView(traced[i], nullptr, &uv, h);   // (those not made: views of nothing)
            }
            const D3D12_SHADER_RESOURCE_VIEW_DESC sv = plain_view(DXGI_FORMAT(g.colour_format));
            dev_->CreateShaderResourceView(out.before.Get(), &sv, h);
            h.ptr += srv_size_;
            const D3D12_SHADER_RESOURCE_VIEW_DESC pv = slice_view(DXGI_FORMAT_R8G8B8A8_UNORM, view);   // (this view's slice)
            dev_->CreateShaderResourceView(out.paint.Get(), &pv, h);
            h.ptr += srv_size_;
            D3D12_SHADER_RESOURCE_VIEW_DESC cube{};   // (a null view without it: traced_job.x's bit 10 says)
            cube.Format = DXGI_FORMAT(g.colour_format);
            cube.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
            cube.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            cube.TextureCube.MipLevels = 1;
            dev_->CreateShaderResourceView(out.sky.Get(), &cube, h);
            h.ptr += srv_size_;
            const D3D12_SHADER_RESOURCE_VIEW_DESC shade = plain_view(DXGI_FORMAT_R16G16_FLOAT);   // (a null view without it)
            dev_->CreateShaderResourceView(out.soft_shade.Get(), &shade, h);
        }
        if (out.sun_views.first == UINT32_MAX)
            out.sun_lit.Reset();
        else   // the ray passes' three tables (kSunTable, kLampTable, kAoTable): each its own `shade` and `tiles`
            for (const uint32_t table : {kSunTable, kLampTable, kAoTable}) {
                ID3D12Resource *shade = table == kAoTable ? out.ao_shade.Get() : table == kLampTable ? out.lamp_shade.Get() : out.soft_shade.Get();
                ID3D12Resource *tiles = table == kLampTable ? out.lamp_tiles.Get() : out.soft_tiles.Get();
                const auto entry = [&](uint32_t k) {
                    D3D12_CPU_DESCRIPTOR_HANDLE h = scene_.heap()->GetCPUDescriptorHandleForHeapStart();
                    h.ptr += SIZE_T(out.sun_views.first + table + k) * srv_size_;
                    return h;
                };
                ID3D12Resource *inputs[4] = {out.colour.Get(), out.depth.Get(), out.sun_term.Get(), out.sun_depth.Get()};
                const DXGI_FORMAT formats[4] = {DXGI_FORMAT(g.colour_format), DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM,
                                                DXGI_FORMAT_R32_FLOAT};
                for (unsigned i = 0; i < 4; ++i) {   // (the sun pass's own inputs: this view's slice)
                    const D3D12_SHADER_RESOURCE_VIEW_DESC sv = i < 2 ? plain_view(formats[i]) : slice_view(formats[i], view);
                    dev_->CreateShaderResourceView(inputs[i], &sv, entry(i));
                }
                D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
                uv.Format = lit_format(g);
                uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                dev_->CreateUnorderedAccessView(out.sun_lit.Get(), nullptr, &uv, entry(4));
                const D3D12_SHADER_RESOURCE_VIEW_DESC surface = slice_view(DXGI_FORMAT_R32G32_UINT, view);
                dev_->CreateShaderResourceView(out.sun_surface.Get(), &surface, entry(5));
                if (shade) {   // soft edges: the hard shadow and the tiles' bits, as the pass writes them
                    uv.Format = DXGI_FORMAT_R16G16_FLOAT;
                    dev_->CreateUnorderedAccessView(shade, nullptr, &uv, entry(6));
                    uv.Format = DXGI_FORMAT_R32_UINT;
                    dev_->CreateUnorderedAccessView(tiles, nullptr, &uv, entry(7));
                }
                // t8, the table's ninth: the lamp surface (a null view without it; the `lamps` program then never runs)
                dev_->CreateShaderResourceView(out.sun_lamps.Get(), &surface, entry(8));
                if (out.lamp_term) {   // u4, the table's tenth: the lamps' whole light (soft lamp shadows)
                    uv.Format = DXGI_FORMAT_R11G11B10_FLOAT;
                    dev_->CreateUnorderedAccessView(out.lamp_term.Get(), nullptr, &uv, entry(9));
                }
                if (out.shaft_raw) {   // u5, the table's eleventh: light shafts' walks and the lamps' halos (two pictures)
                    D3D12_UNORDERED_ACCESS_VIEW_DESC both{};
                    both.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                    both.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
                    both.Texture2DArray.ArraySize = 2;
                    dev_->CreateUnorderedAccessView(out.shaft_raw.Get(), nullptr, &both, entry(10));
                }
                // t9, the table's twelfth: each pixel's own colour as layered (a null view without it: lamp_set.z says)
                const D3D12_SHADER_RESOURCE_VIEW_DESC paint = slice_view(DXGI_FORMAT_R8G8B8A8_UNORM, view);   // (this view's slice)
                dev_->CreateShaderResourceView(out.paint.Get(), &paint, entry(11));
            }
    }
#endif
    if (SUCCEEDED(hr))
        hr = make_table(dev_.Get(), kHeapSize, out.heap);
    if (SUCCEEDED(hr)) {
        D3D12_CPU_DESCRIPTOR_HANDLE at = out.heap->GetCPUDescriptorHandleForHeapStart();
        D3D12_SHADER_RESOURCE_VIEW_DESC sv = plain_view(DXGI_FORMAT(g.colour_format));
        dev_->CreateShaderResourceView(out.colour.Get(), &sv, at);
        at.ptr += srv_size_;
        sv.Format = DXGI_FORMAT(g.result_format);
        dev_->CreateShaderResourceView(out.sr_out.Get(), &sv, at);   // DLSS's output, or an empty view
        at.ptr += srv_size_;
        sv.Format = lit_format(g);   // the sun pass's picture, or an empty view
        dev_->CreateShaderResourceView(out.sun_lit.Get(), &sv, at);
        at.ptr += srv_size_;
        D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
        uv.Format = DXGI_FORMAT(g.result_format);
        uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        dev_->CreateUnorderedAccessView(out.result.Get(), nullptr, &uv, at);
    }
    // One warm-up dispatch (not counted as a job), waited for here, so no first-time cost lands inside a hand-off.
    // E_ABORT: the owner ended meanwhile.
    if (SUCCEEDED(hr) && !record(out, nullptr, g.render_width, g.render_height, false))
        hr = E_ABORT;
    if (SUCCEEDED(hr) && !wait_own(out.last_use))
        hr = E_ABORT;
    if (SUCCEEDED(hr) && g.dlss) {
        if (out.sr_out)
            open_sr(g, view);
        else {   // no memory for its output: the copy, reported
            InterlockedExchange(&c_->sr_result, LONG(sr_hr));
            InterlockedExchange(&c_->sr_state, PartFailed);
        }
    }
#ifdef XI12_NGX
    // DLSS 5 asked for on these pictures: made for them now, before the generation is acknowledged; not asked for: its
    // feature goes (its video memory with it).
    if (SUCCEEDED(hr) && (g.before & GenerationNr) && !view && g.views != 2 && nr_pso_[2]) {
        uint32_t mw = 0, mh = 0;
        nr_model_size(g, mw, mh);
        const auto make = [&](DXGI_FORMAT format, uint32_t w, uint32_t h, bool written, ComPtr<ID3D12Resource> &made) {
            D3D12_RESOURCE_DESC d{};
            d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            d.Width = w, d.Height = h;
            d.DepthOrArraySize = d.MipLevels = 1;
            d.Format = format;
            d.SampleDesc.Count = 1;
            d.Flags = written ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
            const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
            return SUCCEEDED(dev_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, written ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS :
                                                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&made)));
        };
        const DXGI_FORMAT format = DXGI_FORMAT(g.result_format);
        // (its own input picture where its model is smaller, and in HDR, where `down` squeezes ours under 1 for it)
        const bool smaller = mw != g.result_width || mh != g.result_height || (g.before & GenerationHdr);
        if (make(format, g.result_width, g.result_height, false, out.nr_in) && make(format, mw, mh, true, out.nr_out) &&
            (!(g.before & GenerationNrPasses) || make(format, mw, mh, true, out.nr_more)) &&
            (!smaller || make(format, mw, mh, true, out.nr_small)) && make(DXGI_FORMAT_R16_FLOAT, (mw + 7) / 8, (mh + 7) / 8, true, out.nr_broad) &&
            SUCCEEDED(make_table(dev_.Get(), kNrViews + kNrWrites, out.nr_heap))) {
            D3D12_CPU_DESCRIPTOR_HANDLE at = out.nr_heap->GetCPUDescriptorHandleForHeapStart();
            const auto read = [&](ID3D12Resource *r, DXGI_FORMAT f, bool slices = false) {   // (null: an empty view of that kind)
                D3D12_SHADER_RESOURCE_VIEW_DESC v = plain_view(f);
                if (slices)
                    v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY, v.Texture2DArray.MipLevels = 1, v.Texture2DArray.ArraySize = 1;
                dev_->CreateShaderResourceView(r, &v, at);
                at.ptr += srv_size_;
            };
            read(out.nr_in.Get(), format);
            read(out.nr_out.Get(), format);
            read(smaller ? out.nr_small.Get() : out.nr_in.Get(), format);
            read(out.depth.Get(), DXGI_FORMAT_R32_FLOAT);
            read(out.effects.Get(), DXGI_FORMAT_R8_UNORM);
            read(out.sun_depth.Get(), DXGI_FORMAT_R32_FLOAT, true);
            read(out.sun_surface.Get(), DXGI_FORMAT_R32G32_UINT, true);
            read(out.nr_broad.Get(), DXGI_FORMAT_R16_FLOAT);
            ID3D12Resource *const writes[kNrWrites] = {out.result.Get(), out.nr_small.Get(), out.nr_broad.Get()};
            const DXGI_FORMAT formats[kNrWrites] = {format, format, DXGI_FORMAT_R16_FLOAT};
            for (unsigned i = 0; i < kNrWrites; ++i) {
                D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
                u.Format = formats[i];
                u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                dev_->CreateUnorderedAccessView(writes[i], nullptr, &u, at);
                at.ptr += srv_size_;
            }
        } else   // (no memory for them: no DLSS 5 here, reported below)
            out.nr_in.Reset(), out.nr_out.Reset(), out.nr_small.Reset(), out.nr_broad.Reset(), out.nr_more.Reset(), out.nr_heap.Reset();
    }
    if (SUCCEEDED(hr) && !view) {
        if (out.nr_heap)
            open_nr(g);
        else if ((g.before & GenerationNr) && g.views != 2) {   // no memory for its pictures, or its passes were not made: our picture, reported
            InterlockedExchange(&c_->nr_result, LONG(E_OUTOFMEMORY));
            InterlockedExchange(&c_->nr_state, PartFailed);
        } else if (nr_.ready()) {
            if (!wait_own(fence_value_))
                return E_ABORT;
            nr_.release();
            nr_missed_ = true;
            InterlockedExchange(&c_->nr_state, PartOff);
            if (log())
                fprintf(log_, "nr: DLSS 5 let go (not asked for on these pictures)\n"), fflush(log_);
        } else
            InterlockedExchange(&c_->nr_state, PartOff);
    }
    // Path tracing wanted on these pictures (Generation::before): Ray Reconstruction made for them now (each view its own),
    // before the generation is acknowledged; not wanted: its feature goes (its video memory with it).
    if (SUCCEEDED(hr) && view < 2) {
        if ((g.before & 2) && generation_upscaler(g) != UpscalerFsr && out.trace_colour && out.sr_out)
            open_rr(g, (g.before >> 4) & 3, view);
        else if (rr_[view].ready()) {
            if (!wait_own(fence_value_))
                return E_ABORT;
            rr_[view].release();
            rr_missed_[view] = true;
            InterlockedExchange(&c_->traced_state, PartOff);
            if (log())
                fprintf(log_, "rr: Ray Reconstruction let go (path tracing is off on these pictures, or FSR upscales them)\n"), fflush(log_);
        } else if ((g.before & 2) && generation_upscaler(g) != UpscalerFsr) {   // (today's light: the renderer is told)
            InterlockedExchange(&c_->traced_result, LONG(E_OUTOFMEMORY));
            InterlockedExchange(&c_->traced_state, PartFailed);
            if (log())
                fprintf(log_, "rr: not made: these pictures have no room for path tracing's own\n"), fflush(log_);
        }
    }
#endif
#ifdef XI12_SUN
    // Path tracing before FSR: our own grain remover, its pictures made above (the renderer's state, as Ray
    // Reconstruction's).
    if (SUCCEEDED(hr) && view < 2 && (g.before & 2) && generation_upscaler(g) == UpscalerFsr) {
        InterlockedExchange(&c_->traced_result, out.clean_heap ? 0 : LONG(E_OUTOFMEMORY));
        InterlockedExchange(&c_->traced_state, out.clean_heap ? PartReady : PartFailed);
        if (log())
            fprintf(log_, "traced: our own grain remover %s%s, %ux%u, then FSR to %ux%u\n",
                    out.clean_heap ? "made" : !clean_pso_[3] ? "unavailable on this card" : !out.trace_colour ? "not made: no path tracing pictures here" : "not made: no room for its pictures",
                    g.views == 2 ? (view ? " for the right eye" : " for the left eye") : "", g.render_width, g.render_height,
                    g.result_width, g.result_height),
                fflush(log_);
    }
#ifdef XI12_FFX_REGEN
    // AMD's Ray Regeneration asked for on these pictures: made now (else our own grain remover); not asked for: it goes.
    if (SUCCEEDED(hr) && view < 2) {
        if ((g.before & 2) && (g.before & GenerationRegen) && generation_upscaler(g) == UpscalerFsr && out.clean_heap)
            open_regen(g, out, view);
        else if (regen_[view].ready()) {
            if (!wait_own(fence_value_))
                return E_ABORT;
            regen_[view].release();
            InterlockedExchange(&c_->regen_state, PartOff);
            if (log())
                fprintf(log_, "regen: AMD's Ray Regeneration let go (not asked for on these pictures)\n"), fflush(log_);
        } else if (!(g.before & GenerationRegen))
            InterlockedExchange(&c_->regen_state, PartOff);
    }
#else
    if (SUCCEEDED(hr) && (g.before & GenerationRegen))
        InterlockedExchange(&c_->regen_state, PartFailed);   // (built without AMD's denoiser header)
#endif
#endif
#ifdef XI12_NGX
    // Frame generation asked for on these pictures: made for them now, before the generation is acknowledged; not
    // asked for: its feature goes (its video memory with it).
    if (SUCCEEDED(hr) && !view) {
        if (out.between)
            open_fg(g);
        else if (fg_in_ && fg_in_->ready()) {
            if (!wait_own(fence_value_))
                return E_ABORT;
            fg_in_->release();
            InterlockedExchange(&c_->between_state, PartOff);
            if (log())
                fprintf(log_, "fg: frame generation let go (not asked for on these pictures)\n"), fflush(log_);
        }
        if ((g.before & GenerationBetween) && !out.between) {
            InterlockedExchange(&c_->between_result, LONG(E_INVALIDARG));
            InterlockedExchange(&c_->between_state, PartFailed);
        }
    }
#else
    if (SUCCEEDED(hr) && !view && (g.before & GenerationBetween)) {
        InterlockedExchange(&c_->between_result, LONG(0xBAD00001));   // FeatureNotSupported: built without the NGX SDK
        InterlockedExchange(&c_->between_state, PartFailed);
    }
#endif
    return hr;
}

// A new published generation: open, check, warm up, acknowledge. False: a failure the renderer must hear about.
bool Helper::generations() {
    const uint64_t published = read64(c_->published);
    if (published == seen_)
        return true;
    Generation g{};
    bool whole = false;
    for (int tries = 0; tries < 1000 && !whole; ++tries) {
        const LONG before = InterlockedCompareExchange(&c_->generation_sequence, 0, 0);
        if (before & 1) {
            YieldProcessor();
            continue;
        }
        std::memcpy(&g, const_cast<const Generation *>(&c_->generation), sizeof g);
        MemoryBarrier();
        whole = InterlockedCompareExchange(&c_->generation_sequence, 0, 0) == before;
    }
    if (!whole || g.number != published)
        return true;   // being rewritten: the next pass reads it
    // Answer every hand-off already written first: `written` is read after `published`, so it covers every slot that
    // can name an older generation, and none can name this one before it is acknowledged. So the opening below is
    // never counted by the renderer's stall clock.
    serve_written();
    // The parts these pictures ask for that are not open yet, now, before they are acknowledged (no hand-off waits on it).
#ifdef XI12_SUN
    open_parts(g.sun != 0, (g.before & GenerationBounce) != 0, (g.before & (2 | GenerationMirrors)) != 0, (g.before & GenerationViews) != 0);
    if (between_pq(g.before) && !pq_tried_)
        open_pq();
#endif
#ifdef XI12_NGX
    if ((g.before & GenerationNr) && !nr_tried_)
        open_nr_programs();
#endif
    Opened opened;
    HRESULT hr = open_generation(g, opened);
    // VR: the right eye's own set, opened the same way (its own DLSS feature); the pair is acknowledged together.
    if (SUCCEEDED(hr) && g.views == 2) {
        opened.right = std::make_unique<Opened>();
        hr = open_generation(g, *opened.right, 1);
    }
    seen_ = published;
#ifdef XI12_SUN
    if (FAILED(hr)) {
        scene_.give_back(opened.sun_views);
        if (opened.right)
            scene_.give_back(opened.right->sun_views);
    }
#endif
    if (hr == E_ABORT)
        return true;   // the owner ended: the loop ends
    if (FAILED(hr)) {
        if (read64(c_->published) != published)
            return true;   // a newer one is already published: skip this one
        InterlockedExchange(&c_->error, hr);
        return false;
    }
    // Slots written before this generation was published may still name an older one.
    const uint64_t written = read64(c_->written);
    for (Opened &old : open_)
        if (!old.superseded) {
            old.superseded = true;
            old.retire_n = written;
        }
    open_.push_back(std::move(opened));
    write64(c_->acknowledged, g.number);
    if (log())   // (with the renderer's own lines, says which side holds new pictures back)
        fprintf(log_, "pictures: generation %llu (0x%08X) acknowledged\n", (unsigned long long)g.number, g.before), fflush(log_);
    return true;
}

bool Helper::read_slot(uint64_t n, Slot &out) {
    const Slot &s = c_->slots[n % slot_count];
    for (int tries = 0; tries < 1000; ++tries) {
        const LONG before = InterlockedCompareExchange(const_cast<volatile LONG *>(&s.sequence), 0, 0);
        if (before & 1) {
            YieldProcessor();
            continue;
        }
        std::memcpy(&out, &s, sizeof out);
        MemoryBarrier();
        if (InterlockedCompareExchange(const_cast<volatile LONG *>(&s.sequence), 0, 0) == before)
            return out.n == n;
    }
    return false;
}

// Every n is answered, in order: an unservable slot still gets Wait(inputs, n) and Signal(done, n), with no work.
void Helper::serve(uint64_t n) {
    Slot slot{};
    Opened *g = nullptr;
    if (read_slot(n, slot) && slot.mode != ModeOff)
        for (Opened &o : open_)
            if (o.desc.number == slot.generation)
                g = &o;
    queue_->Wait(inputs_.Get(), n);
    if (g) {
        const uint32_t width = slot.render_width < g->desc.render_width ? slot.render_width : g->desc.render_width;
        const uint32_t height = slot.render_height < g->desc.render_height ? slot.render_height : g->desc.render_height;
        record(*g, &slot, width, height, true);
    }
    queue_->Signal(done_.Get(), n);
#ifdef XI12_NGX
    if (fg_job_.g)
        between_job();
#endif
    queue_->Signal(between_done_.Get(), n);
    served_ = n;
    if (times_ && n % 30 == 0)   // (after the answer is queued: the renderer's queue never waits on this)
        time_poll();
}

void Helper::serve_written() {
    if (InterlockedCompareExchange(&c_->test_hold, 0, 0))
        return;
    for (const uint64_t written = read64(c_->written); served_ < written;)
        serve(served_ + 1);
}

// One job on the next ring slot, submitted on our queue (after any Wait already queued): DLSS when the slot asks for it
// and it is ready for this generation (its output is then the base picture), and the base copied (with the mark in
// ModeMark). `width` x `height`: the game's picture as drawn (its motion and depth the same). The job always writes the
// whole result: DLSS's output, or the game's picture (enlarged when the result is bigger). A null slot is the
// warm-up copy. In the sun check view, when the sun pass ran, its classes are the base and DLSS does not
// run, whatever the slot asks.
bool Helper::record(Opened &g, const Slot *slot, uint32_t width, uint32_t height, bool timed) {
    const unsigned r = ring_++ % kRing;
    if (!wait_own(ring_value_[r]))
        return false;
    collect(r);
    ID3D12GraphicsCommandList2 *list = list_[r].Get();
    alloc_[r]->Reset();
    list->Reset(alloc_[r].Get(), pso_.Get());
    list->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, r * time_stride_ + TimeJobBegin);
    // VR: the right eye too, when the slot serves it and this generation has its set (Generation::views 2).
    Opened *right = slot && slot->right.present && g.right ? g.right.get() : nullptr;
    time_marked_[r] = 0, time_pending_ = kNoPoint, time_n_[r] = slot ? slot->n : 0, time_eyes_[r] = right ? 2 : 1;
    D3D12_RESOURCE_BARRIER b[8]{};
    const unsigned barriers = right ? 8 : 4;
    for (unsigned i = 0; i < barriers; ++i) {
        Opened &o = i < 4 ? g : *right;
        ID3D12Resource *inputs[4] = {o.colour.Get(), o.motion.Get(), o.depth.Get(), o.result.Get()};
        b[i] = transition(inputs[i % 4], D3D12_RESOURCE_STATE_COMMON,
                          i % 4 < 3 ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    list->ResourceBarrier(barriers, b);
    mark(list, r, TimeStart);
    // Bounce light's meters first (their own pictures; nothing of this picture), once a job; then each view's picture.
    bool bounce_done = false;
#ifdef XI12_SUN
    // the job's bodies, once for both eyes (their positions were copied before this hand-off's inputs), built ahead
    // of the meters, which never trace them: only barriers on the bodies' own structures follow the build, so the meters'
    // dispatch need not wait for it.
    job_bodies_ = 0;
    if (slot && sun_pso_ && !slot->sun_maps && g.sun_lit && list4_[r]) {
        mark(list, r, TimeBodiesBegin, false);
        job_bodies_ = bodies_.build(list4_[r].Get(), *slot, r, mapping_, log());
        mark(list, r, TimeBodiesEnd);   // (its last command is a barrier)
    }
    // The job's lamps, once for both eyes (after the bodies: a lamp's own body by its number in their structure): at the
    // larger of the two eyes' dials (each eye's own pass still gates by its own), their soft shadows only where every
    // served set has the filter's pictures (the block is shared).
    if (slot && right && slot->right.lamp_direct > slot->lamp_direct) {
        Slot both = *slot;
        both.lamp_direct = slot->right.lamp_direct;
        fill_lamps(both);
    } else if (slot)
        fill_lamps(*slot);
    lamp_soft_job_ = !right || (g.lamp_soft_heap && right->lamp_soft_heap);
    // The job's shadow maps, once for both eyes, where they stand in for rays (sun_pass's choice); the scene keeps the
    // placements for them from its next frames while a slot asks.
    job_maps_ = 0;
    if (slot && map_sun_pso_ && g.sun_lit && slot->sun && (!sun_pso_ || slot->sun_maps)) {
        maps_asked_ = GetTickCount64();
        const HRESULT hr = maps_.ready() ? S_OK : maps_.open(dev_.Get(), scene_);
        if (SUCCEEDED(hr))
            job_maps_ = maps_.draw(list, *slot, r, mapping_, log());
        else {
            map_sun_pso_.Reset();
            map_shaft_pso_.Reset();
            InterlockedAnd(&c_->sun_features, ~LONG(SunMaps | MapShafts));
            if (log())
                fprintf(log_, "sun: shadow maps unavailable (0x%08X); using ray tracing\n", unsigned(hr)), fflush(log_);
        }
    }
    if (slot)
        scene_.want_maps(map_sun_pso_ && (!sun_pso_ || slot->sun_maps));
    const auto meters = std::make_tuple(bounce_epoch_, bounce_spacing_, bounce_lit_, bounce_wiped_, bounce_arrived_, bounce_turn_,
                                        bounce_casters_, bounce_settle_);   // (put back for a retry below)
    bounce_done = slot && slot->bounce && bounce_pass(list, *slot, r);
#endif
    bool sr_wanted = false, sr_done = false, viewed = false, sun_done = false;
#ifdef XI12_NGX
    nr_done_ = false;
#endif
    view_job(list, g, slot, width, height, r, bounce_done, sr_wanted, sr_done, viewed, sun_done);
    bool right_sr_wanted = false, right_sr_done = false, right_viewed = false, right_sun_done = false;
    if (right) {   // the right eye: the same slot with its own camera and what was filled for it
        Slot eye = *slot;
        const auto &e = slot->right;
        std::memcpy(eye.view, e.view, sizeof eye.view);
        std::memcpy(eye.projection, e.projection, sizeof eye.projection);
        std::memcpy(eye.previous_view, e.previous_view, sizeof eye.previous_view);
        std::memcpy(eye.previous_projection, e.previous_projection, sizeof eye.previous_projection);
        std::memcpy(eye.jitter, e.jitter, sizeof eye.jitter);
        std::memcpy(eye.sun_jitter, e.sun_jitter, sizeof eye.sun_jitter);
        eye.reset = e.reset;
        eye.motion_valid = e.motion_valid;
        eye.sun = e.sun;
        eye.sun_own = e.sun_own;
        eye.lamp_direct = e.lamp_direct;
        view_job(list, *right, &eye, width, height, r, bounce_done, right_sr_wanted, right_sr_done, right_viewed,
                 right_sun_done);
    }
#ifdef XI12_NGX
    if (slot && !right && slot->between && g.between)   // frame generation, on the flat view's finished result (after this list)
        between_take(g, *slot, r);
#endif
    for (unsigned i = 0; i < barriers; ++i)
        std::swap(b[i].Transition.StateBefore, b[i].Transition.StateAfter);
    list->ResourceBarrier(barriers, b);
    stamp(list, r);
    list->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, r * time_stride_ + TimeJobEnd);
    if (times_) {   // every point not marked this job is ended too (after the job's end), so one resolve reads none unended
        bool marked[kTimePoints]{};
        for (unsigned i = 0; i < time_marked_[r]; ++i)
            marked[time_order_[r][i]] = true;
        for (unsigned p = TimeStart; p < kTimePoints; ++p)
            if (!marked[p])
                list->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, r * time_stride_ + p);
    }
    list->ResolveQueryData(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, r * time_stride_, time_stride_, readback_.Get(),
                           r * time_stride_ * sizeof(uint64_t));
    if (const HRESULT closed = list->Close(); FAILED(closed)) {
#ifdef XI12_NGX
        fg_job_.count = 0;   // (no evaluate after a job that did not run: the skip buffer says so)
#endif
#ifdef XI12_NGX
        const bool nr_done = nr_done_;
        nr_missed_ = nr_missed_ || nr_done;
#else
        const bool nr_done = false;
#endif
        if (sr_done || right_sr_done || nr_done) {   // NVIDIA's evaluate left the list unusable: this job again as the copy, next ring slot
            sr_missed_[0] = sr_missed_[0] || sr_wanted;
            sr_missed_[1] = sr_missed_[1] || right_sr_wanted;
            if (sr_done || right_sr_done)
                sr_frame(false, unsigned(closed));
#ifdef XI12_NGX
            fg_missed_ = true;
            if (nr_done) {   // (whichever evaluate spoiled the list, DLSS 5's did not run: the next frame tries it again)
                InterlockedExchange(&c_->nr_result, LONG(closed));
                InterlockedExchange(&c_->nr_state, PartStalled);
            }
#endif
#ifdef XI12_SUN
            // The spoiled list's meters never ran: the copy measures the same rows, not the next ones.
            std::tie(bounce_epoch_, bounce_spacing_, bounce_lit_, bounce_wiped_, bounce_arrived_, bounce_turn_, bounce_casters_,
                     bounce_settle_) = meters;
#endif
            Slot copy = *slot;
            copy.mode = ModeCopy;
            copy.sr = 0;
            copy.between = 0;
            copy.nr = 0;
            return record(g, &copy, width, height, timed);
        }
        return false;
    }
    ID3D12CommandList *lists[] = {list};
    queue_->ExecuteCommandLists(1, lists);
    if (sr_wanted)
        sr_missed_[0] = !sr_done;
    if (right_sr_wanted)
        sr_missed_[1] = !right_sr_done;
    ring_value_[r] = ++fence_value_;
    queue_->Signal(fence_.Get(), fence_value_);
    g.last_use = fence_value_;
    if (g.right)
        g.right->last_use = fence_value_;
#ifdef XI12_SUN
    if (job_maps_)
        maps_last_use_ = fence_value_;
#endif
    timed_[r] = timed;
    if (slot) {
        viewed_before_[0] = viewed;
        if (right)
            viewed_before_[1] = right_viewed;
    }
#ifdef XI12_SUN
    sun_traced_[r] = uint8_t((sun_done ? 1 : 0) | (right_sun_done ? 2 : 0));
    sun_viewed_[r] = (viewed || right_viewed) && slot->sun_view == 1;   // the check view's classes (not the other views)
    sun_ruled_[r] = (sun_done || right_sun_done) && !slot->sun_own && slot->sun_turned > 0.f;
#endif
    return true;
}

// One view's picture inside a job: the sun's shadows (before DLSS), the game's picture with them taken off, at the
// picture's size; then a bounce check view over it, when one is asked for; DLSS when the slot asks for it and it is ready
// for this generation (its output is then the base picture), and the base copied (with the mark in ModeMark).
void Helper::view_job(ID3D12GraphicsCommandList2 *list, Opened &g, const Slot *slot, uint32_t width, uint32_t height, unsigned r,
                      bool bounce_done, bool &sr_wanted, bool &sr_done, bool &viewed, bool &sun_done) {
    const uint32_t mode = slot ? slot->mode : ModeCopy;
    const unsigned v = g.view & 1, eye = TimeEye + v * kEyePoints;
    sun_done = false;
    bool bounce_viewed = false;
    bool traced = false;
    bool cleaned = false;   // path tracing's picture made by our own grain remover (FSR then upscales it as the game's)
#ifdef XI12_SUN
    // Path tracing (the flat view or each eye, no check view): its own pass in the sun pass's place, where this view's Ray
    // Reconstruction (or, before FSR, our own grain remover and FSR) is ready for these pictures and the job's meters ran;
    // else today's light.
    const bool fsr = generation_upscaler(g.desc) == UpscalerFsr;
    const bool asked = slot && slot->traced && !slot->sun_view && !slot->bounce_view && bounce_done && slot->sr && slot->sun &&
                       g.desc.sun && g.sr_out;
    if (slot && slot->traced && fsr) {
        Upscaler *up = up_[v];
        if (asked && g.clean_heap && up && up->fits(g.desc)) {
            traced = traced_pass(list, g, *slot, width, height, r);
            cleaned = traced && clean_pass(list, g, *slot, slot->reset != 0 || viewed_before_[v] || clean_missed_[v]);
            if (cleaned)   // ground mist and light shafts over its picture, before FSR (as the sun pass's `compose` does)
                traced_air(list, g, *slot, width, height, r, g.soft_heap.Get(), g.sun_lit.Get());
            traced = cleaned;   // (traced but not filtered: today's light this frame, never Ray Reconstruction's branch)
        } else
            traced_said(!g.clean_heap ? "waiting: our own grain remover is not made for these pictures" :
                        !up || !up->fits(g.desc) ? "waiting: FSR is not made for these pictures" :
                        !bounce_done ? "waiting: the light meters did not run" : "waiting: a check view, or no FSR or sun in this job", *slot);
    }
    clean_missed_[v] = !cleaned;
#ifdef XI12_NGX
    Rr &rr = rr_[v];
    if (!fsr && asked && rr.ready() && rr.mode() == g.desc.dlss && rr.render_width() == g.desc.render_width &&
        rr.render_height() == g.desc.render_height && rr.output_width() == g.desc.result_width &&
        rr.output_height() == g.desc.result_height) {
        traced = traced_pass(list, g, *slot, width, height, r);
        if (traced)   // ground mist and light shafts over the traced picture, after the game's effects, before Ray Reconstruction
            traced_air(list, g, *slot, width, height, r, g.air_heap.Get(), g.trace_colour.Get());
    }
    else if (!fsr && slot && slot->traced)
        traced_said(!rr.ready() ? "waiting: Ray Reconstruction is not made for these pictures" : !bounce_done ? "waiting: the light meters did not run" :
                    "waiting: a check view, or no DLSS or sun in this job", *slot);
#endif
    if (!traced && slot && slot->sun && g.desc.sun) {
        // Ray tracing's reflections (Slot::water and surface shine: look_helper.inl sends them where they are wanted) over the sun pass's
        // picture, under the air, which traced_air then lays on as path tracing's.
        const char *why = !(slot->water > 0.f || slot->traced_set[TracedShine] > 0.f) ? "off" : slot->sun_maps ? "not under shadow maps" : slot->sun_view || slot->bounce_view ?
                          "not in a check view" : !bounce_done ? "waiting: the light meters did not run" : !g.soft_heap ? "waiting: no table for the air" : "on";
        if (strcmp(why, mirror_why_) && (mirror_why_ = why, log()))
            fprintf(log_, "mirrors: %s (hand-off %llu)\n", why, static_cast<unsigned long long>(slot->n)), fflush(log_);
        const bool mirrors = !strcmp(why, "on");
        sun_done = sun_pass(list, g, *slot, width, height, r, !mirrors);
        bool smoothed = false;
        if (sun_done && mirrors) {
            // (their light smoothed by our own grain remover where its pictures are made: GenerationMirrors)
            const bool apart = g.clean_heap && g.trace_normal && clean_pso_[5] && slot->projection[14] != 0;
            const unsigned eye = TimeEye + (g.view & 1) * kEyePoints;   // this eye's timestamps (each pass ends with a barrier)
            if (mirror_pass(list, g, *slot, width, height, r, apart)) {
                mark(list, r, eye + EyeMirrors);
                if (apart && (smoothed = mirror_clean(list, g, *slot, slot->reset != 0 || viewed_before_[v] || mirror_missed_[v], r)))
                    mark(list, r, eye + EyeMirrorClean);
            }
            if (traced_air(list, g, *slot, width, height, r, g.soft_heap.Get(), g.sun_lit.Get()))
                mark(list, r, eye + EyeAir);
        }
        if (mirrors && int(smoothed) != mirror_smooth_said_ && (mirror_smooth_said_ = int(smoothed), log()))   // (one line at each change)
            fprintf(log_, "mirrors: %s (hand-off %llu)\n", smoothed ? "smoothed by our own grain remover" : "not smoothed: its pictures are not made for these",
                    static_cast<unsigned long long>(slot->n)), fflush(log_);
        mirror_missed_[v] = !smoothed;
    }
    if (sun_done && bounce_done && slot->bounce_view)
        bounce_viewed = bounce_view(list, g, *slot, width, height, r);
#else
    (void)bounce_done;
#endif
    ID3D12Resource *picture = sun_done || cleaned ? g.sun_lit.Get() : g.colour.Get();
    // the sun check view drawn, the pass's classes in the picture's place. DLSS stays off it (its history
    // must not blend the classes) and starts afresh at the next job after it, which it did not see. A slot in the view
    // whose sun pass did not run (the sun unavailable, or not traced this frame) is the picture as usual.
    // A view the pass drew (the check view; with our own light also sun only and no sun): no DLSS on it.
    viewed = bounce_viewed || (sun_done && (slot->sun_view == 1 || (slot->sun_own && (slot->sun_view == 2 || slot->sun_view == 3))));
    const bool fresh = viewed_before_[v];
    sr_wanted = slot && slot->sr && !viewed;
    sr_done = false;
    // DLSS, FSR or Ray Reconstruction straight into the result (unordered access for the whole job, record(); the
    // renderer only reads it) when the final pass would only copy its picture byte for byte: the copy mode (no mark), its
    // picture the result's size and format (sr_out is made as the result is). The final pass and DLSS's own picture are
    // then skipped.
    const bool direct = mode == ModeCopy;
    bool direct_done = false;
    bool held = false;   // Ray Reconstruction refused this frame: its output still holds the last one, shown again
#ifdef XI12_NGX
    if (traced && !cleaned) {   // Ray Reconstruction on the traced picture, into the result or DLSS's own output
        D3D12_RESOURCE_BARRIER t = transition(g.sr_out.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (!direct)
            list->ResourceBarrier(1, &t);
        mark(list, r, eye + EyeDlssBegin);
        Rr::Inputs in{};
        in.colour = g.trace_colour.Get(), in.albedo = g.trace_albedo.Get(), in.specular = g.trace_specular.Get();
        in.normals = g.trace_normal.Get(), in.motion = g.motion.Get(), in.depth = g.depth.Get();
        in.output = direct ? g.result.Get() : g.sr_out.Get();
        in.reach = g.trace_far.Get();
        in.under = g.trace_under.Get();

        in.render_w = g.desc.render_width, in.render_h = g.desc.render_height;
        in.jitter_x = slot->jitter[0], in.jitter_y = slot->jitter[1];
        in.reset = slot->reset != 0 || rr_missed_[v] || fresh;
        in.view = slot->view, in.projection = slot->projection;
        sr_done = rr.evaluate(list, in);
        std::swap(t.Transition.StateBefore, t.Transition.StateAfter);
        if (direct)
            ended(eye + EyeDlssEnd);   // (stamped after the next barrier: the right eye's first, or the job's end)
        else {
            list->ResourceBarrier(1, &t);
            mark(list, r, eye + EyeDlssEnd);
        }
        if (!sr_done) {   // refused: this frame holds the last one, if that was Ray Reconstruction's; the next frame tries again
            traced_said("Ray Reconstruction refused an evaluate", *slot);
            InterlockedExchange(&c_->traced_result, LONG(rr.result()));
            // (only one frame: a second refusal in a row is the game's picture, never a frozen one; nor DLSS's own output
            // when the last picture went past it, straight into the result)
            held = !rr_missed_[v] && (direct || !rr_straight_[v]);
        } else
            rr_straight_[v] = direct;
        direct_done = direct && (sr_done || held);   // (held: the result itself still holds the last picture)
        rr_missed_[v] = !sr_done;
        sr_missed_[v] = true;   // (DLSS did not run: its history starts afresh when it next does)
        sr_wanted = false;      // (record's own account of DLSS)
    } else
        rr_missed_[v] = true;
#endif
    // DLSS or FSR, whichever these pictures were made for.
    if (Upscaler *up = up_[v]; (!traced || cleaned) && sr_wanted && g.sr_out && up && up->fits(g.desc)) {
        D3D12_RESOURCE_BARRIER t = transition(g.sr_out.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (!direct)
            list->ResourceBarrier(1, &t);
        mark(list, r, eye + EyeDlssBegin);
        // the effects mask, read by the upscaler
        D3D12_RESOURCE_BARRIER m = transition(g.effects.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (g.effects)
            list->ResourceBarrier(1, &m);
        Upscaler::Inputs in{picture, g.motion.Get(), g.depth.Get(), direct ? g.result.Get() : g.sr_out.Get(), g.effects.Get(),
                            g.desc.render_width, g.desc.render_height, slot->jitter[0], slot->jitter[1],
                            slot->reset != 0 || sr_missed_[v] || fresh, slot->projection};
        sr_done = up->evaluate(list, in);
        std::swap(m.Transition.StateBefore, m.Transition.StateAfter);
        if (g.effects)
            list->ResourceBarrier(1, &m);
        std::swap(t.Transition.StateBefore, t.Transition.StateAfter);
        if (direct)
            ended(eye + EyeDlssEnd);   // (stamped after the next barrier: the right eye's first, or the job's end)
        else {
            list->ResourceBarrier(1, &t);
            mark(list, r, eye + EyeDlssEnd);
        }
        sr_frame(sr_done, up->result());   // a refused evaluate gives this frame the copy; the next frame tries again
        direct_done = direct && sr_done;
    }
    if (direct_done) {   // (no final pass)
#ifdef XI12_NGX
        if (slot && !v && !viewed && !held)   // DLSS 5 on DLSS's own result (a held picture has it already)
            nr_job(list, g, *slot);
#endif
        return;
    }
    // With DLSS this frame the base picture is its output, at the result size.
    const bool up =g.desc.result_width != g.desc.render_width || g.desc.result_height != g.desc.render_height;
    const uint32_t out_w = sr_done || held || up ? g.desc.result_width : width, out_h = sr_done || held || up ? g.desc.result_height : height;
    {   // the base copied (with the mark)
        ID3D12DescriptorHeap *heaps[] = {g.heap.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(root_.Get());
        const uint32_t constants[6] = {mode | (sr_done || held ? kBaseDlss : sun_done ? kBaseSun : 0u), out_w, out_h, 0u, width, height};
        list->SetComputeRootDescriptorTable(1, g.heap->GetGPUDescriptorHandleForHeapStart());
        list->SetComputeRoot32BitConstants(0, 6, constants, 0);
        list->SetPipelineState(pso_.Get());
        list->Dispatch((out_w + 7) / 8, (out_h + 7) / 8, 1);
        ended(eye + EyeFinal);   // (stamped after the next barrier: the right eye's first, or the job's end)
    }
#ifdef XI12_NGX
    if (slot && !v && !viewed)   // DLSS 5 on the finished result (never on a check view)
        nr_job(list, g, *slot);
#endif
}

// Our own queue's work: waited for in slices, so the owner's end is still seen. A stop does not cut it short: the
// renderer stops us only once nothing is queued behind us, our jobs take microseconds, and objects still in use on our
// queue must not be freed.
bool Helper::wait_own(uint64_t value) {
    while (fence_->GetCompletedValue() < value) {
        if (WaitForSingleObject(owner_, 0) == WAIT_OBJECT_0)
            return false;
        fence_->SetEventOnCompletion(value, event_);
        WaitForSingleObject(event_, 100);
    }
    return true;
}

// The job time of the ring slot's last job, once it has run, and its sun pass's counts.
void Helper::collect(unsigned r) {
    if (fence_->GetCompletedValue() < ring_value_[r])
        return;
#ifdef XI12_SUN
    if (const unsigned eyes = sun_traced_[r]) {   // each eye's counts, a pass each (so a pass is still one view's)
        sun_traced_[r] = 0;
        const LONG64 passes = LONG64(eyes & 1) + LONG64(eyes >> 1);
        for (unsigned e = 0; e < 2; ++e) {
            if (!((eyes >> e) & 1))
                continue;
            const uint32_t *n = sun_counted_ + (2 * r + e) * kSunCounts / 4;
            InterlockedAdd64(&c_->sun_rays, LONG64(n[0]));
            InterlockedAdd64(&c_->sun_candidates, LONG64(n[1] | uint64_t(n[2]) << 32));
            InterlockedAdd64(&c_->sun_body_rays, LONG64(n[3]));
            if (sun_ruled_[r]) {   // what the turned faces' rule changed
                InterlockedAdd64(&c_->sun_turned_shadowed, LONG64(n[4]));
                InterlockedAdd64(&c_->sun_partial, LONG64(n[5]));
                InterlockedAdd64(&c_->sun_partial_shadowed, LONG64(n[6]));
            }
            if (sun_viewed_[r])   // the check view's pixels by class
                for (unsigned k = 0; k < sun_classes; ++k)
                    InterlockedAdd64(&c_->sun_class[k], LONG64(n[kSunPassCounts / 4 + k]));
        }
        if (sun_ruled_[r])
            InterlockedAdd64(&c_->sun_turned_passes, passes);
        if (sun_viewed_[r])
            InterlockedAdd64(&c_->sun_view_passes, passes);
        sun_ruled_[r] = sun_viewed_[r] = false;
        bodies_.collect(r);
        InterlockedAdd64(&c_->sun_passes, passes);   // last: a reader that sees the pass sees its counts
    }
#endif
    if (!timed_[r])
        return;
    timed_[r] = false;
    const uint64_t begin = ticks_[r * time_stride_ + TimeJobBegin], end = ticks_[r * time_stride_ + TimeJobEnd];
    if (end < begin)
        return;
    const uint64_t ticks = end - begin;
    InterlockedIncrement64(&c_->job_count);
    InterlockedAdd64(&c_->job_ticks, LONG64(ticks));
    if (ticks > read64(c_->job_ticks_max))
        write64(c_->job_ticks_max, ticks);
    if (times_)
        time_row(r);
}

// A per-pass timestamp where a barrier was just recorded (a pass that ended before it is stamped first, here).
void Helper::mark(ID3D12GraphicsCommandList *list, unsigned r, unsigned point, bool barrier) {
    if (!times_ || time_marked_[r] >= kTimePoints)
        return;
    const unsigned pending = time_pending_;
    time_pending_ = kNoPoint;
    if (barrier && pending != kNoPoint && pending != point)
        mark(list, r, pending);
    list->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, r * time_stride_ + point);
    time_order_[r][time_marked_[r]++] = uint8_t(point);
}

// The ring slot's job (it has run): each marked point's span from the one marked before it, in ms of our queue's clock
// (the job timer's), a row in the ring.
void Helper::time_row(unsigned r) {
    const uint64_t *t = ticks_ + size_t(r) * time_stride_;
    const double ms = 1000.0 / double(read64(c_->gpu_frequency));
    TimeRow &row = time_rows_[time_count_++ % kTimeRows];
    row.n = time_n_[r];
    row.eyes = time_eyes_[r];
    row.job = float(double(t[TimeJobEnd] - t[TimeJobBegin]) * ms);
    for (float &s : row.span)
        s = -1.f;
    for (unsigned i = 0, before = TimeJobBegin; i < time_marked_[r]; before = time_order_[r][i++]) {
        const unsigned p = time_order_[r][i];
        if (t[p] >= t[before])
            row.span[p] = float(double(t[p] - t[before]) * ms);
    }
}

// Every 30th hand-off, once its answer is queued: with look-times.flag here (and no write still going), the rows so far
// copied (about 10 MB at most: milliseconds) and written by a thread, which then takes the flag away.
void Helper::time_poll() {
    if (!time_written_ || GetFileAttributesW(time_flag_.c_str()) == INVALID_FILE_ATTRIBUTES)
        return;
    if (time_writer_.joinable())
        time_writer_.join();
    const size_t count = time_count_ < kTimeRows ? time_count_ : kTimeRows;
    time_copy_.resize(count);
    for (size_t i = 0; i < count; ++i)
        time_copy_[i] = time_rows_[(time_count_ - count + i) % kTimeRows];
    time_written_ = false;
    time_writer_ = std::thread([this] {
        if (time_dump())
            DeleteFileW(time_flag_.c_str());
        time_written_ = true;
    });
}

// look-times.csv from the writer's copy: every job kept, oldest first. Columns are only ever added at the end (readers
// look them up by name); a pass that did not run is empty; other_ms is the job's time no named span covers (begin points'
// gaps, the right eye's start, the end). Spans take in their neighbours' small work: sun_rays_ms the pass's clears (its
// counts, its soft tiles), lamp_rays_ms the lamps' tiles' clear and bindings, final_ms the sun pass's counts copied back,
// bounce light's check view; in VR a right eye with nothing before its final leaves
// final_ms_0 empty and final_ms_1 holds both eyes' (no barrier between them).
bool Helper::time_dump() const {
    FILE *f = _wfopen(time_csv_.c_str(), L"w");
    if (!f)
        return false;
    static const struct { const char *name; unsigned point; } world[] = {
        {"start_ms", TimeStart}, {"meters_ms", TimeMetersEnd}, {"rows_ms", TimeRowsEnd}, {"bodies_ms", TimeBodiesEnd}};
    static const struct { const char *name; unsigned point; } each[] = {
        {"sun_rays_ms", EyeSunRays}, {"sun_soft_ms", EyeSunSoft}, {"lamp_rays_ms", EyeLampRays}, {"lamp_soft_ms", EyeLampSoft},
        {"ao_filter_ms", EyeAoFilter}, {"compose_ms", EyeCompose},
        {"dlss_ms", EyeDlssEnd}, {"final_ms", EyeFinal}};
    unsigned points[sizeof world / sizeof *world + 2 * (sizeof each / sizeof *each) + 1 + 2 * 5], columns = 0;
    fputs("n,eyes,job_ms", f);
    for (const auto &w : world)
        fprintf(f, ",%s", w.name), points[columns++] = w.point;
    for (unsigned e = 0; e < 2; ++e)
        for (const auto &c : each)
            fprintf(f, ",%s_%u", c.name, e), points[columns++] = TimeEye + e * kEyePoints + c.point;
    fputs(",between_ms", f), points[columns++] = TimeBetween;   // (frame generation's evaluate, after the final)
    static const struct { const char *name; unsigned point; } later[] = {   // (added after: ray tracing's reflections)
        {"mirrors_ms", EyeMirrors}, {"mirror_clean_ms", EyeMirrorClean}, {"air_ms", EyeAir},
        {"mirror_gather_ms", EyeMirrorGather}, {"mirror_spread_ms", EyeMirrorSpread}};
    for (unsigned e = 0; e < 2; ++e)
        for (const auto &c : later)
            fprintf(f, ",%s_%u", c.name, e), points[columns++] = TimeEye + e * kEyePoints + c.point;
    fputs(",other_ms\n", f);
    for (const TimeRow &row : time_copy_) {
        fprintf(f, "%llu,%u,%.4f", static_cast<unsigned long long>(row.n), row.eyes, double(row.job));
        double named = 0;
        for (unsigned c = 0; c < columns; ++c)
            if (const float s = row.span[points[c]]; s >= 0)
                fprintf(f, ",%.4f", double(s)), named += s;
            else
                fputs(",", f);
        fprintf(f, ",%.4f\n", double(row.job) - named);
    }
    const bool ok = !ferror(f);
    return fclose(f) == 0 && ok;
}

#ifdef XI12_SUN
// once a second while the sun check view is drawn, a line in our log with its pixels by class (a pass's
// average since the last line), so a run can quote numbers as well as pictures.
void Helper::sun_view_log() {
    const ULONGLONG now = GetTickCount64();
    const uint64_t passes = read64(c_->sun_view_passes);
    if (passes == sun_view_seen_[0] || now - sun_view_at_ < 1000)
        return;
    double per[sun_classes];
    const double n = double(passes - sun_view_seen_[0]);
    for (unsigned k = 0; k < sun_classes; ++k) {
        const uint64_t v = read64(c_->sun_class[k]);
        per[k] = double(v - sun_view_seen_[1 + k]) / n;
        sun_view_seen_[1 + k] = v;
    }
    sun_view_seen_[0] = passes;
    sun_view_at_ = now;
    if (log())
        fprintf(log_, "sun view: hand-off %llu: %.0f passes in the view since the last line; a pass's pixels: %.0f left as they "
                "were (not our scenery shown, or no sun share); marked (cut-outs, characters) %.0f lit, %.0f shadowed; facing "
                "the light %.0f lit, %.0f shadowed, at a partial weight (facing under 0.1) %.0f lit, %.0f shadowed; turned from "
                "the light with a sun share (traced only with the turned faces' rule, its test ray then from the gate), the test "
                "ray toward it %.0f clear, blocked %.0f within 2 units, %.0f at 2 to 20, %.0f at 20 or more; with our own light, "
                "our scenery with no share (its true face turned from the light, or not receiving it) %.0f\n",
                static_cast<unsigned long long>(served_), n, per[SunSkipped], per[SunMarkedLit], per[SunMarkedShadowed], per[SunLit],
                per[SunShadowed], per[SunPartLit], per[SunPartShadowed], per[SunTurnedClear], per[SunTurnedNear], per[SunTurnedMid],
                per[SunTurnedFar], per[SunNoShare]),
            fflush(log_);
}

// once a second while the turned faces' rule is on (in the view or not), a line with what it changed (a
// pass's average since the last line), so a play log says how much of the picture the rule shadowed.
void Helper::sun_turned_log() {
    const ULONGLONG now = GetTickCount64();
    const uint64_t passes = read64(c_->sun_turned_passes);
    if (passes == sun_turned_seen_[0] || now - sun_turned_at_ < 1000)
        return;
    const volatile LONG64 *totals[3] = {&c_->sun_turned_shadowed, &c_->sun_partial, &c_->sun_partial_shadowed};
    double per[3];
    const double n = double(passes - sun_turned_seen_[0]);
    for (unsigned k = 0; k < 3; ++k) {
        const uint64_t v = read64(*totals[k]);
        per[k] = double(v - sun_turned_seen_[1 + k]) / n;
        sun_turned_seen_[1 + k] = v;
    }
    sun_turned_seen_[0] = passes;
    sun_turned_at_ = now;
    if (log())
        fprintf(log_, "sun turned: hand-off %llu: %.0f passes with the turned faces' rule on since the last line (gate %.2f "
                "units); a pass's pixels: %.0f turned from the light taken into a shadow (a blocker at the gate or beyond); "
                "%.0f facing it by under 0.1 (at full weight near the camera), %.0f of them shadowed\n",
                static_cast<unsigned long long>(served_), n, double(sun_gate_), per[0], per[1], per[2]),
            fflush(log_);
}
#endif

// An older generation goes once a newer one is acknowledged, every slot that may name it is served, and our queue
// is past its last job.
void Helper::retire() {
    const uint64_t done = fence_->GetCompletedValue();
    for (size_t i = 0; i + 1 < open_.size();)
        if (open_[i].superseded && served_ >= open_[i].retire_n && done >= open_[i].last_use) {
#ifdef XI12_SUN
            scene_.give_back(open_[i].sun_views);
            if (open_[i].right)
                scene_.give_back(open_[i].right->sun_views);
#endif
            open_.erase(open_.begin() + long(i));
        } else
            ++i;
}

void Helper::drain_debug() {
    if (!info_)
        return;
    const UINT64 count = info_->GetNumStoredMessages();
    for (UINT64 i = debug_seen_ < count ? debug_seen_ : count; i < count; ++i) {
        SIZE_T size = 0;
        if (FAILED(info_->GetMessage(i, nullptr, &size)) || !size)
            continue;
        std::vector<char> bytes(size);
        auto *message = reinterpret_cast<D3D12_MESSAGE *>(bytes.data());
        if (FAILED(info_->GetMessage(i, message, &size)))
            continue;
        if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR)
            InterlockedIncrement(&c_->debug_errors);
        if (log_ && message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
            fprintf(log_, "[%d] %.*s\n", int(message->Severity), int(message->DescriptionByteLength), message->pDescription);
            fflush(log_);
        }
    }
    debug_seen_ = count;
    if (count >= 4000) {
        info_->ClearStoredMessages();
        debug_seen_ = 0;
    }
}

int Helper::run() {
    HRESULT hr = start();
    start_line(FAILED(hr) ? "failed (0x%08X)" : "ready", unsigned(hr));
    if (FAILED(hr)) {
        drain_debug();
        InterlockedExchange(&c_->error, hr);
        InterlockedExchange(&c_->state, Failed);
        return 5;
    }
    InterlockedExchange(&c_->state, Ready);
    {   // Started with the game, ahead of the look that will use DLSS (LookLink::nvidia_early): NVIDIA's own start now,
        // while nobody waits for it. Not when pictures are already published: their opening starts it, as ever.
        wchar_t early[4]{};
        if (GetEnvironmentVariableW(L"XI12_NGX_EARLY", early, 4) == 1 && early[0] == L'1' && !read64(c_->published) && ngx_up() && log())
            fprintf(log_, "ngx: started ahead of the first pictures\n"), fflush(log_);
    }
    const HANDLE waits[2] = {wake_, owner_};
    int code = 0;
    for (;;) {
        if (stopping())
            break;
        const HRESULT removed = dev_->GetDeviceRemovedReason();
        if (FAILED(removed)) {
            InterlockedExchange(&c_->error, removed);
            InterlockedExchange(&c_->state, Failed);
            code = 6;
            break;
        }
        if (!generations()) {
            InterlockedExchange(&c_->state, Failed);
            code = 5;
            break;
        }
#ifdef XI12_SUN
        scene_.update(fence_->GetCompletedValue());   // new assets and placements, before the frames that trace them
        for (const std::string &failure : scene_.failures())   // (xiris.log only counts them)
            if (log())
                fprintf(log_, "sun: %s\n", failure.c_str()), fflush(log_);
        bodies_.retire(fence_->GetCompletedValue());
        // The shadow maps on a card with rays (on one without, they are the sun itself and stay): their video memory goes
        // once no hand-off has asked for them for a while and our queue is past their last job.
        if (sun_pso_ && maps_.ready() && GetTickCount64() - maps_asked_ >= kMapsKeepMs && fence_->GetCompletedValue() >= maps_last_use_) {
            maps_.close();
            if (log())
                fprintf(log_, "sun: the shadow maps let go (not asked for in %llu s)\n", kMapsKeepMs / 1000), fflush(log_);
        }
        InterlockedExchange(&c_->sun_casters, LONG(scene_.instances()));
        InterlockedExchange(&c_->sun_assets, LONG(scene_.assets()));
#endif
        serve_written();
        for (unsigned r = 0; r < kRing; ++r)
            collect(r);
#ifdef XI12_SUN
        sun_view_log();
        sun_turned_log();
#endif
        retire();
        drain_debug();
        if (WaitForMultipleObjects(2, waits, FALSE, 100) == WAIT_OBJECT_0 + 1)
            break;   // the owner is gone
    }
    wait_own(fence_value_);   // nothing of ours still on the GPU when its objects go
#ifdef XI12_SUN
    maps_.close();   // (its views are the scene heap's)
    scene_.close();
    bodies_.close();
#endif
#ifdef XI12_FFX
    fsr_[0].shutdown();
    fsr_[1].shutdown();
#endif
#if defined(XI12_FFX_REGEN) && defined(XI12_SUN)
    regen_[0].shutdown();
    regen_[1].shutdown();
#endif
#ifdef XI12_NGX
    sr_[0].shutdown();
    sr_[1].shutdown();
    rr_[0].shutdown();
    rr_[1].shutdown();
    fg_.shutdown();
    nr_.shutdown();
#ifdef XI12_FFX
    fsr_fg_.shutdown();
#endif
    ngx_.shutdown(dev_.Get());   // also after a failed start
#endif
    drain_debug();
    if (!code)
        InterlockedExchange(&c_->state, Stopped);
    return code;
}
}

// Beside xiris.log (the debug layer's messages, DLSS's lines, the start-up steps). Appended to, and shared for reading, so
// a helper started after a failure keeps the lines that explain it. Its game's log number comes in XIRIS_LOG and the
// renderer's folder in XIRIS_LOG_DIR, with its last backslash (host.cpp; without it, as in the tests: beside the helper): the
// helper of the game writing xiris-2.log writes xiris-helper-2.log. Past 10 MB it keeps its newest 8 MB (log_trim.hpp),
// checked at each helper start: it grows across sessions, far slower than xiris.log. Left open until the process ends.
FILE *helper_log() {
    static FILE *const log = [] {
        wchar_t path[MAX_PATH], number[8] = L"";
        GetEnvironmentVariableW(L"XIRIS_LOG", number, 8);
        DWORD length = GetEnvironmentVariableW(L"XIRIS_LOG_DIR", path, MAX_PATH);
        wchar_t *slash = length && length < MAX_PATH && path[length - 1] == L'\\' ? path + length - 1 : nullptr;
        if (!slash) {
            length = GetModuleFileNameW(nullptr, path, MAX_PATH);
            slash = length && length < MAX_PATH ? wcsrchr(path, L'\\') : nullptr;
        }
        FILE *f = nullptr;
        if (slash && swprintf_s(slash + 1, MAX_PATH - (slash + 1 - path), L"xiris-helper%ls.log", number) > 0)
            f = _wfsopen(path, L"a", _SH_DENYWR);
        if (f) {
            trim_log(f, path);
            SYSTEMTIME t;
            GetLocalTime(&t);
            fprintf(f, "-- helper pid %lu, %04u-%02u-%02u %02u:%02u:%02u\n", GetCurrentProcessId(), t.wYear, t.wMonth, t.wDay,
                    t.wHour, t.wMinute, t.wSecond);
            fflush(f);
        }
        return f;
    }();
    return log;
}

void start_line(const char *format, ...) {
    FILE *f = helper_log();
    if (!f)
        return;
    va_list args;
    va_start(args, format);
    fputs("start: ", f);
    vfprintf(f, format, args);
    va_end(args);
    fputc('\n', f);
    fflush(f);
}

int look_role(const wchar_t *mapping, void *view, size_t size, const wchar_t *nvidia_folder) {
    if (size < sizeof(Control))
        return exit_other_version;
    auto *control = static_cast<Control *>(view);
    if (control->version_value != version || control->size_value != sizeof(Control))
        return exit_other_version;
    Helper helper(mapping, control, nvidia_folder);
    return helper.run();
}
}
