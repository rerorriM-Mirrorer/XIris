// the sun's (or moon's) shadow on our scenery, traced in the look helper at the cut,
// before DLSS. Compiled at build time with the Windows SDK's dxc to shader
// model 6.5 (inline ray queries) and embedded in the helper.
//
// Where our scenery is still the visible surface (its own depth, written beside the sun term, matches the final
// depth), the world point is rebuilt from the depth and the camera (Stage 2's rule, look_motion.cpp), with the surface's
// own facing from its neighbours' depths. A surface turned away from the light is left as the game lit it (its smooth
// per-vertex light may still be positive there, and its own triangle would shadow it in hard facets). From a surface
// facing the light, one ray starts just off it, on its lit side, toward the light; a hit takes the sun term (the share of
// the pixel's final colour the celestial light gave it) off the colour.
//
// Cut-outs: an alpha-tested caster's triangles are the ray's
// candidates, each one kept by the game's own cut-out rule on its texel (at the level of the receiving pixel's
// footprint) and by its fade against a per-pixel dither that changes with the frame's shift. A cut-out's own pixel (our
// raster writes its sun depth negated) is traced from its point whichever way it faces: on cards one or two pixels wide
// the facing rebuilt from depths comes from other surfaces, and the game's own sun term already stands for it.
//
// Characters: their pixels are marked the same way, so they
// receive like cut-outs; the bodies our main view drew this frame cast from a structure of their own, built in
// this job from those very positions: where the scenery's ray found nothing, a second ray against the bodies, a fading
// body's triangle kept by its fade against the same dither. A pixel darkens once, whichever casts.
//
// The sun check view (casters.z; look_protocol.hpp's SunSkipped... SunTurnedFar): the pass as above, then
// each pixel's colour says what it did there, and the pass counts its pixels by class. A pixel turned away from the light
// that still carries the game's sun share is the one the pass never traces: in the view it gets a test ray of its own
// toward the light (from just off its point, as a marked pixel's; the nearest blocker, by the same cut-out and fade
// rules), so the view shows where such a face would take another object's shadow. A uniform branch: with the view off
// the pass does what it did before.
//
// The turned faces' rule (gate.x): a face turned away
// from the light that still carries the game's sun share is traced too, from just off its point toward the light (as a
// marked pixel's), with TMin at the gate: a blocker nearer than that is taken for the face's own rock around its edge,
// where the game's smooth shading stays, and one at the gate or beyond takes the face's term off at full weight. That
// holds only where the face's own rock toward the light is thinner than the gate: on a rounded rock whose facets are
// much larger than the gate, a turned facet's part farther from its edge takes its own rock's shadow, a hard step inside
// the facet (test 17's ridge at 8 times its size; skipping the face's own surface is not built). Faces
// turned to the light by less than 0.1 fade in only over their facing's own uncertainty: at full weight near the
// camera, as before far away. In the check view such a face's test ray starts at the gate as well, so its colour says
// whether the rule shadowed it. Off (0), the pass is as before.
//
// Our own sun and moon light (casters.w): our scenery's raster lights each
// pixel itself from the surface's true face, so the term is our own share of the light and is zero wherever the true face
// is turned from it. Each ordinary pixel with a term is traced from its exact point (the raster's surface picture: the
// exact clip w and the true face normal), lifted along that face, at full weight. Nothing above about the facing rebuilt
// from depths, the fade or the turned faces' rule applies. Marked pixels are traced as before. Two more views: "sun only"
// (casters.z 2: our scenery's term where the light reaches it, black where it has none) and "no sun" (3: the colour less
// the term, no rays). Off (0), the pass is as before.
//
// Shadow maps (built with SHADOW_MAPS, shader model 6.0: no rays, for a card without ray tracing or when the renderer
// asks for them; look_maps.hpp): t0 describes the helper's sun maps, drawn this job from the same casters, and each test
// below that would send a ray toward the light asks the maps at the ray's start instead (map_shadow): blocked where the
// nearer half of the texels around it hold a caster between it and the light. Everything else is as above, but for
// what the maps cannot tell: a plant's own cards shade it whole (no self_pass), and a face turned from the light looks
// past its own rock by a fixed step rather than ray by ray. Lamps, contact shading and bounce light keep their rays.
#ifdef SHADOW_MAPS
ByteAddressBuffer maps : register(t0);   // LookMaps::Info: the cascades, the first one's view among images[], their rows
#define RayDesc MapRay
struct MapRay { float3 Origin; float TMin; float3 Direction; float TMax; };
#else
RaytracingAccelerationStructure scene : register(t0);
#endif
// The picture's rays meet a swaying plant as it stands this frame (look_scene.cpp: its instance with mask 1; its
// first pose, kept for the light meters, has mask 2; a still shape has both).
#define PICTURE_RAYS 1
Texture2D<float4> colour : register(t1);
Texture2D<float> depth : register(t2);        // the world depth as stored (near 0, far 1)
Texture2DArray<float4> sun_term : register(t3);    // the celestial light's share of the final colour (0 elsewhere)
Texture2DArray<float> sun_depth : register(t4);    // our scenery's depth where it wrote the term (negated on cut-outs; 2 elsewhere)
#ifndef SHADOW_MAPS
RaytracingAccelerationStructure bodies : register(t5);   // this picture's bodies (one instance; a geometry each)
#endif
ByteAddressBuffer fades : register(t6);       // their fades by geometry: 255 solid, 0 nothing, between against the dither
Texture2DArray<uint2> sun_surface : register(t7);  // our own light: where our scenery (or a cut-out: its own card) wrote its term, its exact clip w
                                              // (float bits) and true face normal (view space, octahedral, 16 + 16 bits)
RWTexture2D<float4> lit : register(u0);
// Soft edges (gate.y; look_soft.hlsl): the hard shadow and the nearest blocker's distance, and each 16 x 16 tile's lit
// and shadowed bits, for the filter; the picture is then the filter's to write.
RWTexture2D<float2> shade : register(u2);
RWTexture2D<uint> tiles : register(u3);
RWByteAddressBuffer counts : register(u1);    // the pass's rays, the candidates they met (64 bits: low, high), the bodies' rays;
                                              // from byte 16, with the turned faces' rule on, the faces it shadowed, the
                                              // pixels facing the light by under 0.1 and of them those shadowed; in the
                                              // check view from byte 32 its pixels by class
// The scene's heap from its start: an alpha-tested instance's InstanceID is its shape's first view, the shape's buffer
// (a record per part, then the parts' vertices and indices), then its textures.
ByteAddressBuffer shapes[] : register(t0, space1);
Texture2D<float4> images[] : register(t0, space2);
SamplerState wrap : register(s0);             // linear, wrapped (as alpha mode 1 samples)
cbuffer job : register(b0) {
    row_major float4x4 inverse_view;   // view space to world space, row vectors (as every matrix in this codebase)
    float4 projection;       // P._11, P._22, P._31, P._32
    float4 depth_map;        // P._43, P._34*P._33, P._34, one step of the world depth
    float4 size;             // width, height, 1/width, 1/height
    float4 jitter;           // the shift the world draws took (render pixels, x right, y down), the strength (0 to 1), the
                             // texture levels' bias
    float4 light;            // toward the light (world, unit), the longest ray
    uint4 casters;           // the scenery's structure is at t0 (x), the bodies' at t5 (y); a slot without its own holds the other's;
                             // z: the view, 0 the picture, 1 the sun check view, and with our own light 2 sun only, 3 no sun;
                             // w: our own sun and moon light
    // (gate.z, gate.w: contact shading's reach in units, and the view distance it stops at; gate.x there: 1 where the
    // characters wrote their lamp surface, with its normal, this frame. Its `occlusion` program only.)
    float4 gate;             // x: the turned faces' rule, its gate in units (0 off; 0.25 to 20); A's fork: below 0 (our own
                             // light only), small shadows' softness, -x units (nearest()); y: soft edges (with our
                             // own light, in the picture): the nearest blocker for look_soft.hlsl's filter; its value
                             // 2 tan(half the light's size), 0 off
    float self_pass;         // how much of a plant's shadow on its own cards is left out: 0 none (as it was), 1 all
    float edge;              // lens-edge lighting (VR; edge_block()): its angle's tangent squared; 0 off
    float streaks;           // screen streaks from the sun (`shafts`; flat play): 0 none, else gathered
    float halos;             // halos round lamps and torches (`shafts`): their strength, 0 none
};
// The check view's colour by class (look_protocol.hpp's order): marked lit cyan, shadowed dark blue; lit green, shadowed
// red (lighter at a partial weight); turned from the light: the test ray clear yellow, blocked within 2 units orange,
// 2 to 20 magenta, 20 and more purple; with our own light, our scenery with no share grey-violet. Skipped pixels show the
// picture at 30 % instead.
static const float3 kViewColour[12] = {
    float3(0, 0, 0), float3(0, 1, 1), float3(0, 0.1, 0.6), float3(0, 1, 0), float3(1, 0, 0), float3(0, 1, 0), float3(1, 0, 0),
    float3(1, 1, 0), float3(1, 0.5, 0), float3(1, 0, 1), float3(0.5, 0, 0.8), float3(0.45, 0.4, 0.6)};
