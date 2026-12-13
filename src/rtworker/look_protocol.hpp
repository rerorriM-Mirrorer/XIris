#pragma once
// the shared block between the 32-bit renderer and the
// 64-bit look helper. Fixed-width fields only, the same layout in both builds (checked below); 64-bit fields are
// aligned to 8 and touched only with interlocked operations on the 32-bit side. One writer per field.
//
// Each frame that uses the helper gets a hand-off number n (only ever going up for the life of the link). The renderer
// writes slot n % slot_count, then on its queue Signal(inputs, n) and Wait(done, n), and sets the wake event. The helper
// serves every n in order: Wait(inputs, n), its job, Signal(done, n). The fences belong to the link; the four shared
// textures belong to a generation (re-made on a size or format change), and each slot names its generation.
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <windows.h>

namespace xi12::look {
constexpr uint32_t magic = 0x4B4F4F4C, version = 59;   // 32:the effects mask; 33: the true picture; 34: path tracing; 35: each area's fog; 36: the air, the painted colours' dial; 37: the sky's rings; 38: which surfaces mirror, lamp halos, still water; 39: path tracing and streaks in the eyes; 40: frame generation; 41: its answer on a fence of its own ("<mapping>-between"); 42: FSR; 43: FSR frame generation; 44: AMD's Ray Regeneration; 45: sun capabilities; 46: a cave's light; 48: no shared fences under Wine (cpu_fences, look_relay.hpp); 49: DLSS 5; 50: each lamp's own body (lamp_own); 51: the game's sky round the eye; 52: an HDR world (its sunlight and sky dials; NVIDIA's made frames in HDR10's form); 53: DLSS 5's model, its passes, its own skin mask's switch, its amount past 1 on every pixel; 54: the light's parts made at their first use (Generation::sun, bits 1 to 3; XI12_LIGHT_EARLY); 55: the fields nothing read taken out; 56: the plant self-pass (plant_pass), the meters' speed (bounce_speed) and path tracing's sky dial taken out (each was always the same); 57: the eyes that adapt (eye, eye_strength, eye_speed) taken out (never on); 58: each lamp's ceiling (lamp_peak); 59: A's fork's small shadows' softness (small_soft) before the lamps   // 'LOOK'; the parked ray role's block has its own magic
enum : LONG { Starting = 0, Ready = 1, Failed = 2, Stopped = 3 };
constexpr DWORD exit_other_version = 4;   // the helper's exit code when this block is another XIris version's
constexpr DWORD exit_dll_missing = 6;     // ... when one of its graphics DLLs could not be loaded (main.cpp; xiris-helper.log names it)
enum : uint32_t { ModeOff = 0, ModeCopy = 1, ModeMark = 2 };
// The state of each of the helper's parts (Control::sr_state for DLSS, sun_state, bounce_state, lamp_state).
// PartStalled (DLSS): made for the current pictures, but NVIDIA refused the last evaluate; the helper's copy meanwhile,
// and every frame that asks for DLSS tries it again.
enum : LONG { PartOff = 0, PartReady = 1, PartFailed = 2, PartStalled = 3 };
// DLSS modes (Generation::dlss): 0 none, 1 DLAA; Stage 6 adds Quality, Balanced and Performance.
enum : uint32_t { SrOff = 0, SrDlaa = 1, SrQuality = 2, SrBalanced = 3, SrPerformance = 4 };
// Which upscaler makes them (Generation::before's GenerationFsr, version 42): NVIDIA's DLSS or AMD's FSR (SrDlaa is then its native
// anti-aliasing). Control::sr_state and sr_result are that one's.
enum : uint32_t { UpscalerDlss = 0, UpscalerFsr = 1 };
// The renderer's allocator ring (4) bounds the hand-offs in flight to three, so slot n + slot_count is never written
// before the helper has read slot n.
constexpr uint32_t slot_count = 4, max_in_flight = 3;
static_assert(slot_count >= max_in_flight + 1, "a slot must not be overwritten before the helper reads it");

// One generation of shared textures, published by the renderer (read by the helper when `published` changes).
struct alignas(8) Generation {
    uint64_t number;
    uint32_t colour_format;              // DXGI_FORMAT of colour in (the world picture's own: B8G8R8A8 or B8G8R8X8 UNORM; R16G16B16A16 FLOAT in an HDR world)
    uint32_t render_width, render_height;   // colour, motion and depth in
    uint32_t result_width, result_height;   // the result (render size for the copy; the window's from Stage 5)
    uint32_t result_format;              // R8G8B8A8_UNORM, unordered access
    uint32_t dlss;                       // DLSS made for this generation before it is acknowledged: 0 none, 1 DLAA
    uint32_t sun;                        // the sun pass's inputs exist: the sun term (RGBA8), our scenery's depth (R32F) and its
                                         // surface (R32G32 uint: exact clip w, true face normal; for our own sun light).
                                         // Version 54: the helper opens its sun part (the scene, the sun's pipelines) for
                                         // the first such generation before it acknowledges it, if it has not yet
    // VR (version 28): 1 (or 0) one picture, the flat view's; 2 the headset's two eyes, each with its own set of the
    // textures above ("<mapping>-g<n>-r-colour" ... for the right eye; the left eye's are the plain names), all at the
    // same sizes. Version 29: the sun pass's four inputs are one texture each with a slice per
    // view (the plain names; view k reads slice k), the render targets our scenery draws in place.
    uint32_t views;
    // Path tracing (version 34). Bit 0: the generation has the picture before effects ("<mapping>-g<n>-before": the world
    // picture's format and size, as it was before the frame's first effect draw; VR, version 39: each eye's, "r-before" for
    // the right eye, made only with bit 1); without it no traced light. The painted colours ("paint", with the sun pass's
    // inputs) have a slice per view from version 39, as those inputs do.
    // Bit 1: traced light is wanted on these pictures, so the helper makes Ray Reconstruction for them before it
    // acknowledges the generation (made inside a hand-off it took over a second, and the renderer gave the helper up);
    // bits 4 and 5: its model (0 NVIDIA's default, 1 D, 2 E, 3 F). Switching either publishes a new generation, as a
    // DLSS mode does. Version 54: path tracing's pictures and program only with bit 1 (the program made for the first
    // such generation, before it is acknowledged).
    // Bit 2 (version 54): the link's bounce light pictures exist ("<mapping>-bouncelight", "-bouncereach"), so the helper
    // opens bounce light (its memory, its pipelines) before it acknowledges the first such generation. Bit 3: the check
    // views of bounce light and the true picture are wanted (their pipelines made the same way).
    // Bit 8 (version 40, flat only): frame generation on these pictures: the generation has "<mapping>-g<n>-between" (the
    // result's size, between_format, unordered access) and the helper makes NVIDIA's frame generation for them before it
    // acknowledges the generation (Control::between_state says how that went).
    // Bits 9 and 10 (version 41): the frames it makes between two, less one (0: 2x; 1: 3x, with "between2"; 2: 4x, with
    // "between2" and "between3"), each a picture as "between" is.
    uint32_t before;
};
constexpr uint32_t GenerationBounce = 1u << 2, GenerationViews = 1u << 3;
// What the helper opens at its start, before any generation asks (version 54; the environment's XI12_LIGHT_EARLY, a number
// of these bits): the parts the look in use, or the last game's (helper_start_note.hpp), wants. A part not named there is
// opened by the first generation that asks for it.
enum : uint32_t { EarlySun = 1, EarlyBounce = 2, EarlyTraced = 4, EarlyAll = EarlySun | EarlyBounce | EarlyTraced };
constexpr uint32_t GenerationBetween = 1u << 8;
constexpr uint32_t GenerationBetweenShift = 9, GenerationBetweenMore = 3u << GenerationBetweenShift;
// Bit 12 (version 42): `dlss`'s modes are made by AMD's FSR, not NVIDIA's DLSS (a change publishes new pictures, as a mode's
// does).
constexpr uint32_t GenerationFsr = 1u << 12;
// Bit 13 (version 43, with bit 8): the frames between are made by AMD's FSR Frame Generation, not NVIDIA's (one between two:
// AMD's makes no more; a change publishes new pictures).
constexpr uint32_t GenerationBetweenFsr = 1u << 13;
// Bit 14 (version 44, with bit 1 and bit 12): path tracing's grain is removed by AMD's FSR Ray Regeneration where AMD's
// loader has it for this card (Control::regen_state says), else by our own grain remover (a change publishes new pictures).
constexpr uint32_t GenerationRegen = 1u << 14;
// Bit 15 (version 49, flat only): DLSS 5 (NVIDIA's neural rendering, a trial) is wanted on these pictures, so the helper
// makes its feature for the result's size before it acknowledges the generation (Control::nr_state says how that went;
// a change publishes new pictures). Each hand-off then says whether it runs (Slot::nr).
constexpr uint32_t GenerationNr = 1u << 15;
// Bits 16 and 17 (with bit 15): the size DLSS 5's model works at, 0 the result's own, 1 three quarters of it each way, 2 two
// thirds, 3 a half (its change is then laid on our full-size picture; a change publishes new pictures).
constexpr uint32_t GenerationNrSizeShift = 16, GenerationNrSize = 3u << GenerationNrSizeShift;
inline void nr_model_size(const Generation &g, uint32_t &width, uint32_t &height) {
    static const uint32_t parts[4][2] = {{1, 1}, {3, 4}, {2, 3}, {1, 2}};
    const uint32_t *part = parts[(g.before & GenerationNrSize) >> GenerationNrSizeShift];
    width = (g.result_width * part[0] / part[1] + 1) & ~1u, height = (g.result_height * part[0] / part[1] + 1) & ~1u;   // (even)
}
// Bits 19 to 22 (version 53, with bit 15): which of its models NVIDIA's file is asked for when DLSS 5 is made, 0 its
// default, 1 A (the first), 2 B, and so on; one the file does not hold gives its default (a change publishes new pictures).
constexpr uint32_t GenerationNrModelShift = 19, GenerationNrModel = 15u << GenerationNrModelShift;
// Bits 23 and 24 (version 53, with bit 15): the passes its model makes, less one (0: one; to 3: four), each on the picture
// the one before made, each a feature of its own with its own history (a change publishes new pictures).
constexpr uint32_t GenerationNrPassesShift = 23, GenerationNrPasses = 3u << GenerationNrPassesShift;
// Bit 18 (version 52, flat only): an HDR world: the result is R16G16B16A16_FLOAT and the light above white is kept in it
// (the sun pass's picture float too, DLSS and FSR told the picture is HDR); the renderer sends it to an HDR screen.
constexpr uint32_t GenerationHdr = 1u << 18;
// Bit 25: ray tracing's reflections (surface shine, water's mirror) are wanted on these pictures, without path tracing:
// the helper makes our own grain remover's pictures for their light (look_role.cpp's mirror_clean; a change publishes new
// pictures).
constexpr uint32_t GenerationMirrors = 1u << 25;
// With bit 8 too: frame generation's made frames keep that light. AMD's maker takes the float result as it is; NVIDIA's
// keeps nothing above white in float, so it gets the result in HDR10's own form, as an HDR game's screen picture is:
// R10G10B10A2, PQ of the light at between_pq_white nits for 1 (the helper's copy), and its made frames ("between") come out
// so; the renderer's window pass reads them back.
inline bool between_pq(uint32_t before) {
    return (before & GenerationHdr) && (before & GenerationBetween) && !(before & GenerationBetweenFsr);
}
constexpr float between_pq_white = 203.f;
inline uint32_t between_format(const Generation &g) { return between_pq(g.before) ? 24u /* DXGI_FORMAT_R10G10B10A2_UNORM */ : g.result_format; }
inline uint32_t generation_upscaler(const Generation &g) { return g.before & GenerationFsr ? UpscalerFsr : UpscalerDlss; }
// The game's sky round the eye (version 51, path tracing's, with the paint: "sky"): six faces of this many pixels square,
// a cube's in D3D's order, in the colour's format; Slot::traced_flags' TracedSkyRound says it holds this frame's sky.
constexpr unsigned sky_face = 256;
constexpr unsigned max_between = 3;   // made frames between two at most (4x)
// Frame generation's "do not show the made frames" ("<mapping>-fgskip", version 41, a shared buffer made with the link):
// the helper clears its first byte before each job's evaluates and NVIDIA sets it (OutputDisableInterpolation); then
// Signal(fgdone, n) ("<mapping>-fgdone", a fence made with the link, signalled after done for every n, with or without
// evaluates: the renderer's window pass waits on done, what reads the made frames on fgdone).
constexpr uint32_t fg_skip_bytes = 256;
// a body that casts the sun's shadow in this picture,
// from the positions our main view drew it with, copied into the bodies pool ("<mapping>-g<serial>-bodies", a shared
// buffer the renderer makes once per link) at the cut. Its float3 positions (12-byte stride) at byte `positions`, of
// which its 32-bit triangle list (at byte `indices`, `index_count` indices) names the first `vertices`; `fade` 255 casts
// solid, 0 nothing, between against the sun pass's dither. `identity`: the renderer's, for the logs.
constexpr uint32_t max_bodies = 128;
// A lamp or torch as the game lights with it (Slot::lamp): a point in the world, its reach, and its colour times its
// power (its light at distance d is that over d squared, inside the reach). `size`: its width in units as our own light
// (0: a point, hard shadow edges; else its shadows' edges soften with the blocker's distance, by soft edges' filter).
// Every lamp whose light comes near the character, up to max_lamps.
constexpr uint32_t max_lamps = 512;
struct Lamp {
    float at[3], reach;
    float colour[3], size;
};
// `fade`: its low 8 bits (255 solid, 0 casts nothing); above them (35) its colour as rays see it, 0xRRGGBB (path
// tracing: what it sends on to what stands near it, its figure in a mirror).
struct Body {
    uint32_t identity, positions, vertices, indices, index_count, fade;
};
// L6 step A, the sun check view (Slot::sun_view): what the sun pass did with each pixel, in its colour (look_sun.hlsl)
// and counted (Control::sun_class). Skipped: not our scenery shown, or no sun term (the pass leaves it; the picture at
// 30 %). Marked: a cut-out's or character's pixel, traced from its point. Lit, Shadowed: an ordinary pixel facing the
// light by 0.1 or more, traced; Part: facing it by less (a partial weight; lighter). Turned: facing away from it with a
// sun term, so never traced; the view's own test ray toward the light is clear, or meets the nearest blocker within 2
// units (Near: probably its own surface or a neighbour), 2 to 20 (Mid), or 20 and more (Far: another caster, whose
// shadow the face should take). With the turned faces' rule on (Slot::sun_turned) those faces are traced, and
// the view's test ray starts at the gate as theirs does: Clear is a face left as the game lit it (nothing at the gate or
// beyond), Near, Mid and Far a face the rule shadowed, by its blocker's distance (its own rock past the gate too); Part
// pixels at the weight the rule gave them (full near the camera). With our own sun light (Slot::sun_own) there are no
// partial or turned pixels: Lit and Shadowed are every ordinary pixel with our share, and NoShare is our scenery without
// one (its true face turned from the light, or a surface that does not receive it).
enum : uint32_t {
    SunSkipped = 0, SunMarkedLit, SunMarkedShadowed, SunLit, SunShadowed, SunPartLit, SunPartShadowed, SunTurnedClear,
    SunTurnedNear, SunTurnedMid, SunTurnedFar, SunNoShare, sun_classes
};
// Bounce light: light meters on world-fixed grids around the character, kept by
// the helper in two shared pictures the renderer makes with the link ("<mapping>-bouncelight", RGBA16F: each meter's light
// by direction; "<mapping>-bouncereach", RG16F: how far it sees by direction, and that squared) and reads when it draws our
// scenery. `bounce_grids` nested grids, each bounce_step times coarser than the one inside it: the finest of
// 64 x 32 x 64 meters (out to the 50 units the game shows characters at: look_bounce.hlsl),
// the others 32 x 16 x 32 (bounce_count). A meter's place in the pictures is its world cell wrapped (powers of two), so a
// grid follows the character without its meters moving: its number in the grid's z layer, x + y * nx, gives the column
// (that number modulo bounce_row_squares) and, with z, the row (bounce_row_base[grid] + z * nx * ny / bounce_row_squares +
// that number / bounce_row_squares); a square of bounce_light_tile (or bounce_reach_tile) texels each, its outer ring a
// border for the filter. The same numbers are in look_bounce_read.hlsli.
constexpr uint32_t bounce_grids = 3, bounce_step = 4;
constexpr uint32_t bounce_count[bounce_grids][3] = {{64, 32, 64}, {32, 16, 32}, {32, 16, 32}};
constexpr uint32_t bounce_row_squares = 512;
constexpr uint32_t bounce_rows_per_z(uint32_t g) { return bounce_count[g][0] * bounce_count[g][1] / bounce_row_squares; }
constexpr uint32_t bounce_row_base[bounce_grids] = {0, bounce_count[0][2] * bounce_rows_per_z(0),
                                                    bounce_count[0][2] * bounce_rows_per_z(0) + bounce_count[1][2] * bounce_rows_per_z(1)};
constexpr uint32_t bounce_rows = bounce_row_base[2] + bounce_count[2][2] * bounce_rows_per_z(2);
constexpr uint32_t bounce_meters_in(uint32_t g) { return bounce_count[g][0] * bounce_count[g][1] * bounce_count[g][2]; }
constexpr uint32_t bounce_meter_base[bounce_grids] = {0, bounce_meters_in(0), bounce_meters_in(0) + bounce_meters_in(1)};
constexpr uint32_t bounce_meters = bounce_meter_base[2] + bounce_meters_in(2);
constexpr uint32_t bounce_light_tile = 8, bounce_reach_tile = 16;
// On arriving in a zone (or at another spacing) every meter is measured anew, a sixteenth of every grid's z layers a job,
// so no frame carries it all; the renderer reads the meters once all sixteen are done (Control::bounce_ready).
constexpr uint32_t bounce_arrivals = 16;
constexpr float bounce_at[3] = {0.5f, 0.37f, 0.5f};   // where a cell's meter sits in it, in cells (kBounceAt there)
constexpr uint32_t bounce_light_width = bounce_row_squares * bounce_light_tile, bounce_light_height = bounce_rows * bounce_light_tile;
constexpr uint32_t bounce_reach_width = bounce_row_squares * bounce_reach_tile, bounce_reach_height = bounce_rows * bounce_reach_tile;
static_assert(bounce_rows == 320 && bounce_meters == 163840 && bounce_reach_height <= 16384 &&
              bounce_count[0][0] * bounce_count[0][1] % bounce_row_squares == 0 && bounce_count[1][0] * bounce_count[1][1] % bounce_row_squares == 0 &&
              bounce_count[2][0] * bounce_count[2][1] % bounce_row_squares == 0, "the bounce pictures' layout (look_bounce_read.hlsli)");
// The helper's bounce views (Slot::bounce_view), drawn in the picture's place after the sun pass: the meters as dots in
// their own light, the world as a meter's ray sees it, and the true picture (version 32: a still reference, traced with
// random rays from every pixel and added up while the camera holds still; look_bounce.hlsl's `truth`).
enum : uint32_t { BounceViewOff = 0, BounceViewMeters, BounceViewRays, BounceViewTrue };
// Path tracing (version 34; Slot::traced): the picture's light traced from every pixel with random rays each frame
// (look_bounce.hlsl's `traced`, the true picture's sum at one frame, its first bounce ending in the light meters) and its
// grain removed by DLSS Ray Reconstruction in DLSS's place. Flat only. Slot::traced_flags' bits and traced_set's dials:
enum : uint32_t { TracedBefore = 1,      // the generation's "before" picture is this frame's (else the colour is)
                  // (bit 1, to 35: the painted colours read as grey; 36: Slot::paint_out)
                  TracedScreen = 2,      // (38) what is in the picture shows in a mirror as the game drew it: a character its
                                         // own pixel, scenery with the game's effects over it (look_bounce.hlsl's truth_seen)
                  TracedSurfaces = 4,    // (38) surface shine by the surface: floors whole, walls a quarter, green ground none,
                                         // a dark surface more than a pale one; else every surface of our scenery alike
                  // (Bits 8 to 15, 35 to 55: the dial on the sky by direction, now always whole.)
                  // Bits 16 to 31 (35): closed-in places as the renderer draws them this frame: the open sky's edge for
                  // bounce_closed in 100 000ths (0: none). There the game's own light stands; only lamps are traced.
                  TracedWaterDepth = 32,  // (47) XIris's own water: the alpha of each pixel's own colour (the generation's paint)
                                          // says how deep under the zone's water our scenery lies there, 0 for dry, as
                                          // the root of its 64th; the water's mirror (Slot::water) lies on it
                  TracedSkyRound = 64,    // (48) the generation's "sky" holds the sky the game drew this frame, every way
                  TracedClosedShift = 16 };
enum : uint32_t { TracedBounce = 0,      // the dial on light that reaches a pixel by a bounce (bounce light's strength)
                  TracedBounces,         // 1: the first bounce ends in the light meters; 2, 3: that many bounces traced through
                  TracedView,            // a check view of the traced light (TracedViewOff ...), through the grain remover too
                  TracedCharacters,      // the dial on the light characters take (the game lights them brighter than the world)
                  TracedLamps,           // how many lamps a pixel picks at random (0: a ray to every lamp in reach)
                  TracedShine,           // surface shine on our scenery (0: matte; to 1): a mirror ray, by this share
                  TracedRough,           // ... and its roughness (0.05 a mirror, 1 as matte)
                  TracedDials = 8 };
// Path tracing's check views: each part of a pixel's light alone, as the surface shows it (direct: the sun or moon and the
// lamps; bounced; the least light's share; what the light meters hold at the pixel, as today's picture uses it), and the
// pictures the grain remover is told the surface by.
enum : uint32_t { TracedViewOff = 0, TracedViewDirect, TracedViewBounced, TracedViewLeast, TracedViewMeters, TracedViewAlbedo,
                  TracedViewNormal, TracedViews };
// One hand-off: written by the renderer through a sequence count (odd while writing).
struct alignas(8) Slot {
    volatile LONG sequence;
    uint32_t mode;
    uint64_t n;
    uint64_t generation;
    uint32_t render_width, render_height;
    float jitter[2];                     // the camera shift, render pixels, x right, y down
    uint32_t reset;                      // the motion starts fresh this frame (DLSS's reset)
    uint32_t motion_valid;               // motion and depth in were filled this frame
    float view[16], projection[16], previous_view[16], previous_projection[16];
    uint32_t sr;                         // DLSS on this frame (its generation has it), fed `jitter` and `reset`
    float sun_light[3];                  // the game's directional light this frame (D3DLIGHT8 Direction: the way it shines)
    uint32_t sun;                        // the sun pass this frame (its generation has the inputs, filled this frame)
    float sun_jitter[2];                 // the shift this frame's world draws took (`jitter` may be a DLSS test's flip)
    float depth_step;                    // one step of the world depth: 1/2^24 (24-bit) or 1/65535 (16-bit)
    float sun_strength;                  // how much of the sun's share a shadow takes off: 1 all, 0.5 half
    uint64_t scene_frame;                // the frame of the casters sent with this picture (rt::FrameSlot::frame)
    // the bodies that cast in this picture (with the sun only): the pool's serial (0: none) and how many are in `body`.
    // Entries past `bodies` are stale.
    uint64_t bodies_pool;
    uint32_t bodies;
    // the sun check view (1: where the sun pass runs on this slot, its classes in place of the picture, and
    // no DLSS whatever `sr` asks, afresh after it; without the pass, the picture as usual;
    // 0 the picture). With our own sun light (`sun_own`) also 2, our sun alone ("sun only": on our scenery the term where
    // it is not blocked, black where there is none), and 3, everything but the sun ("no sun": the colour less the term, no
    // rays); DLSS off as for 1. Before `body`, so the renderer's partial copy of the slot carries it.
    uint32_t sun_view;
    // the turned faces' rule with the sun pass, its gate in
    // units (0: off, the faces turned from the light left as the game lit them). On, a face turned from the light that
    // carries a sun term is traced toward it from just off its point, past any blocker nearer than the gate (its own rock
    // around its edge), and takes the shadow of one at the gate or beyond at full weight; a face turned to the light by
    // under 0.1 fades in only over its facing's own uncertainty (full weight near the camera). Before `body`, as
    // `sun_view`.
    float sun_turned;
    // Our own sun and moon light: the term is our scenery's own share of the
    // light, from its true face, and an ordinary pixel is traced from its exact point (the generation's surface picture),
    // lifted along that face, at full weight: no facing from depths, no fade, no turned rule (`sun_turned` is not read).
    // Marked pixels as before. 0: as before. Before `body`, as `sun_view`.
    uint32_t sun_own;
    // Bounce light: this hand-off re-lights the meters (0: they are left as they are). `bounce_first`: each grid's first
    // cell (the renderer draws the next frame's scenery from these); `bounce_spacing`: the finest grid's meter spacing in
    // units; `bounce_sun`: the sun's or moon's colour as the game lights with it (its direction is `sun_light`);
    // `bounce_sky`: the light of the open sky (the game's ambient colour, times the sky dial); `bounce_back`: how much of
    // the light a meter's spots get from the meters themselves is passed on (0: one bounce; 1: all further ones);
    // `bounce_colour`: 0 grey to 1 the full colour of what a ray hit (a meter moves half way toward its new light each
    // time it is re-lit). `bounce_fill`: the game's own light made ours: how
    // much of each piece's game light (rt::Placement::fill) a closed-in surface the meters see takes as its own (0: none);
    // `bounce_fill_edge`: the share of open sky round such a surface at which it takes none any more.
    // `bounce_view`: BounceViewOff ... Before `body`, as `sun_view`.
    uint32_t bounce;
    float bounce_spacing;
    int32_t bounce_first[bounce_grids][3];
    float bounce_sun[3], bounce_sky[3];
    float bounce_back, bounce_colour, bounce_fill, bounce_fill_edge;
    uint32_t bounce_view;
    // Soft shadow edges, with our own sun and moon light: the light's size in
    // degrees (0: off, the hard shadow as before; the real sun and moon: 0.53). The sun pass then finds each pixel's
    // nearest blocker, and a filter widens the shadow's edge by that blocker's distance. Before `body`, as `sun_view`.
    float sun_soft;
    // Lamps and torches: the `lamp_count` the renderer chose around the
    // character (at most max_lamps; the helper sorts them into world columns for the picture and the meters alike). `lamp_gain`: the dial on their light in the light meters (0: none; read with `bounce`). `lamp_direct`:
    // the dial on their own light in the picture (0: the game's lamp light stays as our scenery drew it): with our own
    // sun light, the generation's lamp surface picture ("sunlamps": our scenery's own colour, the fog's share and its
    // smooth normal, where it wrote its surface) is lit per pixel by every lamp within reach that a ray reaches.
    // `lamp_marked` (not 0): the marked pixels too (trees and fences, characters): every writer of a marked depth wrote
    // the lamp surface as well this frame (its own colour, its smooth normal), with the game's lamp light left out.
    // Before `body`, as `sun_view`.
    uint32_t lamp_count;
    float lamp_gain;
    float lamp_direct;
    uint32_t lamp_marked;
    // Contact shading (ambient occlusion), with our own sun light:
    // `ao_strength` (0: off; to 1): the share of a pixel's light other than the sun's and the lamps' that a closed-in
    // spot loses; `ao_radius`: how far a blocker counts, in units; `ao_view`: bit 0 the shading alone (a check), bit 1 characters left out.
    float ao_strength, ao_radius;
    uint32_t ao_view;
    // Light shafts: `shaft_strength` (0: off) and the sun's or moon's colour
    // as the air takes it (`shaft_colour`: the zone's light, faded at the horizon): the air along each view ray glows
    // where the light reaches it, most when looking toward the light.
    float shaft_strength, shaft_colour[3];
    // Bounce light: the point the grids are centred on (world units: the character where the renderer knows it, else the
    // eye) and, in w, how many cells from it each grid's middle sits up or down (+y is down). A grid is read only near
    // this point (look_bounce_read.hlsli), so the reading glides with it instead of stepping with the grid.
    float bounce_middle[4];
    // VR (Generation::views 2): the right eye's camera and what this frame filled for it; `view`, `projection`, the
    // previous pair, `jitter`, `sun_jitter`, `reset`, `motion_valid`, `sun`, `sun_own` and `lamp_direct` above are the
    // left eye's. The helper does its world work (lamps, meters, bodies) once and its picture work once per eye, the
    // right eye's with these in place of the left's. `present` 0: the right eye is not served this frame.
    struct Eye {
        float view[16], projection[16], previous_view[16], previous_projection[16];
        float jitter[2], sun_jitter[2];
        uint32_t reset, motion_valid, sun, sun_own;
        float lamp_direct;
        uint32_t present;
    } right;
    // Each lamp's kind, two bits a lamp (lamp i in word i / 16): 0 the game's light where the game has it, 1 the game's
    // light lit from the lamp you see, 2 a light of our own for a lamp the game gave none. `lamp_show` (not 0): a check,
    // every lamp drawn as a ball of its colour, ringed by its kind (look_lamps.hlsli's lamp_ball). `lamp_body` (not 0: the
    // reach in units, as a float's bits): a surface within that reach of a lamp's light (its own body) takes that light
    // whichever way it faces, as a lantern's glass lit from the flame inside it. (Before `body`: the renderer hands a slot over only up
    // to its last body in use.)
    uint32_t lamp_kinds[max_lamps / 16];
    uint32_t lamp_show, lamp_body;
    // Lens-edge lighting (version 30; VR only): the tangent of the
    // angle from each lens's centre (its view axis) beyond which the light's rays (sun, lamps, contact shading) trace one
    // pixel of each 2 x 2 block and light shafts walk half their stops; 0: every pixel, as before.
    float edge;
    // The game's fog colour as our scenery drew it this frame (D3DCOLOR, 0xAARRGGBB; version 32, in what was a spare
    // field): the true picture fogs its own light toward it by each pixel's share.
    uint32_t fog_colour;
    // Path tracing (version 34; above). `traced`: 1 the picture's light is traced (the sun, lamp, contact shading and soft
    // edges' passes do not run; Control::traced_state says whether the helper can). `traced_least`: the least light
    // anywhere (minimum brightness: a colour; added where the light meters hold less, so it never grains). Read by the true
    // picture too (flags, least). `traced_fog` (35): the frame's first three fog colours (0x00RRGGBB): a pixel of our
    // scenery says which is its piece's in the lowest bit of each half of its lamp-surface normal (0: `fog_colour`).
    uint32_t traced, traced_flags;
    float traced_least[3];
    float traced_set[TracedDials];
    uint32_t traced_fog[3];
    // The air (version 36), in the light shafts' walk and its last step. `mist`: ground mist's strength (0: none): height
    // fog in `fog_colour`, densest 3 units below the eye and a twentieth thinner each unit up, brighter toward the sun
    // or moon where the walk finds their light. `air_thick`: the air's thickness against the start (1), in the shafts'
    // glow and the mist alike (the game's fog range, by the dial). `paint_out`: how much of the shade in our scenery's
    // painted colours is taken out, 0 none to 1 all, their hue kept (look_bounce.hlsl's rays read it as the picture
    // draws it).
    // `streaks` (38): screen streaks from the sun, their strength (0: none; in the eyes too from 39, each eye its own): the
    // bright sky near the sun gathered along lines toward its place on the screen (look_sun.hlsl's `shafts`).
    float mist, air_thick, paint_out, streaks;
    // The game's own sky by height (version 37): the rings of the dome it draws round the eye this frame, from the horizon
    // up (`sky_height`: the sine of each ring's elevation, rising; `sky_colour`: 0x00RRGGBB, as the game blended them for
    // the hour and the weather), `sky_rings` of them (0: no dome was drawn: one colour, as before). Path tracing's rays
    // take the sky's light by direction from them (look_bounce.hlsl's truth_sky). `sun_maps` 1: the sun and moon's shadows
    // from shadow maps in place of rays (look_maps.hpp; a card without ray tracing has them alone).
    uint32_t sky_rings, sun_maps;
    float sky_height[16];
    uint32_t sky_colour[16];
    // `halos` (38): halos round lamps and torches in the air, their strength (0: none), with the job's lamps
    // (look_sun.hlsl's `shafts`).
    // `between` (40): frame generation in this job (its generation has Generation::before's bit 8): the frame halfway
    // between the last job's result and this one's, into the generation's `between`, from this job's result, motion, depth
    // and camera (`view`, `projection` and the previous pair; `jitter`, `reset`). 0: none. Version 41: the number of frames
    // between the two (1 to 3, no more than the generation has pictures for), evenly spaced, the k-th into "between",
    // "between2", "between3".
    float halos;
    uint32_t between;
    // Water's mirror for path tracing (38): `water` its strength (0: none), `water_count` how many pieces of the water's
    // surface follow (16 at most, the nearest): each one's height in the world and its box on the ground (min x, min z,
    // max x, max z). A pixel whose own surface lies under one, seen from above it, takes a mirror ray off that level.
    float water;
    uint32_t water_count;
    float water_height[16];
    float water_box[16][4];
    // A cave's light (46): how much of the zone's light is a fixed one (a cave's or an indoor zone's, by the game's own
    // marker), 0 the sun and moon to 1, between while the weather blends one into the other. Every spot counts that much
    // closed in for the game's own light made ours (ounce_fill, Cave Brightness), whether the meters see sky or not.
    float cave;
    // DLSS 5 (49; flat only, on a generation made for it): 1 runs it on the finished result, after the upscaler and the
    // final pass, before frame generation reads it. `nr_amount`: how far from our picture toward its own, above 0 (NVIDIA's
    // own amount stops at 1: past 1 our mix lays its change on again, on every pixel);
    // `nr_tone`, `nr_detail`: how far it may change brightness and colour, and fine shading and surface detail (NVIDIA
    // documents 0 to 1; its file takes any number, and the helper hands on what it is given);
    // `nr_skin`: its detail on skin alone, where its own mask finds skin; `nr_look`: its look, 0, 1 or 2.
    uint32_t nr;
    float nr_amount, nr_tone, nr_detail, nr_skin;
    uint32_t nr_look;
    // ... and our own mix of its change onto our picture (look_role.cpp's kNrShader). `nr_colours`: how much of its colour
    // change is taken, 0 (our colours at its brightness) to 1; `nr_brighten`, `nr_darken`: the most any spot may get
    // brighter or darker, as a factor of ours (1: not at all; a large number: no limit); `nr_keep`: how much of its broad
    // change of brightness is taken back out, 0 to 1 (our own shadows and lamp light kept, its fine detail left);
    // `nr_characters`, `nr_effects`, `nr_sky`: the share of its change that characters, the game's effects and the sky
    // take, 0 to 1; `nr_flags`: bit 0 near-white lights kept as ours, bit 1 the compare view (the left half ours), bit 2
    // (53) NVIDIA's own skin mask off. With colours and the three shares 1, keep 0, both limits large and bit 0 clear, the
    // mix gives NVIDIA's picture as it is (at the model's full size).
    float nr_colours, nr_brighten, nr_darken, nr_keep, nr_characters, nr_effects, nr_sky;
    uint32_t nr_flags;
    // Each lamp's own body (50): the number of the body in `body` that does not block its light (255: none). An effect's
    // light sits inside its caster or target, whose body would shadow everything round it (effect_lights.inl).
    uint8_t lamp_own[max_lamps];
    // An HDR world's dials (52; read only with GenerationHdr, 1 to 3, 1: as the game draws it): `hdr_sun` the sun's or
    // moon's share on each lit surface (its shadow as before), `hdr_sky` the open sky (where nothing was drawn).
    float hdr_sun, hdr_sky;
    // Each lamp's ceiling (58): the most of its brightest colour a surface takes from it, in 255ths (0: 1, the usual). A
    // job emote's light, a unit over the floor, lit it at its full colour, pure white or solid gold (effect_lights.inl).
    uint8_t lamp_peak[max_lamps];
    // A's fork: small shadows' softness, with soft edges: a character's or a cut-out's (grass, plants) blocker's shadow
    // edge spread up to this many units (0: as it is); a spare. (Here, before the lamps: after the bodies, as it first
    // was, the renderer's copy, which stops at the last body in use, never carried it, so it never reached the helper.)
    float small_soft, fork_spare;
    // (The renderer copies a slot only up to its last body in use: nothing follows the bodies.)
    Lamp lamp[max_lamps];
    Body body[max_bodies];
};
struct alignas(8) Control {
    uint32_t magic_value, version_value, size_value, owner_pid;
    uint32_t adapter_low;
    int32_t adapter_high;
    uint32_t debug;                      // 0 off, 1 the debug layer, 2 also GPU-based validation
    volatile LONG state, stop, error;    // the helper writes state and error; the renderer writes stop
    volatile LONG debug_errors, debug_active, test_hold;   // test_hold: offline tests only (never set in play)
    volatile LONG generation_sequence;   // odd while the renderer rewrites `generation`
    volatile LONG sr_state, sr_result;   // DLSS in the helper: PartOff/PartReady/PartFailed/PartStalled, NVIDIA's last result
    // The sun pass (helper): PartOff until the scene ring is open, PartReady (ray tracing there), PartFailed (result says why);
    // the casters in its newest scene and the assets built.
    volatile LONG sun_state, sun_result, sun_casters, sun_assets;
    uint64_t link_serial;                // part of every object name
    Generation generation;               // the latest published (renderer, through generation_sequence)
    volatile LONG64 published;           // its number (renderer, after filling `generation`)
    volatile LONG64 acknowledged;        // the generation the helper has opened and warmed up (helper)
    volatile LONG64 written;             // the last n written to a slot (renderer)
    volatile LONG64 job_count, job_ticks, job_ticks_max, gpu_frequency;   // the helper's own GPU time per job (helper)
    // The sun passes counted so far, their rays and the alpha-tested candidates those rays met (helper; running totals,
    // a reader takes the difference over its own window; passes is written last).
    volatile LONG64 sun_passes, sun_rays, sun_candidates;
    // (helper; running totals as above): the bodies' rays (a second query where the scenery's met nothing), and the
    // merged bodies' builds, their GPU time in gpu_frequency ticks (the bottom and top structures together) and the
    // longest; the last build's bodies and triangles.
    volatile LONG64 sun_body_rays, body_builds, body_build_ticks, body_build_ticks_max;
    volatile LONG body_count, body_triangles;
    // (helper): a bodies pool's serial it could not open, or bodies_refused_all when bodies cannot cast there at all
    // (0: none refused). The renderer then stops its bodies' work for the link.
    volatile LONG64 bodies_refused;
    // (helper; running totals as above): the sun passes drawn in the sun check view and their pixels by class
    // (sun_class[SunSkipped] ...; sun_view_passes is written last; the "sun only" and "no sun" views are not counted).
    volatile LONG64 sun_view_passes, sun_class[sun_classes];
    // (helper; running totals as above): the sun passes traced with the turned faces' rule on, the faces turned
    // from the light it shadowed, and the pixels facing the light by under 0.1 (at full weight near the camera), and of them
    // those shadowed (sun_turned_passes is written last).
    volatile LONG64 sun_turned_passes, sun_turned_shadowed, sun_partial, sun_partial_shadowed;
    // Bounce light (helper): PartOff until its pass is made, PartReady, PartFailed (result says why).
    volatile LONG bounce_state, bounce_result;
    // Lamps and torches as our own lights (helper): PartReady once its program is made; until then, and where it cannot
    // be (PartOff), the renderer leaves the game's lamp light in.
    // Bounce light (helper): the low 32 bits of the hand-off (Slot::n) after which every meter of the zone and spacing it
    // last met has been lit (bounce_arrivals jobs on arriving), 0 while they are not; the renderer reads the meters only
    // from a hand-off of its own zone on.
    volatile LONG lamp_state, bounce_ready;
    // Path tracing (helper): PartOff until asked for, PartReady (Ray Reconstruction made for the current pictures),
    // PartFailed (traced_result says why: NVIDIA's result, or no memory); the renderer then keeps today's light.
    volatile LONG traced_state, traced_result;
    // Frame generation (helper, version 40): PartOff until asked for, PartReady (made for the current pictures, its last
    // evaluate taken), PartStalled (made, NVIDIA refused the last evaluate), PartFailed (between_result says why: NVIDIA's
    // result, or no memory). Its cost: the helper's look-times.csv (between_ms).
    volatile LONG between_state, between_result;
    // ... (version 41): the frames between two NVIDIA allows on this card (MultiFrameCountMax; 0 until the helper asked).
    // ... (version 44): AMD's Ray Regeneration where the pictures ask for it (GenerationRegen): PartOff until asked for,
    // PartReady (made: it removes path tracing's grain), PartFailed (not on this card, or not made: our own grain
    // remover instead; the helper's log says why).
    volatile LONG between_most, regen_state;
    Slot slots[slot_count];
    volatile LONG sun_features;          // SunFeature bits published once the helper has opened its pipelines
    // (version 48) 1: no fence is shared (under Wine, look_relay.hpp); set by the renderer before the helper starts. Then
    // "<mapping>-tohelper" and "<mapping>-togame" are the relays' events, and these the fences' values carried across:
    // inputs (renderer), done and fgdone (helper).
    volatile LONG cpu_fences;
    volatile LONG64 relay_inputs, relay_done, relay_between;
    // DLSS 5 (helper, version 49): PartOff until asked for, PartReady (made for the current pictures, its last evaluate
    // taken), PartStalled (made, NVIDIA refused the last evaluate: our picture meanwhile), PartFailed (nr_result says
    // why: NVIDIA's result, or no memory).
    volatile LONG nr_state, nr_result;
};
enum SunFeature : unsigned { SunRays = 1, SunMaps = 2, SunSoft = 4, RayShafts = 8, MapShafts = 16 };
constexpr uint64_t bodies_refused_all = ~0ull;
static_assert(sizeof(Generation) == 48, "the generation's layout is part of the ABI");
static_assert(offsetof(Slot, sr) == 304 && offsetof(Slot, sun_strength) == 336 && offsetof(Slot, scene_frame) == 344 &&
              sizeof(Body) == 24 && offsetof(Slot, bodies_pool) == 352 && offsetof(Slot, sun_view) == 364 &&
              offsetof(Slot, sun_turned) == 368 && offsetof(Slot, sun_own) == 372 && offsetof(Slot, bounce) == 376 &&
              offsetof(Slot, bounce_first) == 384 && offsetof(Slot, bounce_fill) == 452 && offsetof(Slot, bounce_view) == 460 &&
              offsetof(Slot, lamp_count) == 468 && offsetof(Slot, lamp_direct) == 476 && offsetof(Slot, ao_strength) == 484 && offsetof(Slot, shaft_strength) == 496 && offsetof(Slot, bounce_middle) == 512 && offsetof(Slot, right) == 528 && sizeof(Slot::Eye) == 296 &&
              offsetof(Slot, lamp_kinds) == 824 && offsetof(Slot, edge) == 960 && offsetof(Slot, traced) == 968 && offsetof(Slot, mist) == 1032 && offsetof(Slot, sky_rings) == 1048 && offsetof(Slot, halos) == 1184 && offsetof(Slot, water) == 1192 && offsetof(Slot, nr) == 1524 && offsetof(Slot, nr_colours) == 1548 && offsetof(Slot, lamp_own) == 1580 && offsetof(Slot, hdr_sun) == 2092 && offsetof(Slot, lamp_peak) == 2100 && offsetof(Slot, small_soft) == 2612 && offsetof(Slot, lamp) == 2620 &&
              sizeof(Lamp) == 32 && offsetof(Slot, body) == 19004 && sizeof(Slot) == 22080,
              "the slot's layout is part of the ABI");
static_assert(offsetof(Control, sr_state) == 56 && offsetof(Control, link_serial) == 80 && offsetof(Control, generation) == 88 &&
              offsetof(Control, published) == 136, "the control block's layout is part of the ABI");
static_assert(offsetof(Control, sun_passes) == 192 && offsetof(Control, sun_body_rays) == 216 && offsetof(Control, body_count) == 248 &&
              offsetof(Control, bodies_refused) == 256 && offsetof(Control, sun_view_passes) == 264 &&
              offsetof(Control, sun_class) == 272 && offsetof(Control, sun_turned_passes) == 368 && offsetof(Control, bounce_state) == 400 &&
              offsetof(Control, lamp_state) == 408 && offsetof(Control, traced_state) == 416 &&
              offsetof(Control, between_state) == 424 && offsetof(Control, between_most) == 432 && offsetof(Control, slots) == 440 &&
              offsetof(Control, sun_features) == 440 + slot_count * sizeof(Slot) && offsetof(Control, cpu_fences) == 444 + slot_count * sizeof(Slot) &&
              offsetof(Control, relay_inputs) == 448 + slot_count * sizeof(Slot) && offsetof(Control, nr_state) == 472 + slot_count * sizeof(Slot) &&
              sizeof(Control) == 480 + slot_count * sizeof(Slot), "the control block's layout is part of the ABI");

inline uint64_t read64(const volatile LONG64 &v) { return uint64_t(InterlockedCompareExchange64(const_cast<volatile LONG64 *>(&v), 0, 0)); }
inline void write64(volatile LONG64 &v, uint64_t value) { InterlockedExchange64(&v, LONG64(value)); }

// Object names, all from the control mapping's own unique name: "<mapping>-wake", "<mapping>-inputs", "<mapping>-done",
// "<mapping>-g<generation>-colour|motion|depth|result|sunterm|sundepth|sunsurface|between", "<mapping>-scene": the scene for the sun's
// rays, the scene ring (rt::Control in protocol.hpp), made by the renderer with the link and opened by the helper, and
// "<mapping>-g<serial>-bodies": the bodies pool, its serial in Slot::bodies_pool; "<mapping>-bouncelight" and
// "<mapping>-bouncereach": the light meters' two pictures (bounce light), made with the link.
inline void object_name(wchar_t (&out)[128], const wchar_t *mapping, const wchar_t *kind, uint64_t generation = 0) {
    if (generation) swprintf_s(out, L"%ls-g%llu-%ls", mapping, static_cast<unsigned long long>(generation), kind);
    else swprintf_s(out, L"%ls-%ls", mapping, kind);
}
}