float view_w(float d) { return depth_map.x / (d - depth_map.y); }
// A cut-out's stored card distance (scenery_renderer.cpp's ps_sun_cut) is the surface shown when it is the depth's own
// within a fiftieth. A character writes none: what is stored under it is the scenery behind, farther off. Within a
// thousandth, whole trees and patches of grass came out up to a hundredth off in some frames while walking, were taken
// for characters, and flashed to the picture without path tracing.
bool card_shown(float exact, float w) { return abs(exact - w) <= 0.02 * w; }
// The world point pixel `px` shows at view distance `w` (the unshifted point (i, j) - jitter).
float3 point_at(int2 px, float w) {
    const float2 at = float2(px) - jitter.xy;
    const float2 ndc = float2(2 * at.x * size.z - 1, 1 - 2 * at.y * size.w);
    const float z = depth_map.z * w;
    const float3 p = float3((ndc.x * w - z * projection.z) / projection.x, (ndc.y * w - z * projection.w) / projection.y, z);
    return mul(float4(p, 1), inverse_view).xyz;
}
// The world point pixel `px` shows, at its depth.
float3 world_point(int2 px) {
    px = clamp(px, int2(0, 0), int2(size.xy) - 1);
    return point_at(px, view_w(depth.Load(int3(px, 0))));
}
// The facing of the surface pixel `px` shows (its point `p`), from its neighbours, each way the one nearer in depth (not
// across an edge); at the picture's border, the one inside it. Turned to the side the camera sees; toward the camera
// where the depths give none.
float3 seen_face(int2 px, float3 p) {
    const float3 l = world_point(px - int2(1, 0)), r = world_point(px + int2(1, 0));
    const float3 u = world_point(px - int2(0, 1)), b = world_point(px + int2(0, 1));
    const bool use_r = px.x == 0 || (px.x < int(size.x) - 1 && dot(r - p, r - p) < dot(p - l, p - l));
    const bool use_b = px.y == 0 || (px.y < int(size.y) - 1 && dot(b - p, b - p) < dot(p - u, p - u));
    const float3 dx = use_r ? r - p : p - l;
    const float3 dy = use_b ? b - p : p - u;
    const float3 eye = inverse_view[3].xyz;
    float3 n = cross(dy, dx);
    n = dot(n, n) > 0 ? normalize(n) : normalize(eye - p);
    return dot(n, eye - p) < 0 ? -n : n;
}
// Our raster's true face normal (view space), from its octahedral 16 + 16 bits (x low, y high; scenery_renderer.cpp).
float3 unoct(uint q) {
    const float2 e = float2(asint(uint2(q << 16, q)) >> 16) / 32767;
    float3 n = float3(e, 1 - abs(e.x) - abs(e.y));
    const float t = saturate(-n.z);
    n.xy += float2(n.x >= 0 ? -t : t, n.y >= 0 ? -t : t);
    return normalize(n);
}
// A marked pixel's own card, where it is a cut-out's (a leaf, a fence slat: a card without thickness): the cut-out wrote
// its exact view distance and its plane beside its depth (scenery_renderer.cpp's ps_sun_cut). `at`: the exact point;
// `plane`: the card's plane (a unit vector, either side). False: the pixel is a character's (the surface stored there
// is whatever lies behind it, at another distance), which keeps its own start.
// A ray toward a light starts from `at`, lifted off the card on the light's side. Started on the card and aimed along
// the light, it ran along its own card whenever the light lay nearly in the card's plane (the moon overhead, a bush's
// upright cards), and the last digits of the arithmetic put it on one side or the other: on the wrong side it met
// its own card a little farther on, and the whole card went dark until the bush swayed to its next pose.
bool card_at(int2 px, float w, out float3 at, out float3 plane) {
    const uint2 s = sun_surface[uint3(px, 0)];
    const float exact = asfloat(s.x);
    at = plane = 0;
    if (!card_shown(exact, w))
        return false;
    at = point_at(px, exact);
    plane = normalize(mul(float4(unoct(s.y), 0), inverse_view).xyz);
    return true;
}
// The plant (tree, bush, fence: one placement of a cut-out shape) a cut-out's own pixel belongs to, as its place among
// the structure's instances; `no_plant`: none found. It is the cut-out card the view ray crosses nearest the pixel's
// exact point `at`, see-through there or not: a short ray along the view ray, from just before the point to just behind
// it. (The picture and the structure hold the same pose of a swaying plant: PICTURE_RAYS.)
// With `self_pass` a plant's own cards do not shade it (blocked() and nearest()'s `own`): thin sprays one behind the
// other under a low light put half a bush in its own sharp shade, and a moving camera then sees lit and black sprays
// change places at every pixel (Sauromugue's shrubs). The plant
// still casts on everything else, and everything else still shades it.
static const uint no_plant = 0xFFFFFFFF;
uint plant_at(float3 at, float w) {
#ifdef SHADOW_MAPS
    return no_plant;
#else
    const float3 along = normalize(at - inverse_view[3].xyz);
    const float reach = 0.03 + 2e-5 * w;
    RayDesc ray;
    ray.Origin = at - along * reach;
    ray.Direction = along;
    ray.TMin = 0;
    ray.TMax = 2 * reach;
    RayQuery<RAY_FLAG_CULL_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, PICTURE_RAYS, ray);
    uint found = no_plant;
    float off = reach;
    while (q.Proceed())   // (nothing is committed: every card in the stretch is looked at)
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && abs(q.CandidateTriangleRayT() - reach) <= off) {
            off = abs(q.CandidateTriangleRayT() - reach);
            found = q.CandidateInstanceIndex();
        }
    return found;
#endif
}
// A per-pixel number in [0, 1): a fading cut-out casts where its fade is above it. A new pattern for each shift of the
// world draws: while DLSS shifts them, every frame, so DLSS averages the dither into a soft fade instead of keeping a
// fixed pattern as detail; without the shift (no DLSS, nothing averages it) it holds still rather than flicker.
float dither(uint2 px, float2 shift) {
    uint h = (px.x | (px.y << 16)) ^ (asuint(shift.x) * 0x9e3779b9) ^ asuint(shift.y);
    h ^= h >> 16;
    h *= 0x7feb352d;
    h ^= h >> 15;
    h *= 0x846ca68b;
    h ^= h >> 16;
    return (h >> 8) * (1.0 / 16777216);
}
// Lens-edge lighting: each lens
// blurs its outer ring, and the flat eye picture has the most pixels per degree there. With it on, the sun's, lamps' and
// contact shading's programs run a thread for each 2 x 2 block (the dispatch half as wide and high, so a wave's lanes
// all trace: a thread a pixel with three of four idle saved a third as much). Beyond `edge` from the view axis the
// block's first pixel (x and y even) traces for the block: its answer goes to each of the other three on its own
// surface (`*_share`: both need the ray, the same kind of pixel, the view distance within 2 %); one on another surface
// traces for itself, as does every pixel nearer the middle. The filters downstream read every pixel as before. Only
// where a filter follows (soft sun edges, soft lamp shadows, contact shading) and never in a check view; light shafts
// walk half their stops there.
bool edge_block(uint2 px) {
    if (!(edge > 0)) return false;
    const uint2 b = px & ~1u;
    const float2 ndc = float2(2 * (b.x + 1) * size.z - 1, 1 - 2 * (b.y + 1) * size.w);   // (the block's centre)
    const float2 slope = (ndc - depth_map.z * projection.zw) / projection.xy;   // the view ray at view distance 1
    return dot(slope, slope) > edge * depth_map.z * depth_map.z;
}
// The block's other pixel k (1 to 3), and whether it lies in the picture.
uint2 block_other(uint2 first, uint k) { return first + uint2(k & 1, k >> 1); }
bool in_picture(uint2 px) { return px.x < uint(size.x) && px.y < uint(size.y); }

// The game's cut-out rule (scenery_renderer.cpp): round(saturate(4 x vertex alpha x texel alpha) x 255) above 96, on
// triangle `primitive_index` of part `part` of the shape whose views start at `first`, at `bary`. `footprint`: the
// receiving pixel's width across the light in the shape's own units, which picks the texture's level.
bool casts(uint first, uint part, uint primitive_index, float2 bary, float footprint) {
    const ByteAddressBuffer b = shapes[NonUniformResourceIndex(first)];
    const uint4 r = b.Load4(part * 32);   // its record: vertices, indices, stride, texture
    const uint3 v = r.x + b.Load3(r.y + primitive_index * 12) * r.z;
    const float3 w = float3(1 - bary.x - bary.y, bary.x, bary.y);
    const float alpha = dot(float3(b.Load(v.x + 24) >> 24, b.Load(v.y + 24) >> 24, b.Load(v.z + 24) >> 24), w) / 255;
    float texel = 1;   // a part without a texture: its vertex alpha alone
    if (r.w != 0xFFFFFFFF) {
        const float2 uv = asfloat(b.Load2(v.x + 28)) * w.x + asfloat(b.Load2(v.y + 28)) * w.y + asfloat(b.Load2(v.z + 28)) * w.z;
        const float density = asfloat(b.Load(part * 32 + 16));   // texels per unit of the shape
        texel = images[NonUniformResourceIndex(first + 1 + r.w)].SampleLevel(wrap, uv, log2(max(footprint * density, 1e-6)) + jitter.w).a;
    }
    return floor(saturate(4 * alpha * texel) * 255 + 0.5) > 96.5;
}
#ifdef SHADOW_MAPS
// Map `c`'s place for world point `h` (u, v: 0 to 1 across it), its texels a side, and how far `uv` lies inside its
// edge less the three texels its widest filter reads (below 0: outside).
float2 map_uv(uint c, float4 h) {
    const uint at = 16 + c * 64;
    return float2(dot(asfloat(maps.Load4(at)), h), dot(asfloat(maps.Load4(at + 16)), h));
}
float map_texels(uint c) { return asfloat(maps.Load(16 + c * 64 + 56)); }
float map_inside(uint c, float2 uv) { return min(min(uv.x, uv.y), min(1 - uv.x, 1 - uv.y)) - 3 / map_texels(c); }
// Map `c`'s answer at `h`: the share of the texels round it whose caster lies between it and the light, and the nearest
// such caster's distance toward the light. A turning light redraws every silhouette on the map's grid each frame; read
// over a tent three texels wide (four bilinear comparisons half a texel apart; on a leaf, a box five wide), that
// redrawing moves an edge a little and smoothly instead of as notches crawling along it. `footprint`: the receiving
// pixel's width, which the test leaves as room toward the light, with a texel and a half of the map's own.
float map_cover(uint c, float4 h, float2 uv, float footprint, bool leaf, out float distance) {
    const uint at = 16 + c * 64;
    const Texture2D<float4> map = images[NonUniformResourceIndex(maps.Load(4) + c)];
    const float texels = map_texels(c);
    const float2 e = asfloat(maps.Load2(at + 48));   // the texel's width and the depth range, in world units
    // (At most the range's far end, where an empty texel reads 1: past it every texel read as a caster, and open ground
    // behind a map's range under a low sun went wholly dark.)
    const float d = min(dot(asfloat(maps.Load4(at + 32)), h) - (1.5 * e.x + footprint) / e.y, 1.0);
    const float4 g = map.GatherRed(wrap, uv);   // x (0,1) y (1,1) z (1,0) w (0,0)
    const float4 between = float4(g < d);
    distance = any(between) ? (d - max(max(between.x * g.x, between.y * g.y), max(between.z * g.z, between.w * g.w))) * e.y : 0;
    float sum = 0;
    if (leaf) {
        const float2 f = frac(uv * texels - 0.5);
        [unroll] for (int y = -2; y <= 2; y += 2) {
            const float2 wy = float2(y == -2 ? 1 - f.y : 1, y == 2 ? f.y : 1);
            [unroll] for (int x = -2; x <= 2; x += 2) {
                const float2 wx = float2(x == -2 ? 1 - f.x : 1, x == 2 ? f.x : 1);
                const float4 depths = map.GatherRed(wrap, uv + float2(x, y) / texels);
                sum += dot(float4(depths < d), float4(wx.x * wy.y, wx.y * wy.y, wx.y * wy.x, wx.x * wy.x));
            }
        }
        return sum / 25;
    }
    [unroll] for (int y = 0; y < 2; ++y)
        [unroll] for (int x = 0; x < 2; ++x) {
            const float2 q = uv + (float2(x, y) - 0.5) / texels;
            const float2 k = frac(q * texels - 0.5);
            const float4 a = float4(map.GatherRed(wrap, q) < d);
            sum += lerp(lerp(a.w, a.z, k.x), lerp(a.x, a.y, k.x), k.y);
        }
    return sum / 4;
}
// The maps' answer at world point `p` (map_cover's): the finest map that holds p answers, its outer tenth fading into
// the next map's answer so a shadow does not sharpen in one step as you walk up to it; outside them all the light
// gets through. `spread` (soft edges: 2 / gate.y): a shadowed point's blocker is put at least this many texel widths
// away, so the soft-edge filter widens the edge to two of the answering map's texels and its steps blend away.
static const float kMapBlend = 0.1;
float map_shadow(float3 p, float footprint, out float distance, bool leaf = false, float spread = 0) {
    distance = 0;
    const uint count = maps.Load(0);
    const float4 h = float4(p, 1);
    for (uint c = 0; c < count; ++c) {
        const float2 uv = map_uv(c, h);
        const float inside = map_inside(c, uv);
        if (inside < 0)
            continue;
        float cover = map_cover(c, h, uv, footprint, leaf, distance);
        float texel = asfloat(maps.Load(16 + c * 64 + 48));
        if (inside < kMapBlend && c + 1 < count) {
            const float2 next = map_uv(c + 1, h);
            float far;
            if (map_inside(c + 1, next) >= 0) {
                const float near = smoothstep(0, kMapBlend, inside);
                cover = lerp(map_cover(c + 1, h, next, footprint, leaf, far), cover, near);
                texel = lerp(asfloat(maps.Load(16 + (c + 1) * 64 + 48)), texel, near);
            }
        }
        if (cover > 0)
            distance = max(distance, spread * texel);
        return cover;
    }
    return 0;
}
// The ray tests below, asked of the maps from the ray's start (TMin along it, past bodies within `body_gap`); `own`,
// the candidates and the bodies' rays are the rays' alone.
float blocked(RayDesc ray, float footprint, uint2 px, inout uint candidates, inout uint body_rays, float body_gap = 0, uint own = no_plant) {
    float distance;
    return map_shadow(ray.Origin + ray.Direction * max(ray.TMin, body_gap), footprint, distance);
}
// From a face turned from the light: half a unit toward it first, past the face's own rock at its edge (shortcut: a fixed
// step where the rays pass the rock's own faces one by one; a thicker rock shades the face). These two give the soft
// edges' blocker (`map_spread`); only the sun pass's main build calls them here.
float map_spread() { return gate.y > 0 ? 2 / gate.y : 0; }
float beyond(RayDesc ray, float footprint, uint2 px, inout uint candidates, inout uint body_rays, out float distance) {
    return map_shadow(ray.Origin + ray.Direction * (ray.TMin + 0.5), footprint, distance, false, map_spread());
}
float nearest(RayDesc ray, float footprint, uint2 px, inout uint candidates, inout uint body_rays, out float distance, float body_gap = 0,
             uint own = no_plant, bool cutouts = true, bool small = false) {   // (`small`: A's fork, the rays' path only)
    return map_shadow(ray.Origin + ray.Direction * max(ray.TMin, body_gap), footprint, distance, false, map_spread());
}
#else
// One ray toward the light: the scenery's casters, an alpha-tested one kept when it casts at this pixel
// (`footprint`: the receiving pixel's width across the light, which picks the caster's texture level), then, where the
// scenery let the light through, the bodies.
// `body_gap`: bodies nearer than this are passed (a lamp's or our own sun's ray from a character's own pixel: its own limb).
// `own`: the plant whose cards are passed (a cut-out's own pixel with self_pass: plant_at()).
bool blocked(RayDesc ray, float footprint, uint2 px, inout uint candidates, inout uint body_rays, float body_gap = 0, uint own = no_plant) {
    const float fade = dither(px, jitter.xy) * 255;
    bool hit = false;
    if (casters.x) {
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
        q.TraceRayInline(scene, RAY_FLAG_NONE, PICTURE_RAYS, ray);
        // Opaque casters end the search themselves; an alpha-tested one is a candidate, kept when it casts here.
        while (q.Proceed())
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
                ++candidates;
                if (q.CandidateInstanceIndex() != own && q.CandidateInstanceContributionToHitGroupIndex() > fade &&
                    casts(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(),
                          q.CandidateTriangleBarycentrics(), footprint * length(q.CandidateObjectRayDirection())))
                    q.CommitNonOpaqueTriangleHit();
            }
        hit = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    }
    // The bodies where the scenery let the light through: a solid body ends the search, a fading one's triangle is kept by
    // its fade.
    if (!hit && casters.y && ray.TMax > body_gap) {
        body_rays = 1;
        ray.TMin = max(ray.TMin, body_gap);
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> b;
        b.TraceRayInline(bodies, RAY_FLAG_NONE, 0xFF, ray);
        while (b.Proceed())
            if (b.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && fades.Load(b.CandidateGeometryIndex() * 4) > fade)
                b.CommitNonOpaqueTriangleHit();
        hit = b.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    }
    return hit;
}
// The ray of a face turned from the light that still carries a share (rounded rock's softened cut, our own light). It
// starts on the face's far side, inside the face's own rock, and the backs of solid faces it meets are passed (up to
// four: the rock's own way out), so only what stands in the open between the rock and the light blocks it. Cut-outs,
// fades and bodies as nearest(); `distance`: to the blocker.
bool beyond(RayDesc ray, float footprint, uint2 px, inout uint candidates, inout uint body_rays, out float distance) {
    const float fade = dither(px, jitter.xy) * 255;
    const float start = ray.TMin;
    bool hit = false;
    distance = 0;
    if (casters.x) {
        for (uint pass = 0; pass < 5 && !hit; ++pass) {
            RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
            q.TraceRayInline(scene, RAY_FLAG_NONE, PICTURE_RAYS, ray);
            while (q.Proceed())
                if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
                    ++candidates;
                    if (q.CandidateInstanceContributionToHitGroupIndex() > fade &&
                        casts(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(),
                              q.CandidateTriangleBarycentrics(), footprint * length(q.CandidateObjectRayDirection())))
                        q.CommitNonOpaqueTriangleHit();
                }
            if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
                break;
            if (pass < 4 && q.CommittedInstanceContributionToHitGroupIndex() == 0 && !q.CommittedTriangleFrontFace())
                ray.TMin = q.CommittedRayT() + 1e-3;   // a solid face from behind: on from just past it
            else {
                hit = true;
                ray.TMax = distance = q.CommittedRayT();
            }
        }
    }
    ray.TMin = start;
    if (casters.y) {
        body_rays = 1;
        RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> b;
        b.TraceRayInline(bodies, RAY_FLAG_NONE, 0xFF, ray);
        while (b.Proceed())
            if (b.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && fades.Load(b.CandidateGeometryIndex() * 4) > fade)
                b.CommitNonOpaqueTriangleHit();
        if (b.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            hit = true;
            distance = b.CommittedRayT();
        }
    }
    return hit;
}
// The same ray to its NEAREST blocker (soft edges): the scenery's closest hit by the same cut-out and fade rules, then a
// body nearer than that. `distance`: how far it is.
// `body_gap`, `own`: as blocked()'s. `cutouts`: false, solid scenery only (contact shading: a blade or leaf is a card read
// at a texture level that changes with distance and sways, so its hits came and went as the camera moved: flicker).
bool nearest(RayDesc ray, float footprint, uint2 px, inout uint candidates, inout uint body_rays, out float distance, float body_gap = 0,
             uint own = no_plant, bool cutouts = true, bool small = false) {
    const float fade = dither(px, jitter.xy) * 255;
    bool hit = false;
    distance = 0;
    // A's fork: small shadows' softness (gate.x below 0, with our own light only, where the turned faces' rule is never
    // on): in the sun pass (`small`; lamps' shadows keep their own lamp's width), a blocker that is a character's body or
    // a cut-out's card (grass, plants, leaves) counts as at least -gate.x units away, so the soft-edge filter widens its
    // shadow as it would a farther one's.
    float card = -1;
    if (casters.x) {
        RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
        q.TraceRayInline(scene, cutouts ? RAY_FLAG_NONE : RAY_FLAG_CULL_NON_OPAQUE, PICTURE_RAYS, ray);
        while (q.Proceed())
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
                ++candidates;
                if (q.CandidateInstanceIndex() != own && q.CandidateInstanceContributionToHitGroupIndex() > fade &&
                    casts(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(),
                          q.CandidateTriangleBarycentrics(), footprint * length(q.CandidateObjectRayDirection())))
                    q.CommitNonOpaqueTriangleHit(), card = q.CandidateTriangleRayT();
            }
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            hit = true;
            ray.TMax = distance = q.CommittedRayT();
            if (small && gate.x < 0 && abs(distance - card) <= 1e-4 * distance) distance = max(distance, -gate.x);   // (a card: small)
        }
    }
    if (casters.y && ray.TMax > body_gap) {
        body_rays = 1;
        ray.TMin = max(ray.TMin, body_gap);
        RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> b;
        b.TraceRayInline(bodies, RAY_FLAG_NONE, 0xFF, ray);
        while (b.Proceed())
            if (b.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && fades.Load(b.CandidateGeometryIndex() * 4) > fade)
                b.CommitNonOpaqueTriangleHit();
        if (b.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            hit = true;
            distance = b.CommittedRayT();
            if (small && gate.x < 0) distance = max(distance, -gate.x);   // (a character: small)
        }
    }
    return hit;
}
#endif
// Lens-edge lighting's rule for the sun pass (edge_block): pixel `px` takes its block's `first` pixel's answer.
bool sun_needs(uint2 px, out float w, out bool marked) {
    const float d = depth[px], sd = sun_depth[uint3(px, 0)];
    w = view_w(d);
    marked = (asuint(sd) >> 31) != 0;
    return d < 1 && abs(abs(sd) - d) <= 2 * depth_map.w && any(sun_term[uint3(px, 0)].rgb > 0);
}
bool sun_share(uint2 first, uint2 px) {
    float wf, wp;
    bool mf, mp;
    return sun_needs(first, wf, mf) && sun_needs(px, wp, mp) && mf == mp && abs(wp - wf) <= 0.02 * wf;
}
// One pixel of the sun pass, `xy`: without soft edges the picture; with them (look_soft.hlsl) its hard shadow and
// blocker, and its tile's bits. Returns the shadow and blocker it wrote (-1: not traced; without soft edges, -1).
float2 sun_pixel(uint2 xy) {
    const uint3 id = uint3(xy, 0);
    const bool soft = gate.y > 0 && casters.w && casters.z == 0;   // soft edges: the filter writes the picture
    float4 c = soft ? float4(0, 0, 0, 0) : colour[id.xy];           // (so this pass never reads the colour then)
    const float d = depth[id.xy];
    const float3 term = sun_term[uint3(id.xy, 0)].rgb;
    const float sd = sun_depth[uint3(id.xy, 0)];
    uint rays = 0, candidates = 0, body_rays = 0;
    uint view_class = 0;      // the check view's: what the pass did here (0: left alone)
    float view_weight = 1;    // the share of the term a hit took (the view lightens a partial one)
    // An ordinary pixel turned away from the light with a term, or traced facing it by under 0.1; the ray met a blocker.
    bool turned = false, partial = false;
    float hit = 0;   // a ray returns zero or one; a shadow map can partly cover the receiver
    float2 shaded = float2(-1, 0);   // soft edges' hard shadow and its blocker (-1: not traced)
    [branch] if (casters.w) {
        // Our own sun and moon light. The surface that wrote the term is still the one shown (as below); its term is its
        // own share of the light, zero where its true face is turned from it (or, with rounded rock's cut softened, where
        // its smooth normal is), so each pixel with one is traced, whole.
        const bool ours = d < 1 && abs(abs(sd) - d) <= 2 * depth_map.w;
        const bool marked = (asuint(sd) >> 31) != 0;
        const bool termed = any(term > 0);
        if (ours && termed && casters.z != 3) {
            const int2 px = int2(id.xy);
            RayDesc ray;
            ray.Direction = light.xyz;
            ray.TMin = 0;
            ray.TMax = light.w;
            float footprint;
            bool away = false;   // our scenery's face turned from the light, with a share all the same (beyond())
            uint own = no_plant;   // a cut-out's own plant, where its cards do not shade it (self_pass, by a dither between)
            float gap = 0;         // a character's own pixel: its ray passes bodies within 0.25 units (its own limb's facets)
            if (marked) {   // a cut-out's own pixel: off its card, on the light's side; a character's: from its point, along the light
                const float w = view_w(d);
                float3 at, plane;
                if (card_at(px, w, at, plane)) {
                    ray.Origin = at + (dot(plane, light.xyz) < 0 ? -plane : plane) * (0.02 + 1e-5 * w);
                    if (self_pass > dither(id.xy + uint2(17, 59), jitter.xy))
                        own = plant_at(at, w);
                } else {
                    ray.Origin = world_point(px) + light.xyz * (0.02 + 4 * w * w * depth_map.w / abs(depth_map.x));
                    gap = 0.25;
                }
                footprint = 2 * w * size.w / projection.y;
            } else {        // our scenery: from its exact point, lifted along its true face (about 0.03 units at 1 000)
                const uint2 s = sun_surface[uint3(id.xy, 0)];
                const float w = asfloat(s.x);
                const float3 p = point_at(px, w);
                const float3 n = normalize(mul(float4(unoct(s.y), 0), inverse_view).xyz);
                away = dot(n, light.xyz) < 0;   // (then from its far side: its own triangle is not in the way)
                ray.Origin = p + (away ? -n : n) * (0.02 + 1e-5 * w);
                footprint = 2 * w * size.w / projection.y * saturate(abs(dot(n, light.xyz))) /
                            max(dot(n, normalize(inverse_view[3].xyz - p)), 0.05);
            }
            rays = 1;
#ifdef SHADOW_MAPS
            if (marked && gap == 0) {
                float distance;
                hit = map_shadow(ray.Origin, footprint, distance, true, map_spread());
                if (soft) shaded = float2(hit, distance);
            } else
#endif
            if (away) {
                float distance;
                hit = beyond(ray, footprint, id.xy, candidates, body_rays, distance);
                if (soft) shaded = float2(hit, distance);
            } else if (soft) {
                float distance;
                hit = nearest(ray, footprint, id.xy, candidates, body_rays, distance, gap, own, true, true);   // (small: the sun's)
                shaded = float2(hit, distance);
            } else
                hit = blocked(ray, footprint, id.xy, candidates, body_rays, gap, own);
        }
        if (casters.z == 2)        // sun only: our scenery's own light where it reaches, black where there is none
            c.rgb = ours ? saturate(term * (1 - hit * jitter.z)) : c.rgb;
        else if (casters.z == 3)   // no sun: everything but the sun's or moon's share
            c.rgb = ours ? saturate(c.rgb - term) : c.rgb;
        else if (hit)
            c.rgb = saturate(c.rgb - term * (hit * jitter.z));
        // Skipped (0), marked lit or shadowed (1, 2), lit or shadowed (3, 4), our scenery with no share (11).
        view_class = !ours || (!termed && marked) ? 0 : !termed ? 11 : marked ? (hit ? 2 : 1) : (hit ? 4 : 3);
    }
    // The surface that wrote the term is still the one shown (its depth as the buffer has it, within the buffer's
    // rounding): an effect or anything drawn later in front that writes no term of its own (characters write theirs,
    // L4a) leaves it alone.
    else if (d < 1 && any(term > 0) && abs(abs(sd) - d) <= 2 * depth_map.w) {
        const float w = view_w(d);
        const float error = w * w * depth_map.w / abs(depth_map.x);   // one depth step, in game units, at this distance
        const float pixel = 2 * w * size.w / projection.y;            // one pixel's width in the world at this distance
        const int2 px = int2(id.xy);
        const float3 p = world_point(px);
        RayDesc ray;
        ray.Direction = light.xyz;
        ray.TMin = 0;
        ray.TMax = light.w;
        bool traced = true;
        float weight = 1, footprint = pixel;   // a cut-out's own pixel: from its point, the whole term, the pixel's width
        if (asuint(sd) >> 31)
            ray.Origin = p + light.xyz * (0.02 + 4 * error);
        else {
            const float3 n = seen_face(px, p), eye = inverse_view[3].xyz;
            const float facing = dot(n, light.xyz);
            traced = facing > 0;
            ray.Origin = p + n * (0.02 + 4 * error);
            // Fully shadowed once the surface faces the light by more than about 6 degrees; less at the very edge,
            // where the facing from depths is least certain. Across the light the pixel on the surface is this wide.
            weight = saturate(facing * 10);
            footprint = pixel * facing / max(dot(n, normalize(eye - p)), 0.05);
            turned = !traced;
            partial = traced && weight < 1;
            if (gate.x > 0) {
                // a turned face traced past its own rock, at full weight. A face barely turned to the light
                // fades in only over the facing's own uncertainty (one depth step across one pixel, at most the 0.1
                // above): at full weight where its facing is certain, and as before far away, where a facing rebuilt
                // just above 0 can belong to a face turned from the light whose ray meets its own facet.
                weight = turned ? 1 : saturate(facing / min(0.1, error / pixel));
                if (turned) {
                    traced = true;
                    ray.Origin = p + light.xyz * (0.02 + 4 * error);
                    ray.TMin = gate.x;
                    footprint = pixel;
                }
            }
        }
        if (traced) {
            rays = 1;
            hit = blocked(ray, footprint, id.xy, candidates, body_rays);
            if (hit)
                c.rgb = saturate(c.rgb - term * (hit * jitter.z * weight));
            view_class = (asuint(sd) >> 31) ? (hit ? 2 : 1) : partial ? (hit ? 6 : 5) : (hit ? 4 : 3);
            view_weight = weight;
        }
        if (turned && casters.z) {
            // The check view's test ray from a face turned away from the light (traced above only with the turned faces'
            // rule): from just off its point toward the light, as a marked pixel's, to the nearest blocker (closest
            // hits, not the first) by the same cut-out and fade rules, the pixel's width as its footprint; from the gate
            // with the rule on, as the face's own ray.
            RayDesc test = ray;
            test.Origin = p + light.xyz * (0.02 + 4 * error);
            const float fade = dither(id.xy, jitter.xy) * 255;
            float t = -1;   // the nearest blocker's distance (-1: none)
#ifdef SHADOW_MAPS
            float found;
            if (map_shadow(test.Origin + test.Direction * test.TMin, pixel, found) > 0.5)
                t = found;
#else
            if (casters.x) {
                RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
                q.TraceRayInline(scene, RAY_FLAG_NONE, PICTURE_RAYS, test);
                while (q.Proceed())
                    if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && q.CandidateInstanceContributionToHitGroupIndex() > fade &&
                        casts(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(),
                              q.CandidateTriangleBarycentrics(), pixel * length(q.CandidateObjectRayDirection())))
                        q.CommitNonOpaqueTriangleHit();
                if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
                    test.TMax = t = q.CommittedRayT();
            }
            if (casters.y) {   // a body nearer than that
                RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> b;
                b.TraceRayInline(bodies, RAY_FLAG_NONE, 0xFF, test);
                while (b.Proceed())
                    if (b.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && fades.Load(b.CandidateGeometryIndex() * 4) > fade)
                        b.CommitNonOpaqueTriangleHit();
                if (b.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
                    t = b.CommittedRayT();
            }
#endif
            view_class = t < 0 ? 7 : t < 2 ? 8 : t < 20 ? 9 : 10;
        }
    }
    // The pass's counts, summed over the wave: one atomic each (the candidates' carry by hand, for 64 bits).
    const uint wave_rays = WaveActiveSum(rays), wave_candidates = WaveActiveSum(candidates), wave_body_rays = WaveActiveSum(body_rays);
    if (wave_rays && WaveIsFirstLane()) {
        counts.InterlockedAdd(0, wave_rays);
        uint before;
        counts.InterlockedAdd(4, wave_candidates, before);
        if (before + wave_candidates < before)
            counts.InterlockedAdd(8, 1);
        if (wave_body_rays)
            counts.InterlockedAdd(12, wave_body_rays);
    }
    if (gate.x > 0) {   // what the rule changed (the faces it shadowed), and the band facing the light by under 0.1
        const uint wave_turned = WaveActiveCountBits(turned && hit), wave_partial = WaveActiveCountBits(partial),
                   wave_partial_hit = WaveActiveCountBits(partial && hit);
        if (wave_partial && WaveIsFirstLane()) {
            counts.InterlockedAdd(20, wave_partial);
            counts.InterlockedAdd(24, wave_partial_hit);
        }
        if (wave_turned && WaveIsFirstLane())
            counts.InterlockedAdd(16, wave_turned);
    }
    if (casters.z == 1) {   // the check view: the class's colour at the pixel's own brightness (so shapes stay readable), counted
        const float3 own = colour[id.xy].rgb;
        c.rgb = view_class == 0 ? own * 0.3
                                : lerp(kViewColour[view_class], float3(1, 1, 1), 1 - view_weight) *
                                      (0.35 + 0.65 * dot(own, float3(0.2126, 0.7152, 0.0722)));
        for (uint k = 0; k < 12; ++k) {
            const uint n = WaveActiveCountBits(view_class == k);
            if (n && WaveIsFirstLane())
                counts.InterlockedAdd(32 + 4 * k, n);
        }
    }
    if (soft) {   // for look_soft.hlsl: the hard shadow and its blocker, and the tile's bits (a wave's 8 x 4 pixels lie in one tile)
        shade[id.xy] = shaded;
        const uint bits = WaveActiveBitOr(shaded.x < 0 ? 0u : (shaded.x < 1 ? 1u : 0u) | (shaded.x > 0 ? 2u : 0u));
        if (bits && WaveIsFirstLane())
            InterlockedOr(tiles[id.xy >> 4], bits);
        return shaded;
    }
    lit[id.xy] = c;
    return float2(-1, 0);
}
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (edge > 0) {   // lens-edge lighting (edge_block): a thread a 2 x 2 block, the dispatch half as wide and high
        const uint2 first = id.xy * 2;
        if (!in_picture(first)) return;
        const float2 answer = sun_pixel(first);
        const bool sharing = gate.y > 0 && casters.w && casters.z == 0 && edge_block(first);   // (soft edges: `shade`)
        for (uint k = 1; k < 4; ++k) {
            const uint2 o = block_other(first, k);
            if (!in_picture(o)) continue;
            if (sharing && sun_share(first, o)) shade[o] = answer;   // (its tile's bits: the first's, in the same tile)
            else sun_pixel(o);
        }
        return;
    }
    if (id.x < (uint)size.x && id.y < (uint)size.y) sun_pixel(id.xy);
}

// ---- Lamps and torches as our own lights ----------------------------------
// After the sun's pass (and soft edges' filter) has written the picture: where our scenery's own-light surface is still
// the one shown, each lamp within reach lights it as the game's own lamps light (its colour times its power over the
// distance squared, never more than 1 of its brightest colour), by the surface's smooth normal, fading out toward the end of
// its reach where the game cuts it off, and only where the sun pass's own ray test finds nothing between (scenery,
// cut-outs and bodies; the ray stops 1 unit short of the light's point, which often sits inside its own lamp's
// model). The game's own lamp light was left out of these pieces when they were drawn.
// Marked pixels (lamp_set.z: trees and fences, characters; each wrote the lamp surface with its marked depth): the same
// from the pixel's own point at its depth, lit by its smooth normal as the game lights it (whichever side it shows),
// its ray starting just off the point toward the lamp, as the sun's does there, and passing bodies within 0.25 units:
// a character's facet turned a little from the lamp, whose smooth normal still faces it, would otherwise take the
// shadow of its own limb in hard facets.
Texture2DArray<uint2> sun_lamps : register(t8);   // x: the surface's own colour (8:8:8, half of what a light of 1 shows) and
                                             // the fog's share (the top 8 bits); y: its smooth normal (view space)
// Each pixel's own colour as the picture layers it (lamp_set.z's bit 1; this view's slice): our scenery's own with its ground layers
// and the game's sun-lit layers blended over it (papers on a wall). The lamp surface holds the solid surface's alone, so
// a lamp lit a papered wall as bare stone and the papers vanished in its light.
Texture2DArray<float4> sun_paint : register(t9);
// Soft lamp shadows (lamp_set.w; a lamp with a width): each lamp's ray goes to its NEAREST blocker, and the program
// writes, instead of the picture: the lamps' whole light as if nothing stood in the way (`lamp_term`), the share of it
// something blocks with the penumbra's width in units there (`shade`: a lamp's width times the blocker's distance from
// the surface over its distance from the lamp, weighed by each blocked lamp's light), and the tiles' bits. Soft edges'
// filter (look_soft.hlsl) softens that share and `down_lamps` adds the light that is left to the picture.
RWTexture2D<float4> lamp_term : register(u4);
#include "look_lamps.hlsli"   // the lamps and the grid of world columns over them (b1)
// The check (lamp_more.x): each lamp the picture is lit by as a ball, 0.7 units across, at the point its light comes
// from, in the colour it gives (its own, at full brightness). Its rim says what it is: dark for a light of the game's
// where the game has it, white where it is lit from the lamp you see, green for a lamp we gave a light. Drawn over
// everything, at under half brightness where the scene stands in front of it. False: no ball at this pixel.
bool lamp_ball(uint2 px, out float3 colour) {
    colour = 0;
    const float3 eye = inverse_view[3].xyz;
    const float3 way = normalize(point_at(int2(px), 1) - eye);
    const float d = depth[px];
    const float scene = d < 1 ? length(point_at(int2(px), view_w(d)) - eye) : 1e9;
    float nearest_ball = 1e9;
    for (uint i = 0; i < lamp_set.x; ++i) {
        const float3 to = lamp_at[i].xyz - eye;
        const float along = dot(to, way), off2 = dot(to, to) - along * along;
        if (along <= 0 || off2 > 0.35 * 0.35) continue;
        const float t = along - sqrt(0.35 * 0.35 - off2);
        if (t >= nearest_ball) continue;
        nearest_ball = t;
        const float facing = saturate(dot(normalize(eye + way * t - lamp_at[i].xyz), -way));
        const float3 own = lamp_colour[i].rgb / max(max(lamp_colour[i].r, max(lamp_colour[i].g, lamp_colour[i].b)), 1e-4);
        const uint kind = lamp_kind(i);
        const float3 c = facing < 0.45 ? (kind >= 2 ? float3(0.15, 1, 0.25) : kind == 1 ? float3(1, 1, 1) : float3(0.03, 0.03, 0.03)) : own * (0.5 + 0.5 * facing);
        colour = t > scene ? c * 0.45 : c;
    }
    return nearest_ball < 1e9;
}
// The lamps' light on pixel `px` (false: none). `light`: what the picture gets: without soft shadows the lamps that
// reach it, with them every lamp in reach; then `shadow` is the share of that light something blocks and `width` the
// penumbra's width in units. `trace` false (lens-edge lighting: its block's first pixel answers for its shadow): no
// rays, every lamp in reach.
bool lamp_light(uint2 px, bool softly, bool trace, out float3 light, out float shadow, out float width) {
    light = 0;
    shadow = width = 0;
    const float d = depth[px], sd = sun_depth[uint3(px, 0)];
    const bool marked = (asuint(sd) >> 31) != 0;
    if (!(d < 1 && abs(abs(sd) - d) <= 2 * depth_map.w) || (marked && !(lamp_set.z & 1)))
        return false;   // not a surface that wrote the lamp surface, or something else covers it
    const uint2 l = sun_lamps[uint3(px, 0)];
    float3 own_colour = float3(l.x & 255, (l.x >> 8) & 255, (l.x >> 16) & 255) / 255;
    if (!any(own_colour > 0))
        return false;
    const bool glass = !marked && ((l.y >> 1) & 1) != 0;   // a lamp's glass (our scenery's mark: SceneRegistry::lamp_glass)
    if (!marked && (lamp_set.z & 2))   // (our scenery's, with its layers; marked pixels are never layered)
        own_colour = sun_paint[uint3(px, 0)].rgb;
    const float3 n = normalize(mul(float4(unoct(l.y), 0), inverse_view).xyz);
    float w, lift = 0;   // lift: a marked pixel's ray starts this far toward the lamp
    float3 p, face, card = 0;   // card: a cut-out's own plane (card_at): its ray starts off the card, on the lamp's side
    bool carded = false;
    if (marked) {
        w = view_w(d);
        p = world_point(int2(px));
        face = n;
        lift = 0.02 + 4 * w * w * depth_map.w / abs(depth_map.x);
        float3 at;
        carded = card_at(int2(px), w, at, card);
        if (carded)
            p = at;
    } else {
        const uint2 s = sun_surface[uint3(px, 0)];
        w = asfloat(s.x);
        p = point_at(int2(px), w);
        face = normalize(mul(float4(unoct(s.y), 0), inverse_view).xyz);
    }
    RayDesc ray;
    ray.Origin = p + face * (0.02 + 1e-5 * w);
    ray.TMin = 0;
    const float footprint = 2 * w * size.w / projection.y;
    float3 sum = 0;
    float taken = 0, wide = 0;   // the blocked lamps' light (red + green + blue), and the same times each one's penumbra width
    uint candidates = 0, body_rays = 0;
    // A cut-out's own plant, whose cards do not shade it (as the sun pass's).
    const uint own = trace && carded && self_pass > dither(px + uint2(17, 59), jitter.xy) ? plant_at(p, w) : no_plant;
    // The lamps that can reach this point: the wide ones and those listed for its world column (look_lamps.hlsli).
    const LampWalk walk = lamp_walk(p);
    for (uint k = 0; k < walk.count; ++k) {
        const uint i = lamp_of(walk, k);
        const float3 to = lamp_at[i].xyz - p;
        const float d2 = dot(to, to), reach = lamp_at[i].w;
        if (d2 >= reach * reach)
            continue;
        const float gap = sqrt(d2);
        const float3 way = to / max(gap, 1e-4);
        // The lamp's own glass (the pixel's mark; lamp_more.w: within how far of the flame, a float's bits; 0: off): lit
        // evenly at the lamp's full colour, whichever way it faces, as by the flame inside it, with no ray (the lantern's
        // own hood or housing stands between). Its hood is not glass: ordinary light, so no bright patch on it.
        const bool body = glass && lamp_more.w != 0 && gap <= asfloat(lamp_more.w);
        // A spell's ball of light on a character's point (look_lamps.hlsli's spell_ball): lit whichever way it faces.
        const float ball = marked && !carded ? spell_ball(i, gap) : 0;
        const float toward = body ? 1 : max(dot(n, way), ball);
        if (toward <= 0 || (!body && ball <= 0 && dot(face, way) <= 0))
            continue;
        const float edge = gap / reach, window = saturate(1 - edge * edge * edge * edge);
        // (Never more than 1 of its brightest colour, and its own colour kept: the whole light is scaled down.)
        float3 gives = lamp_colour[i].rgb * (window * window / (body ? max(max(lamp_colour[i].r, max(lamp_colour[i].g, lamp_colour[i].b)), 1e-4)
                                                                     : max(d2, 1e-2) / toward));
        gives /= max(1, max(gives.r, max(gives.g, gives.b)));
        if (ball > 0)
            gives *= spell_ball_share(i, ball);
        const float stop = lamp_stop(i);
        if (trace && !body && ball < 1 && gap > stop + 0.05 + lift) {
            if (marked)
                ray.Origin = carded ? p + (dot(card, way) < 0 ? -card : card) * (0.02 + 1e-5 * w) : p + way * lift;
            ray.Direction = way;
            ray.TMax = gap - stop - lift;
            if (softly) {
                float t;
                if (nearest(ray, footprint, px, candidates, body_rays, t, marked ? 0.25 : 0, own)) {
                    const float amount = (gives.r + gives.g + gives.b) * (1 - ball), from = t + lift;
                    taken += amount;
                    wide += amount * lamp_colour[i].w * from / max(gap - from, 0.05);
                }
            } else if (blocked(ray, footprint, px, candidates, body_rays, marked ? 0.25 : 0, own))
                gives *= ball;   // (a spell's ball keeps its share; any other light: none)
        }
        sum += gives;
    }
    if (!any(sum > 0))
        return false;
    if (softly && taken > 0) {
        shadow = saturate(taken / (sum.r + sum.g + sum.b));
        width = wide / taken;
    }
    // (a character's top byte is a mark, its fog already in its colour: look_bounce.hlsl's truth_pixel)
    const float fog = marked && !carded ? 1 : float(l.x >> 24) / 255;
    sum /= max(1, max(sum.r, max(sum.g, sum.b)) / 1.5);   // several lamps together: 1.5 at most, their colour kept
    light = 2 * own_colour * (fog * asfloat(lamp_set.y)) * sum;
    return true;
}
// Lens-edge lighting's rule for the lamps (edge_block): pixel `px` takes its block's `first` pixel's shadow (its own light
// stays its own: a lamp's reach can end between them).
bool lamp_needs(uint2 px, out float w, out bool marked) {
    const float d = depth[px], sd = sun_depth[uint3(px, 0)];
    w = view_w(d);
    marked = (asuint(sd) >> 31) != 0;
    return d < 1 && abs(abs(sd) - d) <= 2 * depth_map.w && (!marked || (lamp_set.z & 1)) && (sun_lamps[uint3(px, 0)].x & 0xFFFFFF) != 0;
}
bool lamp_share(uint2 first, uint2 px) {
    float wf, wp;
    bool mf, mp;
    return lamp_needs(first, wf, mf) && lamp_needs(px, wp, mp) && mf == mp && abs(wp - wf) <= 0.02 * wf;
}
// One pixel's lamps, `xy`. `trace` false (lens-edge lighting: its shadow is written for it): its light alone, no rays.
// Returns the shadow and penumbra width a pixel sharing its block takes ((0, 0) where no lamp lights it).
float2 lamp_pixel(uint2 xy, bool trace) {
    const bool softly = lamp_set.w != 0;
    float3 light;
    float shadow, width;
    bool some = lamp_light(xy, softly, trace, light, shadow, width);
    float3 ball;
    if (lamp_more.x && lamp_ball(xy, ball)) {   // the check: the ball in place of this pixel, which takes no lamp light
        lit[xy] = float4(ball, lit[xy].a);
        some = false;
        light = 0;
    }
    if (softly) {   // for look_soft.hlsl: every pixel says what it is (the sun's own values were in these pictures)
        if (!trace) {   // its light, none included (its shadow, written for it, is never -1)
            lamp_term[xy] = float4(some ? light : 0, 0);
            return float2(0, 0);
        }
        shade[xy] = some ? float2(shadow, width) : float2(-1, 0);
        if (some)   // (read only where a lamp lights: `compose` passes over the rest)
            lamp_term[xy] = float4(light, 0);
        const uint bits = WaveActiveBitOr(some ? (shadow > 0 ? 2u : 0u) | (shadow < 1 ? 1u : 0u) : 0u);
        if (bits && WaveIsFirstLane())
            InterlockedOr(tiles[xy >> 4], bits);
        return some ? float2(shadow, width) : float2(0, 0);
    }
    if (some) {
        const float4 c = lit[xy];
        lit[xy] = float4(saturate(c.rgb + light), c.a);
    }
    return float2(0, 0);
}
[numthreads(8, 8, 1)]
void lamps(uint3 id : SV_DispatchThreadID) {
    if (edge > 0) {   // lens-edge lighting (edge_block): a thread a 2 x 2 block, the dispatch half as wide and high
        const uint2 first = id.xy * 2;
        if (!in_picture(first)) return;
        const float2 given = lamp_pixel(first, true);
        const bool sharing = lamp_set.w != 0 && edge_block(first);   // (soft lamp shadows: `shade`)
        for (uint k = 1; k < 4; ++k) {
            const uint2 o = block_other(first, k);
            if (!in_picture(o)) continue;
            if (sharing && lamp_share(first, o)) {
                lamp_pixel(o, false);
                shade[o] = given;
            } else
                lamp_pixel(o, true);
        }
        return;
    }
    if (id.x < uint(size.x) && id.y < uint(size.y)) lamp_pixel(id.xy, true);
}

// ---- Contact shading (ambient occlusion) ----------------------------
// After the picture is written: where our scenery's own-light surface is still the one shown and nearer than gate.w,
// one short ray (gate.z units) leaves its exact point into the half-space above its true face: one of 64 ways, spread
// evenly by how much light each brings (the cosine's weight), a different one for each pixel of an 8 x 8 block, the
// same every frame. `shade` gets how near the first thing in its way is (1 at the surface, falling by the square of its
// distance to 0 at the reach, or with nothing in the way) and the pixel's view distance; -1 where no ray went. look_soft.hlsl's `occlude` takes it from there.
// Solid scenery and bodies block (the sun pass's own nearest-blocker test); trees, grass and fences do not (nearest()'s
// `cutouts`).
// The way for a pixel: its place in the 8 x 8 block, shuffled (times 37 in 64, a full turn through all of them), as one
// of 8 rings by 8 steps around, each ring turned against the last.
float3 way_of(uint2 px) {
    const uint i = (((px.x & 7) + 8 * (px.y & 7)) * 37) & 63;
    const float u = ((i & 7) + 0.5) / 8, turn = 6.2831853 * (((i >> 3) + 0.5) / 8 + 0.618034 * (i & 7));
    const float r = sqrt(u);
    return float3(r * cos(turn), r * sin(turn), sqrt(1 - u));
}
// Lens-edge lighting's rule for contact shading (edge_block): pixel `px` (at view distance `w`) takes its block's `first`
// pixel's answer.
bool ao_needs(uint2 px, out float w) {
    const float d = depth[px], sd = sun_depth[uint3(px, 0)];
    w = asfloat(sun_surface[uint3(px, 0)].x);
    return d < 1 && (asuint(sd) >> 31) == 0 && abs(sd - d) <= 2 * depth_map.w && w < gate.w;
}
bool ao_share(uint2 first, uint2 px, out float w) {
    float wf;
    w = 0;
    return ao_needs(first, wf) && ao_needs(px, w) && abs(w - wf) <= 0.02 * wf;
}
// One pixel's contact shading ray, `xy`; returns what it wrote to `shade` (-1: no ray).
// Characters too (marked pixels that are no cut-out's card), where their lamp surface was written this frame (gate.x):
// from their point along that surface's normal, their rays passing bodies within 0.05 units (a limb's neighbouring
// facets, which would shade it in patches); further off, their own arms, hats and clothes shade them as anything does.
float2 ao_pixel(uint2 xy) {
    float2 found = float2(-1, 0);
    const float d = depth[xy], sd = sun_depth[uint3(xy, 0)];
    const bool marked = (asuint(sd) >> 31) != 0;
    if (d < 1 && abs(abs(sd) - d) <= 2 * depth_map.w && (!marked || gate.x > 0)) {
        float w, lift = 0.02, gap = 0;
        float3 p, n;
        bool ray_goes = true;
        if (marked) {
            w = view_w(d);
            float3 at, plane;
            ray_goes = !card_at(int2(xy), w, at, plane);   // (a cut-out's card: none, as before)
            p = world_point(int2(xy));
            n = normalize(mul(float4(unoct(sun_lamps[uint3(xy, 0)].y), 0), inverse_view).xyz);
            // A normal behind the face the camera sees (a book's page whose normal points into the book, issue 77)
            // mirrored in front of it: its ray would start inside the model and meet it at once.
            const float3 face = seen_face(int2(xy), p);
            n = normalize(n - 2 * min(dot(n, face), 0) * face);
            lift += 4 * w * w * depth_map.w / abs(depth_map.x);
            gap = 0.05;
        } else {
            const uint2 s = sun_surface[uint3(xy, 0)];
            w = asfloat(s.x);
            p = point_at(int2(xy), w);
            n = normalize(mul(float4(unoct(s.y), 0), inverse_view).xyz);
            lift += 1e-5 * w;
        }
        if (ray_goes && w < gate.w) {
            const float3 across = normalize(cross(n, abs(n.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0)));
            const float3 along = cross(n, across);
            const float3 k = way_of(xy);
            RayDesc ray;
            ray.Origin = p + n * lift;
            ray.Direction = normalize(across * k.x + along * k.y + n * k.z);
            ray.TMin = 0;
            ray.TMax = gate.z;
            uint candidates = 0, body_rays = 0;
            float t;
            const bool hit = nearest(ray, 2 * w * size.w / projection.y, xy, candidates, body_rays, t, gap, no_plant, false);
            const float far = saturate(t / gate.z);
            found = float2(hit ? 1 - far * far : 0, w);
        }
    }
    shade[xy] = found;
    return found;
}
[numthreads(8, 8, 1)]
void occlusion(uint3 id : SV_DispatchThreadID) {
    if (edge > 0) {   // lens-edge lighting (edge_block): a thread a 2 x 2 block, the dispatch half as wide and high
        const uint2 first = id.xy * 2;
        if (!in_picture(first)) return;
        const float2 found = ao_pixel(first);
        const bool sharing = found.x >= 0 && edge_block(first);
        for (uint k = 1; k < 4; ++k) {
            const uint2 o = block_other(first, k);
            if (!in_picture(o)) continue;
            float w;
            if (sharing && ao_share(first, o, w)) shade[o] = float2(found.x, w);
            else ao_pixel(o);
        }
        return;
    }
    if (id.x < uint(size.x) && id.y < uint(size.y)) ao_pixel(id.xy);
}

// ---- Light shafts --------------------------------------------------------
// A quarter of the picture's size each way: each low pixel walks its view ray from the eye to the surface it shows (at
// most kShaftFar units; the sky: that far), kShaftStops stops, starting at one of 16 sixteenths of a stop by its place
// in a 4 x 4 block, and at each stop the sun pass's own ray says whether the light reaches that point of air (scenery,
// trees and fences, bodies). `shaft_out`: the lit share of the walk times its length over kShaftFar, the walk's
// length, and the lit share of the ground mist along it (each stop counted by how thick the mist is at its height:
// densest from 3 units below the eye, a twentieth thinner each unit up; +y is down), and the screen streaks (below).
// look_soft.hlsl's `air_light` takes it from there.
// Screen streaks (job's `streaks`; flat play only): the bright open sky near the sun's place on the screen, gathered
// along the line from this pixel toward that place and fading with each step, so the sun's light seems to spill past
// roof edges and through branches (the classic "god rays"; VanaCore's and XI on Anything's way, at this pass's own
// size, started by the same 4 x 4 pattern as the walk). Painted on the picture, not in the world: nothing with the sun
// behind the eye, and it need not agree with the traced shadows.
// Halos round lamps and torches (job's `halos`; `shaft_out`'s second picture): each lamp's light scattered toward the
// eye by the air along this pixel's view ray, worked out without rays (XI on Anything's idea): the light a point gives
// the air falls with the square of the distance, so along a straight line it adds up to a closed form (an arc
// tangent), here over the part of the line within kHaloReach units of the lamp and in front of the pixel's own
// surface, fading to nothing at that reach across the line. Not shadowed: a wall in front of a lamp hides its halo
// (the line ends there), one beside it does not.
RWTexture2DArray<float4> shaft_out : register(u5);
static const float kHaloReach = 3;
static const float kShaftFar = 300;
static const uint kShaftStops = 16;
static const float kStarts[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
[numthreads(8, 8, 1)]
void shafts(uint3 id : SV_DispatchThreadID) {
    const uint2 small = (uint2(size.xy) + 3) / 4;
    if (id.x >= small.x || id.y >= small.y)
        return;
    const int2 px = min(int2(id.xy) * 4 + 2, int2(size.xy) - 1);
    const float d = depth[px];
    const float3 eye = inverse_view[3].xyz;
    const float3 per_w = point_at(px, 1) - eye;   // along the view ray, a unit of view distance
    const float stretch = length(per_w);
    const float walk = d < 1 ? min(view_w(d) * stretch, kShaftFar) : kShaftFar;
    const float3 way = per_w / stretch;
    const float start = (kStarts[(id.x & 3) + 4 * (id.y & 3)] + 0.5) / 16;
    RayDesc ray;
    ray.Direction = light.xyz;
    ray.TMin = 0;
    ray.TMax = light.w;
    uint candidates = 0, body_rays = 0;
    float reached = 0, mist = 0, mist_lit = 0;
    const uint stops = edge_block(uint2(px)) ? kShaftStops / 2 : kShaftStops;   // lens-edge lighting: half beyond its angle
    for (uint i = 0; i < stops; ++i) {
        const float t = (i + start) / stops * walk;
        ray.Origin = eye + way * t;
        const float thick = exp(-0.05 * clamp(3 + eye.y - ray.Origin.y, -40, 400));
        mist += thick;
        const float visible = 1 - blocked(ray, 8 * (t / stretch) * size.w / projection.y, uint2(px), candidates, body_rays);
        reached += visible;
        mist_lit += thick * visible;
    }
    float streak = 0;
    if (streaks > 0) {
        const float3 toward = mul((float3x3)inverse_view, light.xyz);   // the way toward the light in the view's space
        const float w = toward.z / depth_map.z;   // its view distance (point_at's own arithmetic, the other way)
        if (w > 0.05) {
            const float2 ndc = float2(toward.x * projection.x + toward.z * projection.z, toward.y * projection.y + toward.z * projection.w) / w;
            const float2 sun_at = float2(0.5 + 0.5 * ndc.x, 0.5 - 0.5 * ndc.y) * size.xy;
            const float2 from = float2(px) + 0.5, stride = (sun_at - from) * (0.85 / 32);
            float weight = 1;
            for (uint k = 0; k < 32; ++k, weight *= 0.93) {
                const float2 at = from + stride * (k + start);
                if (any(at < 0) || any(at >= size.xy)) break;   // off the picture: nothing is known there
                if (depth[uint2(at)] < 1) continue;             // not the open sky
                const float close = saturate(1 - length(at - sun_at) * size.w);   // within a screen's height of the sun
                streak += weight * smoothstep(0.15, 0.6, dot(colour[uint2(at)].rgb, float3(0.299, 0.587, 0.114))) * close * close;
            }
            streak *= 0.1 * saturate(10 * (w - 0.05));   // (32 steps' weights add up to 12.9: about 1 with open sky all the way)
        }
    }
    shaft_out[uint3(id.xy, 0)] = float4(reached / stops * walk / kShaftFar, walk, mist_lit / mist, streak);
    float3 halo = 0;
    if (halos > 0) {
        for (uint i = 0; i < lamp_set.x; ++i) {
            const float3 to = lamp_at[i].xyz - eye;
            const float along = dot(to, way), across = dot(to, to) - along * along;
            const float reach = min(lamp_at[i].w, kHaloReach), r2 = reach * reach;
            if (across >= r2) continue;
            const float chord = sqrt(r2 - across), a = max(along - chord, 0), b = min(along + chord, walk);
            if (b <= a) continue;
            const float core = sqrt(across + 0.09);   // (the lamp itself about a third of a unit: no needle through its middle)
            const float fade = 1 - across / r2;
            halo += lamp_colour[i].rgb * (fade * fade * fade * (atan((b - along) / core) - atan((a - along) / core)) / core);
        }
        halo *= 0.012 * halos;   // (by eye in Lower Jeuno: a glow round each lamp, the street between them clear)
    }
    shaft_out[uint3(id.xy, 1)] = float4(halo, 0);
}
