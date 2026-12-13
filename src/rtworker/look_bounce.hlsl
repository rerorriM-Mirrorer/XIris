// bounce light. Light meters stand on world-fixed grids
// around the character (look_protocol.hpp; look_bounce_read.hlsli). Each meter looks around once, with RAYS rays in fixed
// directions, and remembers what every ray met: how far, the surface's facing and its colour (`spots`). From then on a
// meter is only re-lit: each remembered spot is asked whether the sun or moon reaches it now (one ray toward the light)
// and what the meters around it held last time (the further bounces); a ray that met nothing brings the sky's light.
// Nothing is random, so nothing flickers. Compiled at build time with the Windows SDK's dxc to shader model 6.5 (inline
// ray queries) and embedded in the helper; two programs from this one text:
//
// `meters`: one thread group per meter (64 threads), for the z rows the job names (an eighth of them a job, by turns).
// A meter new to its place (its grid followed the character), one whose turn it is (a rolling sixteenth, so a change in the
// scenery is taken up within about two seconds), or every meter (a new zone) is measured first. Then its spots are lit, its
// light by direction (the light picture: an 8 x 8 texel square, octahedral, a ring of border) is summed from them and
// blended with what it held, and for a measured meter how far it sees by direction (the reach picture, 16 x 16): to the
// nearest SOLID thing, and how much open sky it sees (the light picture's alpha: the rays that meet nothing solid, each
// by how steeply it rises, over all the rising rays; 0 under a roof, 1 in the open); a tree's, a
// plant's or a fence's cut-out brings its light but is seen past (a swaying one always in its first pose: METER_RAYS). A meter
// more than a quarter of whose rays met a solid surface's back NEAR it (within 2.6 times its grid's spacing, the
// farthest it is asked about) is inside a wall or under the ground: it holds no light and sees nothing, so nothing
// reads it. Backs farther off do not count: a meter in open air outside the modelled world (across a gap one can see
// over but not walk) sees the backs of the town's inner walls, and is no less in the open for it. The pictures read are our own copies of the shared ones as they were before this
// job (the helper brings them up to date after it), so the pass never reads what it writes.
//
// `wipe`: both pictures emptied (a zone whose scenery has not arrived: no meter knows anything, and nothing reads them).
//
// `view`: the check views, drawn over the sun pass's picture: the finest grid's meters as dots in their own light
// (dark red: a meter that holds none), or the world as a meter's ray sees it (each surface in its flat bounce colour,
// lit as its spots are; a surface met from behind in violet).
//
// `truth`: the true picture, a still reference traced from every pixel with random rays and added up while the camera
// holds still (below).
#define RAYS 128
// The meters' rays meet a swaying plant in its first pose, whatever pose the picture shows (look_scene.cpp: that
// instance has mask 2, the frame's own pose mask 1, a still shape both): a meter keeps what its rays met for sixteen
// turns, and must not keep the pose its turn happened to fall on.
#define METER_RAYS 2
RaytracingAccelerationStructure scene : register(t0);
Texture2D<float4> bounce_light : register(t1);   // the meters' light as it was before this job
Texture2D<float2> bounce_reach : register(t2);   // and how far they see
ByteAddressBuffer parts : register(t3);          // look_scene.hpp: at a shape's first view plus a part's index, its
                                                 // vertices, indices (byte offsets in the shape's buffer), stride, flags
RWTexture2D<float4> light_out : register(u0);    // the shared pictures
RWTexture2D<float2> reach_out : register(u1);
RWStructuredBuffer<uint2> spot_fills : register(u3);   // per meter and ray: the game's light on what it met (rt::Placement::fill, fill_light)
StructuredBuffer<uint2> fills : register(t4);             // by instance index: its piece's game light (LookScene::fills)
RWStructuredBuffer<uint2> spots : register(u2);  // per meter and ray: the distance (its sign bit: a back face; infinite:
                                                 // nothing met), then the facing (8 + 8 bits, octahedral) and the colour (5:6:5)
ByteAddressBuffer shapes[] : register(t0, space1);    // the scene's heap from its start, as the sun pass binds it
Texture2D<float4> images[] : register(t0, space2);
Texture2D<float> depth : register(t1, space3);        // the view: the picture's own (the sun pass's block of views)
RWTexture2D<float4> lit : register(u0, space3);       // the sun pass's picture, drawn over
SamplerState wrap : register(s0);                     // linear, wrapped
SamplerState bounce_linear : register(s1);            // linear, clamped
cbuffer job : register(b0) {
    float4 bounce_grid[3];   // each grid's first cell and its meter spacing
    int4 before[3];          // each grid's first cell when this job's rows were last lit
    float4 sun;              // toward the light (world, unit); w: there is a sun or moon
    float4 sun_colour;       // its colour as the game lights with it; w: the further bounces, 0 to 1
    float4 sky;              // the open sky's light; w: coloured bounce, 0 grey to 1 full
    uint4 rows;              // the z layers of this job (of every grid, as far as it has them): x the first, y the step;
                             // z: how often this turn has come; w: 1 every meter is new, 8 measure the quarter of them
                             // whose layer / y % 4 is w >> 4 (after the scenery changed: all of them over 32 jobs)
    float4 tune;             // x: how far a meter moves toward its new light, 0 to 1; y: the game's light made ours, how much
                             // a closed-in surface or meter takes of the game's (0: none); z: the open sky's share at which none;
                             // w (every program): how much of the shade in our scenery's painted colours is taken out (0 to 1)
    float4 bounce_middle;    // the point the grids are centred on; w: each grid's middle, in cells up or down from it
    // The view:
    row_major float4x4 inverse_view;   // view space to world space, row vectors
    float4 projection;       // P._11, P._22, P._31, P._32
    float4 depth_map;        // P._43, P._34*P._33, P._34
    float4 size;             // width, height, 1/width, 1/height
    float4 jitter;           // the shift the world draws took (render pixels)
    uint4 show;              // x: 1 the meters as dots, 2 the world as a ray sees it, 3 the true picture; with 3, y: add to
                             // its sum (0: start it over), z: the frame's random numbers, w: characters cast
    uint4 true_job;          // the true picture: x the game's fog colour (D3DCOLOR), y the sun's or moon's radius (radians, a
                             // float's bits), z characters and cut-outs wrote the lamp surface; w (every program): bit 0 the
                             // picture before effects is there; bit 1: a mirror shows what is in the picture as the game
                             // drew it (truth_seen); bits 2 to 6: the sky's rings (sky_rings); bit 7: surface shine by the
                             // surface (truth_shine)
    float4 least;            // the true picture and path tracing: the least light anywhere (minimum brightness), a colour;
                             // w: the dial on the light that comes by a bounce (the true picture: 1)
    uint4 traced_job;        // path tracing: x the bounces traced before the light meters are read (1 to 3; bit 8, the true
                             // picture's too: each pixel's own colour as layered is there, view_paint); y a check view
                             // (look_protocol.hpp's TracedView...); z the dial on characters' light (a float's bits); w how
                             // many lamps a pixel picks at random (0: a ray to every lamp in reach, as the true picture)
    float4 traced_dials;     // x, y: contact shading's strength and reach on the least light (the picture's own dials);
                             // z: surface shine on our scenery (0: matte, as the game draws it; to 1); w: its roughness
    float4 traced_more;      // x: unused; y to w: the frame's first three fog colours (as bits, 0x00RRGGBB; Slot::traced_fog)
    float4 sky_rings[16];    // the game's own sky by height (true_job.w's bits 2 to 6: how many; under 2: none): each ring
                             // of its dome from the horizon up, its colour over the dome's mean as a level floor takes it;
                             // w: its elevation, 0 the horizon to 1 overhead
    float4 water_box[16];    // the water's surface (water_set.x pieces, 16 at most): each one's box on the ground (min
    float4 water_height[4];  // x, min z, max x, max z) and its height in the world (one a component); water_set.y: its
    float4 water_set;        // mirror's strength (0: none)
    float4 cave;             // x: how much of the zone's light is a cave's fixed one (the game's own marker), 0 the sun and moon
                             // to 1: every spot counts that much closed in for the game's light made ours (tune.y);
                             // path tracing: an HDR world's dials (1: as the game draws it), y the sun's or moon's share
                             // on a lit surface, z the open sky
};
#define LOOK_VIEW
#include "look_common.hlsli"   // (view_w, point_at, card_shown, unoct, hash, effects; PICTURE_RAYS: the pose the picture shows)
#include "look_lamps.hlsli"   // the lamps and torches, as the picture has them (b1; the meters' dial: lamp_more.y)
#include "look_bounce_read.hlsli"

// The game's cut-out rule on a candidate triangle (look_sun.hlsl's `casts`), its texture at the level of `footprint`
// units across.
bool cut_out(uint first, uint part, uint primitive_index, float2 bary, float footprint) {
    const ByteAddressBuffer b = shapes[NonUniformResourceIndex(first)];
    const uint4 r = b.Load4(part * 32);   // its record: vertices, indices, stride, texture
    const uint3 v = r.x + b.Load3(r.y + primitive_index * 12) * r.z;
    const float3 w = float3(1 - bary.x - bary.y, bary.x, bary.y);
    const float alpha = dot(float3(b.Load(v.x + 24) >> 24, b.Load(v.y + 24) >> 24, b.Load(v.z + 24) >> 24), w) / 255;
    float texel = 1;
    if (r.w != 0xFFFFFFFF) {
        const float2 uv = asfloat(b.Load2(v.x + 28)) * w.x + asfloat(b.Load2(v.y + 28)) * w.y + asfloat(b.Load2(v.z + 28)) * w.z;
        const float density = asfloat(b.Load(part * 32 + 16));
        texel = images[NonUniformResourceIndex(first + 1 + r.w)].SampleLevel(wrap, uv, log2(max(footprint * density, 1e-6))).a;
    }
    return floor(saturate(4 * alpha * texel) * 255 + 0.5) > 96.5;
}
// What a ray meets first: a cut-out's triangle by the game's rule (at a quarter of a unit across), where it casts at
// more than half strength.
struct Spot {
    bool met, back;  // back: the SOLID thing that way shows its back (below)
    float t;
    float sight;     // how far the meter sees that way: to the nearest solid thing (`reach`: none)
    float3 facing;   // the triangle's own plane, turned toward where the ray came from
    float3 colour;   // what one unit of light on it shows: twice its texture's average times its painted colour
    uint2 fill;      // the game's own light on its piece (rt::Placement::fill, fill_light)
};
// `spread` (path tracing's mirror ray; 0: the surface's average colour, as every other ray takes it): the surface's own
// texture where the ray lands, where its shape sent it, at the level of a spot `spread` times the way from the eye
// (`lead` and the ray's own length) across.
Spot nearest(float3 from, float3 way, float reach, uint mask = METER_RAYS, float spread = 0, float lead = 0) {
    RayDesc ray;
    ray.Origin = from;
    ray.Direction = way;
    ray.TMin = 0;
    ray.TMax = reach;
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, mask, ray);
    while (q.Proceed())
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && q.CandidateInstanceContributionToHitGroupIndex() >= 128 &&
            cut_out(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(),
                    0.25 * length(q.CandidateObjectRayDirection())))
            q.CommitNonOpaqueTriangleHit();
    Spot s;
    s.met = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    s.back = false;
    s.t = 0;
    s.sight = reach;
    s.facing = -way;
    s.colour = 0.5;
    s.fill = 0;   // (both)
    if (s.met) {
        s.t = s.sight = q.CommittedRayT();
        s.fill = fills[q.CommittedInstanceIndex()];
        const uint first = q.CommittedInstanceID();
        if (first != 0xFFFFFF) {   // (a shape without its views only blocks: mid grey, facing the ray)
            const uint4 part = parts.Load4((first + q.CommittedGeometryIndex()) * 16);
            const ByteAddressBuffer b = shapes[NonUniformResourceIndex(first)];
            const uint3 v = part.x + b.Load3(part.y + q.CommittedPrimitiveIndex() * 12) * part.z;
            const float3 p0 = asfloat(b.Load3(v.x)), p1 = asfloat(b.Load3(v.y)), p2 = asfloat(b.Load3(v.z));
            const float3 n = mul(cross(p1 - p0, p2 - p0), (float3x3)q.CommittedWorldToObject3x4());
            if (dot(n, n) > 0) s.facing = normalize(dot(n, way) > 0 ? -n : n);
            // The side our raster would not draw (the instance's winding is the raster's: look_scene.cpp).
            s.back = !(part.w & 1) && !q.CommittedTriangleFrontFace();
            const float2 bary = q.CommittedTriangleBarycentrics();
            const float3 w = float3(1 - bary.x - bary.y, bary.x, bary.y);
            const uint3 c = uint3(b.Load(v.x + 24), b.Load(v.y + 24), b.Load(v.z + 24));   // painted: blue, green, red, alpha
            float3 painted = float3(dot(float3((c >> 16) & 255), w), dot(float3((c >> 8) & 255), w), dot(float3(c & 255), w)) / 255;
            // The painted colours' dial (tune.w: how much of their shade is taken out), as our scenery draws them
            // (scenery_renderer.cpp's vs_own): solid scenery's paint darker than the game's neutral grey, brightened
            // toward it with its hue kept; a cut-out keeps its own.
            if (tune.w > 0 && q.CommittedInstanceContributionToHitGroupIndex() == 0) {
                const float shade = 2 * dot(painted, float3(0.299, 0.587, 0.114));
                if (shade < 1) painted *= 1 + tune.w * (1 / max(shade, 0.05) - 1);
            }
            float3 texel = float3(part.w >> 24, (part.w >> 16) & 255, (part.w >> 8) & 255) / 255;
            const uint image = (part.w >> 1) & 127;   // its texture among the shape's, plus 1 (0: none sent)
            if (spread > 0 && image) {
                const float2 u0 = asfloat(b.Load2(v.x + 28)), u1 = asfloat(b.Load2(v.y + 28)), u2 = asfloat(b.Load2(v.z + 28));
                const Texture2D<float4> t = images[NonUniformResourceIndex(first + image)];
                float2 texels;
                t.GetDimensions(texels.x, texels.y);
                // (texels a unit over this triangle, in the shape's own space: the ray's length there scales the spot)
                const float area = length(cross(p1 - p0, p2 - p0));
                const float covered = abs((u1.x - u0.x) * (u2.y - u0.y) - (u2.x - u0.x) * (u1.y - u0.y)) * texels.x * texels.y;
                const float across = spread * (lead + s.t) * length(q.CommittedObjectRayDirection()) * sqrt(covered / max(area, 1e-12));
                texel = t.SampleLevel(wrap, u0 * w.x + u1 * w.y + u2 * w.z, log2(max(across, 1e-6))).rgb;
            }
            s.colour = saturate(2 * texel * painted);
        }
        // A cut-out (a tree, a plant, a fence: its instance carries its fade, a solid one 0) brings its light, but it is
        // no wall: the meter sees past it, and is not inside it. Its sight and the back it may be shown are the solid
        // thing's behind, by one more ray that passes every cut-out. (A meter among a bush's twigs took each twig for a
        // wall, and the ground behind it lost and regained that meter's light as the bush swayed.)
        if (q.CommittedInstanceContributionToHitGroupIndex() != 0) {
            RayQuery<RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> solid;
            solid.TraceRayInline(scene, RAY_FLAG_NONE, mask, ray);
            solid.Proceed();
            s.sight = reach;
            s.back = false;
            if (solid.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
                s.sight = solid.CommittedRayT();
                const uint behind = solid.CommittedInstanceID();
                if (behind != 0xFFFFFF)
                    s.back = !(parts.Load4((behind + solid.CommittedGeometryIndex()) * 16).w & 1) && !solid.CommittedTriangleFrontFace();
            }
        }
    }
    return s;
}
// The width a shadow ray reads a cut-out's texture at (cut_out): path tracing's own pixel's rays toward the sun, moon and
// lamps take the pixel's, as the picture's (look_sun.hlsl's casts; truth_pixel sets it while they are cast); a bounce's
// point, with no pixel, a quarter of a unit. The meters keep a quarter of a unit and half the fade on purpose: no pixel,
// and a meter keeps what its rays met for many frames, where a random fade would freeze one draw of it.
static float shadow_footprint = 0.25;
// Something stands between `from` and the light (`reach` units along `way`; the sun and moon: as far as rays go).
// `fade`: a fading cut-out casts where its fade is above it (path tracing: a random number a ray, as the picture's dither).
bool shaded(float3 from, float3 way, float reach = 4000, uint mask = METER_RAYS, float fade = 127.5) {
    RayDesc ray;
    ray.Origin = from;
    ray.Direction = way;
    ray.TMin = 0;
    ray.TMax = reach;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, mask, ray);
    while (q.Proceed())
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && q.CandidateInstanceContributionToHitGroupIndex() > fade &&
            cut_out(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(),
                    shadow_footprint * length(q.CandidateObjectRayDirection())))
            q.CommitNonOpaqueTriangleHit();
    return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}
// The same for a face turned from the light that still carries a share (rounded rock's softened cut), as the sun pass's
// beyond(): `from` is on the face's far side, inside its own rock, and the backs of solid faces met are passed (up to
// four: the rock's own way out), so only what stands in the open between the rock and the light blocks it.
bool shaded_beyond(float3 from, float3 way, float reach, uint mask, float fade = 127.5) {
    RayDesc ray;
    ray.Origin = from;
    ray.Direction = way;
    ray.TMin = 0;
    ray.TMax = reach;
    for (uint pass = 0; pass < 5; ++pass) {
        RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
        q.TraceRayInline(scene, RAY_FLAG_NONE, mask, ray);
        while (q.Proceed())
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && q.CandidateInstanceContributionToHitGroupIndex() > fade &&
                cut_out(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(),
                        shadow_footprint * length(q.CandidateObjectRayDirection())))
                q.CommitNonOpaqueTriangleHit();
        if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
            return false;
        if (pass == 4 || q.CommittedInstanceContributionToHitGroupIndex() != 0 || q.CommittedTriangleFrontFace())
            return true;
        ray.TMin = q.CommittedRayT() + 1e-3;   // a solid face from behind: on from just past it
    }
    return true;
}
// The sky's light from direction `way`: the sky above the horizon, nothing from below it (up is -y).
float3 sky_from(float3 way) { return sky.rgb * saturate(0.5 - 8 * way.y); }
// The sky by direction, as the meters' rays and path tracing's see it. Where the game drew its sky dome this frame, the
// dome's own colours by height (sky_rings: the hour's and the weather's, as the game blended them), each over the dome's
// mean, so a level floor's light stays exactly as one colour gave it and only walls, slopes and shade take the horizon's
// or the zenith's hue. Without a dome (indoors): toward the horizon the hue of the game's haze (the frame's fog colour)
// at the sky light's own brightness, and overhead what keeps a level floor's light as it was (over the dome a third of
// it comes from the horizon's colour, two thirds from overhead).
float3 truth_sky(float3 way) {
    const float3 flat = sky_from(way);
    const uint rings = (true_job.w >> 2) & 31;
    if (rings >= 2) {
        const float e = asin(saturate(-way.y)) * (2 / 3.14159265);   // (+y is down)
        float3 c = sky_rings[rings - 1].rgb;
        if (e <= sky_rings[0].w) c = sky_rings[0].rgb;
        else
            for (uint i = 1; i < rings; ++i)
                if (e <= sky_rings[i].w) {
                    c = lerp(sky_rings[i - 1].rgb, sky_rings[i].rgb, (e - sky_rings[i - 1].w) / max(sky_rings[i].w - sky_rings[i - 1].w, 1e-5));
                    break;
                }
        return flat * c;
    }
    const uint f = true_job.x;
    const float3 haze = float3((f >> 16) & 255, (f >> 8) & 255, f & 255) / 255;
    const float3 grey = float3(0.299, 0.587, 0.114);
    const float bright = dot(haze, grey);
    if (bright < 0.02) return flat;
    const float3 level = dot(sky.rgb, grey) * haze / bright;
    const float3 over = max(1.5 * sky.rgb - 0.5 * level, 0);
    return lerp(level, over, saturate(-way.y)) * saturate(0.5 - 8 * way.y);   // (+y is down)
}
// The light a lit surface sends back: its colour (toward grey by the colour dial) times the sun or moon where it
// reaches the spot and what the meters there held last time; and, with the game's own light made ours (tune.y), the
// game's ambient on its piece (`fill`, rt::Placement::fill) as far as the spot is closed in (the meters round it see no
// open sky, bounce_closed at tune.z): the light the game invents for a closed room or a cave, from all round (its
// directional part comes to the meters from its own way: meters()). That one is sent as the game gives it, not as the
// surface's colour reflects it, less what the further bounces add back of it (its colour times their dial), so a
// closed room's meters read the game's own light whatever its walls' colour (sent as reflected, Fei'Yin's pale rock
// made it four times the game's, the Metalworks' dark stone half); the meters gather it like any other light,
// so it reaches into corners and changes smoothly through doorways as ours does. The directional part the surface takes
// from the meters (its piece's, `fill.y`, by how squarely it faces its way) it sends on less the same way: the game's
// directional light arrives once (sent on at their colour, Fei'Yin's pale rock came out at 94 against the game's 54).
// `given`: that light, for a spot facing `facing` of colour `colour` on a piece whose game light is `fill`, where the meters
// hold `met` and see `open` of the sky (path tracing's bounces send it too).
float3 fill_given(float3 facing, float3 colour, uint2 fill, float4 met, float open) {
    const float closed = tune.y * max(bounce_closed(met, open, tune.z), cave.x * met.a);   // (in a cave every known spot)
    float3 given = closed * float3(fill.x & 255, (fill.x >> 8) & 255, (fill.x >> 16) & 255) / 127.5 * saturate(1 - colour * sun_colour.w);
    if (fill.y)
        given -= closed * colour * sun_colour.w *
                 float3((fill.y >> 16) & 31, (fill.y >> 21) & 63, fill.y >> 27) / float3(31, 63, 31) * 2 *
                 max(dot(facing, bounce_unoct(float2(fill.y & 255, (fill.y >> 8) & 255) / 255 * 2 - 1)), 0);
    return given;
}
// The colour light takes from what it bounced off, toward grey by the colour dial (Color Bleeding: sky.w).
float3 bleed(float3 colour) { return lerp(dot(colour, float3(0.299, 0.587, 0.114)), colour, sky.w); }
float3 spot_light(float3 at, float3 facing, float3 colour, float t, uint2 fill) {
    colour = bleed(colour);
    float3 light = 0, given = 0;
    const float toward = dot(facing, sun.xyz);
    if (sun.w > 0.5 && toward > 0 && !shaded(at + facing * (0.02 + 0.002 * t), sun.xyz))
        light = sun_colour.rgb * toward;
    // (not in the job that lights every meter anew: nothing sound to read yet)
    if (!(rows.w & 1) && (sun_colour.w > 0 || (tune.y > 0 && any(fill)))) {
        float open;
        const float4 met = bounce_read(at, facing, facing, open);
        light += sun_colour.w * met.rgb;
        if (tune.y > 0 && any(fill)) given = fill_given(facing, colour, fill, met, open);
    }
    // Lamps and torches: each one within reach lights the spot as the game's own lamps light (its colour times its
    // power over the distance squared, and never more than 1 of its brightest colour, as the game's lit corners are capped),
    // fading out toward the end of its reach where the game cuts it off, and only where nothing stands between. The
    // ray stops 1 unit short of the light's point, which often sits inside its own lamp's model (lamp_stop: a crystal's
    // light, as wide as the crystal, at its edge). Together at most 1.5 of their brightest colour, as the picture's lamp
    // pass and path tracing take them (a spot under several lamps sent on more light than the picture showed on it).
    // (Those that can reach the spot: the wide ones and its world column's, look_lamps.hlsli.)
    const LampWalk walk = lamp_walk(at);
    const float lamp_dial = asfloat(lamp_more.y);
    float3 lamps = 0;
    for (uint k = 0; lamp_dial > 0 && k < walk.count; ++k) {
        const uint i = lamp_of(walk, k);
        const float3 to = lamp_at[i].xyz - at;
        const float d2 = dot(to, to), reach = lamp_at[i].w;
        if (d2 >= reach * reach) continue;
        const float d = sqrt(d2);
        const float3 way = to / max(d, 1e-4);
        const float toward_lamp = dot(facing, way);
        if (toward_lamp <= 0) continue;
        const float stop = lamp_stop(i);
        if (d > stop + 0.05 && shaded(at + facing * (0.02 + 0.002 * t), way, d - stop)) continue;
        const float edge = d / reach, window = saturate(1 - edge * edge * edge * edge);
        float3 gives = lamp_colour[i].rgb * (toward_lamp * window * window / max(d2, 1e-2));
        lamps += gives / max(1, max(gives.r, max(gives.g, gives.b)) / lamp_most(i));   // (its own colour kept, to its ceiling)
    }
    light += lamp_dial * lamps / max(1, max(lamps.r, max(lamps.g, lamps.b)) / 1.5);
    return max(colour * light + given, 0);
}
uint2 pack(Spot s) {
    if (!s.met) return uint2(0x7F800000, 0);
    const uint2 e = uint2(saturate(bounce_oct(s.facing) * 0.5 + 0.5) * 255 + 0.5);
    const uint3 c = uint3(s.colour * float3(31, 63, 31) + 0.5);
    return uint2(asuint(s.t) | (s.back ? 0x80000000u : 0u), e.x | e.y << 8 | c.r << 16 | c.g << 21 | c.b << 27);
}
// Ray `i`'s direction: RAYS points spread evenly over the sphere (a Fibonacci spiral), the same for every meter.
float3 ray_way(uint i) {
    const float y = 1 - (2 * i + 1) / float(RAYS), r = sqrt(saturate(1 - y * y)), a = 2.39996323 * i;
    return float3(r * cos(a), y, r * sin(a));
}
// The direction of texel `px` of a square of `tile` texels: its border ring takes the direction of the texel the filter
// meets across the octahedron's edge.
float3 square_way(uint2 px, float tile) {
    float2 e = (float2(px) - 0.5) / (tile - 2) * 2 - 1;
    if (abs(e.x) > 1) e = float2((e.x > 0 ? 1 : -1) * (2 - abs(e.x)), -e.y);
    if (abs(e.y) > 1) e = float2(-e.x, (e.y > 0 ? 1 : -1) * (2 - abs(e.y)));
    return bounce_unoct(e);
}
groupshared float3 g_light[RAYS];   // each ray's light, its direction, and its distance for the reach picture
groupshared float3 g_way[RAYS];
groupshared float g_far[RAYS];
groupshared uint g_backs[64];       // the back faces each thread's rays met
groupshared float4 g_aim[64];       // ... the game's directional light on what they met: the way toward it by its
groupshared float4 g_shine[64];     // brightness, and its colour (summed; w: how many they met)
groupshared float2 g_sky[64];       // ... and its rising rays' open sky and their weight (measured meters only)
[numthreads(64, 1, 1)]
void meters(uint3 group : SV_GroupID, uint thread : SV_GroupIndex) {
    // One dispatch for every grid at the finest grid's size: a coarser grid's group past its own size has nothing to do.
    const int g = group.z;
    const int3 count = kBounceCount[g];
    const int3 place = int3(group.x % uint(count.x), group.x / uint(count.x), rows.x + group.y * rows.y);
    if (group.x >= uint(count.x * count.y) || place.z >= count.z)
        return;
    const uint2 square = bounce_place(place, g);
    const uint2 light_square = square * BOUNCE_LIGHT_TILE;
    const uint2 reach_square = square * BOUNCE_REACH_TILE;
    // The world cell this place holds now: the one within the grid that wraps to it.
    const int3 first = int3(bounce_grid[g].xyz);
    const int3 cell = first + ((place - first) & (count - 1));
    const float spacing = bounce_grid[g].w;
    const float3 at = bounce_meter(cell, spacing);
    uint meter = uint(place.z * count.x * count.y) + group.x;   // after the finer grids' meters (bounce_meter_base)
    for (int k = 0; k < g; ++k)
        meter += uint(kBounceCount[k].x * kBounceCount[k].y * kBounceCount[k].z);
    const bool fresh = (rows.w & 1) || any(cell < before[g].xyz) || any(cell >= before[g].xyz + count);
    const bool settling = (rows.w & 8) && ((uint(place.z) / rows.y) & 3) == ((rows.w >> 4) & 3);
    const bool measure = fresh || settling || ((uint(cell.x + cell.y * 7 + cell.z * 13) + rows.z) & 15) == 0;
    const float cap = 2.6 * spacing;   // the reach picture's longest distance: a little over the farthest point a meter is asked about
    uint backs = 0;
    float2 sky_seen = 0;
    float3 aim = 0, shine = 0;
    float met_count = 0;
    for (uint k = 0; k < RAYS / 64; ++k) {
        const uint r = thread * (RAYS / 64) + k;
        const float3 way = ray_way(r);
        uint2 spot;
        uint2 fill;
        float sight = 4000;   // (read only when measured: the reach picture is written then)
        if (measure) {
            const Spot s = nearest(at, way, 4000);
            spot = pack(s);
            fill = s.fill;
            sight = s.sight;
            spots[meter * RAYS + r] = spot;
            spot_fills[meter * RAYS + r] = fill;
            const float rising = saturate(-way.y);   // (up is -y)
            sky_seen += float2(s.sight >= 4000 ? rising : 0, rising);   // nothing solid that way: open sky, past any leaves
        } else {
            spot = spots[meter * RAYS + r];
            fill = spot_fills[meter * RAYS + r];
        }
        const float t = asfloat(spot.x & 0x7FFFFFFF);
        float3 light = 0;
        float far = min(sight, cap);
        if ((spot.x & 0x7FFFFFFF) == 0x7F800000)
            light = truth_sky(way);
        else if (spot.x >> 31) {   // a back face: no light, and a short sight (so the meter is not trusted through it)
            far = min(0.2 * sight, cap);
            if (t < cap) ++backs;   // (counted toward "inside a wall" only this near: a town seen from outside is all backs)
        } else {
            light = spot_light(at + way * t, bounce_unoct(float2(spot.y & 255, (spot.y >> 8) & 255) / 255 * 2 - 1),
                               float3((spot.y >> 16) & 31, (spot.y >> 21) & 63, spot.y >> 27) / float3(31, 63, 31), t, fill);
            if (fill.y) {   // the game's directional light on what it met
                const float3 c = float3((fill.y >> 16) & 31, (fill.y >> 21) & 63, fill.y >> 27) / float3(31, 63, 31) * 2;
                aim += dot(c, float3(0.299, 0.587, 0.114)) * bounce_unoct(float2(fill.y & 255, (fill.y >> 8) & 255) / 255 * 2 - 1);
                shine += c;
            }
            met_count += 1;
        }
        g_light[r] = light;
        g_way[r] = way;
        g_far[r] = far;
    }
    g_backs[thread] = backs;
    g_sky[thread] = sky_seen;
    g_aim[thread] = float4(aim, 0);
    g_shine[thread] = float4(shine, met_count);
    GroupMemoryBarrierWithGroupSync();
    uint back = 0;
    float2 sky_all = 0;
    float4 aim_all = 0, shine_all = 0;
    for (uint i = 0; i < 64; ++i)
        back += g_backs[i], sky_all += g_sky[i], aim_all += g_aim[i], shine_all += g_shine[i];
    const bool buried = back * 4 > RAYS;
    {   // The meter's light toward this thread's texel: the rays' light, each by how squarely it arrives (4 / RAYS: the
        // sphere's area over the rays, over pi), blended with what the meter held.
        const uint2 px = uint2(thread & 7, thread >> 3);
        const float3 n = square_way(px, BOUNCE_LIGHT_TILE);
        float3 sum = 0;
        for (uint r = 0; r < RAYS; ++r)
            sum += g_light[r] * max(dot(n, g_way[r]), 0);
        float3 light = buried ? 0 : sum * (4.0 / RAYS);
        const float4 held = bounce_light[light_square + px];
        // The open sky it sees: measured now, or as it was (a fresh meter is always measured).
        const float open = !measure ? held.a : buried ? 0 : sky_all.x / max(sky_all.y, 1e-6);
        // The game's light made ours, its directional part: where the meter sees no open sky (fading to none at tune.z's
        // share of it), the game's directional light on the pieces its rays met (their colours on average, the way
        // toward them by brightness) arrives from its own way, this texel taking it by how squarely it faces that way,
        // as the game lights a surface by it: a floor under a light from above takes all of it, a wall or a character's
        // back none (from all round, it lit them with the whole room: the Metalworks' lift car 78 against the game's 48).
        if (!buried && tune.y > 0 && shine_all.w > 0 && dot(aim_all.xyz, aim_all.xyz) > 0)
            light += tune.y * max(1 - smoothstep(0, tune.z, open), cave.x) * shine_all.rgb / shine_all.w *
                     max(dot(n, normalize(aim_all.xyz)), 0);
        if (!fresh) light = lerp(held.rgb, light, tune.x);
        light_out[light_square + px] = float4(light, open);
    }
    if (measure)   // How far it sees toward each of this thread's four texels: the rays near that direction, on average.
        for (uint j = 0; j < 4; ++j) {
            const uint2 px = uint2((thread * 4 + j) & 15, (thread * 4 + j) >> 4);
            const float3 n = square_way(px, BOUNCE_REACH_TILE);
            float3 sum = 0;   // weight, distance, distance squared
            for (uint r = 0; r < RAYS; ++r) {
                float w = max(dot(n, g_way[r]), 0);
                w *= w, w *= w, w *= w, w *= w;   // the 16th power: a cone of about 17 degrees
                sum += w * float3(1, g_far[r], g_far[r] * g_far[r]);
            }
            reach_out[reach_square + px] = buried || sum.x <= 0 ? float2(0, 0) : sum.yz / sum.x;
        }
}

[numthreads(8, 8, 1)]
void wipe(uint3 id : SV_DispatchThreadID) {   // over the reach picture's size (the larger)
    if (id.x < BOUNCE_ROW_SQUARES * BOUNCE_LIGHT_TILE && id.y < BOUNCE_ROWS * BOUNCE_LIGHT_TILE)
        light_out[id.xy] = 0;
    reach_out[id.xy] = 0;
}

[numthreads(8, 8, 1)]
void view(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)size.x || id.y >= (uint)size.y) return;
    const float3 eye = inverse_view[3].xyz;
    const float3 through = point_at(int2(id.xy), 1) - eye;
    const float3 way = normalize(through);
    if (show.x == 2) {   // the world as a meter's ray sees it
        const Spot s = nearest(eye, way, 4000);
        const float3 c = !s.met ? truth_sky(way) : s.back ? float3(0.35, 0, 0.5) : spot_light(eye + way * s.t, s.facing, s.colour, s.t, s.fill);
        lit[id.xy] = float4(saturate(c), 1);
        return;
    }
    // The finest grid's meters as dots: the ray walks the grid cell by cell (cells centred on their meters) up to the
    // surface the picture shows, and stops at the first meter's ball it meets.
    const float d = depth[id.xy];
    const float surface = d < 1 ? length(through) * view_w(d) : 4000;
    const float spacing = bounce_grid[0].w, radius = 0.1 * spacing;
    const float3 start = eye / spacing - kBounceAt + 0.5, step_way = way / spacing;
    int3 cell = int3(floor(start));
    const int3 dir = int3(step_way.x > 0 ? 1 : -1, step_way.y > 0 ? 1 : -1, step_way.z > 0 ? 1 : -1);
    const float3 each = abs(1 / step_way);
    float3 next = (float3(cell) + float3(dir.x > 0 ? 1 : 0, dir.y > 0 ? 1 : 0, dir.z > 0 ? 1 : 0) - start) / step_way;
    float4 c = float4(lit[id.xy].rgb * 0.6, 1);
    float t = 0;
    for (uint n = 0; n < 192 && t < surface; ++n) {
        const float3 rel = float3(cell) - bounce_grid[0].xyz;
        if (all(rel >= 0) && all(rel < float3(kBounceCount[0]))) {
            const float3 off = eye - bounce_meter(cell, spacing);
            const float b = dot(off, way), disc = b * b - dot(off, off) + radius * radius;
            if (disc > 0 && -b - sqrt(disc) > 0 && -b - sqrt(disc) < surface) {
                const float3 n3 = normalize(off + way * (-b - sqrt(disc)));
                const float2 seen = bounce_reach.SampleLevel(bounce_linear, bounce_reach_at(bounce_square(cell, 0, BOUNCE_REACH_TILE), n3), 0);
                const float3 light = bounce_light.SampleLevel(bounce_linear, bounce_light_at(bounce_square(cell, 0, BOUNCE_LIGHT_TILE), n3), 0).rgb;
                c.rgb = seen.x <= 0 ? float3(0.45, 0, 0) : saturate(light);
                break;
            }
        }
        if (next.x <= next.y && next.x <= next.z) { t = next.x; next.x += each.x; cell.x += dir.x; }
        else if (next.y <= next.z) { t = next.y; next.y += each.y; cell.y += dir.y; }
        else { t = next.z; next.z += each.z; cell.z += dir.z; }
    }
    lit[id.xy] = c;
}

// ---- The true picture (show.x 3: look_protocol.hpp's BounceViewTrue) ----------------------------------------------
// A still reference for how the scene looks with its light traced all the way: no light meters, no game light, no
// minimum brightness, no filters. Each frame every pixel that shows our scenery (or a character, a tree or a fence that
// wrote the lamp surface) sends random rays from its exact point: toward a random point of the sun or moon (its size:
// soft edges' setting) and of each lamp and torch within reach, where nothing stands between (scenery, cut-outs by the
// game's rule, characters), and on in a random direction (by the cosine's weight) through up to kTruthBounces bounces,
// each bounce lit the same way (one lamp of those within reach at random, for all of them), ending in the open sky's
// light (truth_sky) where a ray leaves the world. Every surface is Lambert's (the game has no shininess) in the game's
// units: it shows its own colour (twice its texture times its painted colour) times the light on it, as our scenery's
// raster does, fogged as the game fogs it. Every other pixel (the sky, water, the game's own draws) is the game's
// picture as it came. The frames add up in `truth_sum` while the camera holds still (the helper starts the sum over when
// it moves): grainy at first, clean after a second or two. Spells and glows over our scenery are not in it.
Texture2D<float4> view_colour : register(t0, space3);         // the game's picture as it came
Texture2DArray<float4> view_sun_term : register(t2, space3);  // the sun or moon's share as the renderer wrote it (0: none here)
Texture2DArray<float> view_sun_depth : register(t3, space3);  // our scenery's depth where it wrote its surface (negated: marked)
Texture2DArray<uint2> view_surface : register(t5, space3);    // its exact view distance and true face (look_sun.hlsl's sun_surface)
Texture2DArray<uint2> view_lamps : register(t8, space3);      // its own colour, fog share and smooth normal (look_sun.hlsl's sun_lamps)
RWStructuredBuffer<float4> truth_sum : register(u0, space4);  // per pixel: the colours added up, w how many frames
RaytracingAccelerationStructure truth_bodies : register(t0, space4);   // this job's bodies (show.w: characters cast)
ByteAddressBuffer truth_fades : register(t1, space4);         // their fades by geometry (255 solid, 0 nothing)
static const uint kTruthBounces = 3;
float truth_random(inout uint state) {   // [0, 1)
    state = state * 747796405u + 2891336453u;
    return (hash(state) >> 8) * (1.0 / 16777216);
}
// `local` (x, y across, z along) turned onto `n`.
float3 truth_around(float3 n, float3 local) {
    const float3 t = normalize(cross(abs(n.x) < 0.9 ? float3(1, 0, 0) : float3(0, 0, 1), n));
    return t * local.x + cross(n, t) * local.y + n * local.z;
}
float3 truth_cosine(float3 n, inout uint rng) {   // a random way off a surface facing `n`, by the cosine's weight
    const float u = truth_random(rng), turn = 6.2831853 * truth_random(rng), r = sqrt(u);
    return truth_around(n, float3(r * cos(turn), r * sin(turn), sqrt(1 - u)));
}
float3 truth_cone(float3 axis, float radius, inout uint rng) {   // a random way within `radius` radians of `axis`
    if (!(radius > 0)) return axis;
    const float z = lerp(cos(radius), 1, truth_random(rng)), turn = 6.2831853 * truth_random(rng), r = sqrt(saturate(1 - z * z));
    return truth_around(axis, float3(r * cos(turn), r * sin(turn), z));
}
float3 truth_ball(float radius, inout uint rng) {   // a random point of a ball of `radius`
    const float z = 2 * truth_random(rng) - 1, turn = 6.2831853 * truth_random(rng), r = sqrt(saturate(1 - z * z));
    return float3(r * cos(turn), r * sin(turn), z) * (radius * pow(truth_random(rng), 1.0 / 3));
}
// Something stands between `from` and `reach` units along `way`: the scenery as the picture shows it (cut-outs by
// their rule), and with characters casting, the bodies past `body_gap` (a character's own limb near its own pixel), a
// fading one by its fade against a random number (a fading cut-out too, as the picture's dither takes both). `beyond`:
// from a turned face's far side (shaded_beyond). `skip_body`: the body that lets it through (a lamp's own:
// look_lamps.hlsli's lamp_own_body).
bool truth_blocked(float3 from, float3 way, float reach, float body_gap, inout uint rng, bool beyond = false,
                   uint skip_body = 0xFFFFFFFF) {
    const float fade = truth_random(rng) * 255;
    if (beyond ? shaded_beyond(from, way, reach, PICTURE_RAYS, fade) : shaded(from, way, reach, PICTURE_RAYS, fade)) return true;
    if (!show.w || reach <= body_gap) return false;
    RayDesc ray;
    ray.Origin = from;
    ray.Direction = way;
    ray.TMin = body_gap;
    ray.TMax = reach;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> b;
    b.TraceRayInline(truth_bodies, skip_body != 0xFFFFFFFF ? RAY_FLAG_FORCE_NON_OPAQUE : RAY_FLAG_NONE, 0xFF, ray);
    while (b.Proceed())
        if (b.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && b.CandidateGeometryIndex() != skip_body) {
            const uint f = truth_fades.Load(b.CandidateGeometryIndex() * 4);
            if (f >= 255 || f > fade)
                b.CommitNonOpaqueTriangleHit();
        }
    return b.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}
// One lamp's light on point `p` (lit by `n`, no light from behind its true `face` unless `along`), from a random point
// of its width where nothing stands between, as the picture's lamps light (look_sun.hlsl's lamp_light): its colour
// times its power over the distance squared, at most 1 of its brightest colour, fading out toward its reach. Its rays
// start `lift` off the surface (along `face`, or along the ray where the face is not sure: `along`); within a unit of
// the light's point (inside its own lamp) no ray, as there.
// (in two parts: what the lamp gives with nothing in the way, and whether something is)
// (A lamp's own glass: the pixel being lit carries the mark (truth_glass, set by truth_pixel for its own point; a bounce's
// point never): within lamp_more.w of the light (the bits of a float; 0: off) it takes it evenly at the lamp's full
// colour, whichever way it faces, and no ray is cast: look_sun.hlsl's lamp_light.)
static bool truth_glass = false;
// A cut-out's own card (truth_pixel; look_sun.hlsl's card_at): its plane, either side, while the pixel's own rays toward
// a light are cast: they start off the card on that light's side. Zero: off the true face, or along the ray (`along`).
static float3 truth_card = 0;
float3 truth_off(float3 face, float3 l, bool along) {
    return any(truth_card != 0) ? (dot(truth_card, l) < 0 ? -truth_card : truth_card) : along ? l : face;
}
bool truth_glass_body(float gap) { return truth_glass && lamp_more.w != 0 && gap <= asfloat(lamp_more.w); }
// A spell's ball of light (look_lamps.hlsli's spell_ball) on a character's pixel (truth_character, set by truth_pixel for
// its own point; a bounce's point never): lit whichever way it faces, and a ray answers only for the share beyond it.
static bool truth_character = false;
float truth_spell_ball(uint i, float gap) { return truth_character ? spell_ball(i, gap) : 0; }
float3 truth_lamp_gives(uint i, float3 p, float3 n, float3 face, bool along) {
    const float3 to = lamp_at[i].xyz - p;
    const float d2 = dot(to, to), reach = lamp_at[i].w;
    if (d2 >= reach * reach) return 0;
    const float gap = sqrt(d2);
    const float3 way = to / max(gap, 1e-4);
    const bool body = truth_glass_body(gap);
    const float ball = truth_spell_ball(i, gap);
    const float toward = body ? 1 : max(dot(n, way), ball);
    if (toward <= 0 || (!body && !along && dot(face, way) <= 0)) return 0;
    return lamp_gives(i, gap, d2, reach, toward, body) * (ball > 0 ? spell_ball_share(i, ball) : 1);
}
bool truth_lamp_blocked(uint i, float3 p, float3 face, float lift, bool along, float body_gap, inout uint rng) {
    const float3 to = lamp_at[i].xyz - p;
    const float stop = lamp_stop(i);
    if (length(to) <= stop + 0.05 + lift || truth_glass_body(length(to))) return false;
    // (inside a spell's ball, free by its share: on the mean, the ball's share plus the rest as the ray finds it)
    const float ball = truth_spell_ball(i, length(to));
    if (ball > 0)
        if (ball > truth_random(rng)) return false;
    const float3 target = to + truth_ball(0.5 * lamp_colour[i].w, rng);
    const float far = length(target);
    const float3 aim = target / max(far, 1e-4);
    // (a light wider than its 1-unit stop, a crystal's: the ray ends where it enters the light's ball, on its way to the
    // point picked within it)
    const float toward = dot(to, aim), enter = toward - sqrt(max(stop * stop - (dot(to, to) - toward * toward), 0));
    return truth_blocked(p + truth_off(face, aim, along) * lift, aim, (stop > 1 ? enter : far - 1) - lift, body_gap, rng, false,
                         lamp_own_body(i));
}
float3 truth_lamp(uint i, float3 p, float3 n, float3 face, float lift, bool along, float body_gap, inout uint rng) {
    const float3 gives = truth_lamp_gives(i, p, n, face, along);
    return any(gives > 0) && !truth_lamp_blocked(i, p, face, lift, along, body_gap, rng) ? gives : 0;
}
// The lamps' light on `p` from `picks` of them chosen at random, each by how much it would give with nothing in the
// way (so a ray goes where the light is): the chosen lamp's ray answers for all of them, and the mean over many
// frames is every lamp's light with its own shadow, as a ray to each gives it. Together at most 1.5 of their brightest
// colour (the lamp pass's rule, taken on the light they would give unshadowed).
float3 truth_lamps_picked(LampWalk walk, uint picks, float3 p, float3 n, float3 face, float lift, bool along, float body_gap, inout uint rng) {
    // One pick at a bounce, one or two at the pixel. Draw independently for each in the same lamp walk.
    float3 all = 0, gives_a = 0, gives_b = 0;
    float weight = 0, weight_a = 0, weight_b = 0;
    uint a = 0, b = 0;
    for (uint k = 0; k < walk.count; ++k) {
        const uint i = lamp_of(walk, k);
        const float3 gives = truth_lamp_gives(i, p, n, face, along);
        const float w = gives.r + gives.g + gives.b;
        if (!(w > 0)) continue;
        all += gives;
        weight += w;
        if (truth_random(rng) * weight < w) { a = i; gives_a = gives; weight_a = w; }
        if (picks == 2) {
            if (truth_random(rng) * weight < w) { b = i; gives_b = gives; weight_b = w; }
        }
    }
    float3 sum = 0;
    for (uint pick = 0; pick < picks; ++pick) {
        const float chosen_weight = pick ? weight_b : weight_a;
        if (chosen_weight > 0 && !truth_lamp_blocked(pick ? b : a, p, face, lift, along, body_gap, rng))
            sum += (pick ? gives_b : gives_a) * (weight / chosen_weight);
    }
    return sum / (picks * max(1, max(all.r, max(all.g, all.b)) / 1.5));
}
// The direct light on point `p`: the sun or moon from a random point of it (not on the picture's own pixel, `every`:
// truth_pixel takes the renderer's own share of it there), and the lamps and torches: on the picture's
// own pixel (`every`) each one within reach, together at most 1.5 of their brightest colour (the lamp pass's rule), or
// with path tracing's lamps picked (traced_job.w) that many of them at random; at a bounce one picked, for all of them.
// Lamps at the picture's dial.
// `by_lamps`: the lamps' share of the answer.
float3 truth_direct(float3 p, float3 n, float3 face, float lift, bool along, float body_gap, bool every, inout uint rng,
                    out float3 by_lamps) {
    float3 light = 0;
    if (sun.w > 0.5 && !every) {
        const float3 l = truth_cone(sun.xyz, asfloat(true_job.y), rng);
        const float toward = dot(n, l);
        if (toward > 0 && (along || dot(face, l) > 0) && !truth_blocked(p + truth_off(face, l, along) * lift, l, 4000, body_gap, rng))
            light = sun_colour.rgb * toward;
    }
    const LampWalk walk = lamp_walk(p);
    float3 lamps = 0;
    if (every && !traced_job.w) {
        for (uint k = 0; k < walk.count; ++k)
            lamps += truth_lamp(lamp_of(walk, k), p, n, face, lift, along, body_gap, rng);
        lamps /= max(1, max(lamps.r, max(lamps.g, lamps.b)) / 1.5);
    } else if (walk.count)
        lamps = truth_lamps_picked(walk, every ? traced_job.w : 1, p, n, face, lift, along, body_gap, rng);
    by_lamps = asfloat(lamp_set.y) * lamps;
    return light + by_lamps;
}
float3 truth_direct(float3 p, float3 n, float3 face, float lift, bool along, float body_gap, bool every, inout uint rng) {
    float3 by_lamps;
    return truth_direct(p, n, face, lift, along, body_gap, every, rng, by_lamps);
}
// The picture before the game's effects (true_job.w bit 0; else `view_colour` is all there is), and path tracing's own
// pictures: the grainy light, and what Ray Reconstruction is told of each pixel's surface.
Texture2D<float4> view_before : register(t9, space3);
// Each pixel's own colour as the picture layers it (traced_job.x's bit 8): our scenery's own, with its ground layers and
// the game's sun-lit layers (papers on walls) blended over it by their alpha. The lamp surface keeps only the solid
// surface's, so the traced light took the wall without its papers (they showed only through the sun's share).
// (This view's slice: a slice per view, as the sun pass's inputs.)
Texture2DArray<float4> view_paint : register(t10, space3);
RWTexture2D<float4> trace_colour : register(u1, space3);     // the traced picture, in the game's colour units (may pass 1)
RWTexture2D<float4> trace_albedo : register(u2, space3);     // each pixel's diffuse colour (the sky and the game's own draws: 0.5)
RWTexture2D<float4> trace_normal : register(u3, space3);     // its world normal (the sky: 0); a: its roughness
RWTexture2D<float4> trace_specular : register(u4, space3);   // its specular colour (the sky: 0)
RWTexture2D<float> trace_far : register(u5, space3);         // how far its mirror ray went (the sky, and matte surfaces: 65504)
RWTexture2D<float4> trace_under : register(u6, space3);      // the traced picture before the game's effects were laid over it
RWTexture2D<float4> trace_mirror : register(u7, space3);     // what its mirror ray saw, and that light's share of trace_under (a); our own grain remover's (none with DLSS)
// The game's picture without its effects, where the renderer kept it.
float3 truth_base(uint2 px) { return (true_job.w & 1) ? view_before[px].rgb : view_colour[px].rgb; }
// NVIDIA's fit for a surface's mean specular reflection (the DLSS Ray Reconstruction guide's appendix; Ray Tracing Gems,
// chapter 32): what its guide picture of the specular colour holds.
float3 truth_specular(float3 f0, float alpha, float n_v) {
    n_v = abs(n_v);
    const float4 x = float4(1, n_v, n_v * n_v, n_v * n_v * n_v), y = float4(1, alpha, alpha * alpha, alpha * alpha * alpha);
    const float2x2 m1 = float2x2(0.99044, -1.28514, 1.29678, -0.755907);
    const float3x3 m2 = float3x3(1, 2.92338, 59.4188, 20.3225, -27.0302, 222.592, 121.563, 626.13, 316.627);
    const float2x2 m3 = float2x2(0.0365463, 3.32707, 9.0632, -9.04756);
    const float3x3 m4 = float3x3(1, 3.59685, -1.36772, 9.04401, -16.3174, 9.22949, 5.56589, 19.7886, -20.2123);
    float bias = dot(mul(m1, x.xy), y.xy) * rcp(dot(mul(m2, x.xyw), y.xyw));
    const float scale = dot(mul(m3, x.xy), y.xy) * rcp(dot(mul(m4, x.xzw), y.xyw));
    bias *= saturate(f0.g * 50);
    return mad(f0, max(0, scale), max(0, bias));
}
// Under the game's own sea beyond the water it marks (our scenery's depth code odd there, scenery_renderer.cpp), the
// mirror lies over the game's own picture of that sea, fog and light as it drew them: our bed's own colour showed through
// (a dark step in Kazham's far sea floor was a straight line across the sea), and a zone's one colour from our lit beds
// was lighter than the game's sea (where Qufim's own sheet takes the mirror, a box with straight edges).
bool water_sea(float code) { const uint q = uint(code * 255 + 0.5); return q >= 3 && q <= 253 && (q & 1); }
float water_code_deep(float code) { const float q = (uint(code * 255 + 0.5) & ~1u) / 255.0; return 64 * q * q; }   // (the mark's bit off)

// The sky a mirror ray meets (Water (Trial)): the game's own sky round the eye, as it drew it this frame (its dome, its
// clouds, the sun and moon: the generation's "sky", Device::sky_cube_draws), any way the ray goes; just under the horizon,
// the horizon's (the dome's lowest ring is the horizon: nothing below it is drawn). Without it this frame (indoors,
// where nothing draws a dome), the rays' own sky. (Before: the picture's own sky pixel where the picture had one, a
// remembered sky elsewhere, an estimate past both: three colours for one sky, blocks and streaks in the sea at night.)
TextureCube<float4> view_sky : register(t11, space3);
// The sun pass's hard shadow this frame (its soft edges' `shade`: x 1 shadowed, 0 lit, -1 not traced; traced_job.x's
// bit 12 says it was written), which ray tracing's reflections take for the glint instead of a ray of their own.
Texture2D<float2> view_shade : register(t12, space3);
float3 truth_sky_shown(float3 way) {
    if (!(traced_job.x & 1024)) return truth_sky(way);
    return view_sky.SampleLevel(bounce_linear, normalize(float3(way.x, min(way.y, -0.02), way.z)), 0).rgb;   // (+y is down)
}
// The game's own water where it is not our scenery: a sheet the game draws with depth over our scenery or over nothing
// of ours (Valkurm's open sea over its sea floor; the moving water on Bastok Markets' canals, over their water plane).
// Told by what the picture's depth holds: nearer than our scenery there, under the eye, and level (the same height
// twelve pixels up or down the picture, to a fiftieth of a unit and a two-thousandth of its distance: a fish or a
// rider's leg is not). `at`: its point. Taken for the game's own draw, as everything else the game draws is, such
// water mirrored nothing: a straight line across Valkurm's sea, teal outlines along its cliffs.
bool truth_cover(int2 px, out float3 at) {
    at = 0;
    if (any(px < 0) || px.x >= int(size.x) || px.y >= int(size.y)) return false;
    const float d = depth[px], sd = view_sun_depth[uint3(px, 0)];
    if (!(d < 1 && sd > 0 && d < sd - 2 * depth_map.w)) return false;
    at = point_at(px, view_w(d));
    return true;
}
bool truth_sheet(int2 px, out float3 at) {
    const float3 from = inverse_view[3].xyz;
    if ((traced_job.x & 768) != 768 || !(water_set.y > 0) || traced_job.y || !truth_cover(px, at) || !(from.y < at.y - 0.05))
        return false;   // (the game's water, a trial; +y is down)
    // (not what the game lays over its own picture of the sea, a ship's wake over the sea round the ship: that sea is
    // left to the game's light, its own colour's alpha 1, and a mirror on the wake alone was a pale strip beside the hull)
    if ((traced_job.x & 768) == 768 && view_sun_depth[uint3(px, 0)] < 1 && view_paint[uint3(px, 0)].a > 0.998) return false;
    const float near = 0.02 + 0.0005 * length(at - from);
    float3 by;
    return (truth_cover(px + int2(0, 12), by) && abs(by.y - at.y) < near) || (truth_cover(px - int2(0, 12), by) && abs(by.y - at.y) < near);
}
// A character nearer than `reach` along a ray, from `near` on (characters are in the rays where they cast, show.w):
// how far, and its colour (its textures' average, look_bodies.cpp: after the job's 128 fades, look::max_bodies). A body
// that fades out (under half there) is passed.
bool truth_body(float3 from, float3 way, float near, float reach, out float t, out float3 tint) {
    t = reach;
    tint = 0.45;
    if (!show.w || reach <= near) return false;
    RayDesc ray;
    ray.Origin = from;
    ray.Direction = way;
    ray.TMin = near;
    ray.TMax = reach;
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> b;
    b.TraceRayInline(truth_bodies, RAY_FLAG_NONE, 0xFF, ray);
    while (b.Proceed())
        if (b.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && truth_fades.Load(b.CandidateGeometryIndex() * 4) > 127)
            b.CommitNonOpaqueTriangleHit();
    if (b.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return false;
    t = b.CommittedRayT();
    const uint c = truth_fades.Load((128 + b.CommittedGeometryIndex()) * 4);
    tint = float3((c >> 16) & 255, (c >> 8) & 255, c & 255) / 255;
    return true;
}
// The pixel that shows the world point `at` at its own depth (point_at's arithmetic, the other way); false: behind the
// eye, off the picture, or something else is drawn there (nearer, or it is hidden from the eye). `figure`: the point is a
// character's, so a pixel of our plain scenery there is not it (at a character's outline the floor behind its foot is as
// near as the foot).
bool truth_shown(float3 at, out int2 px, bool figure) {
    px = 0;
    const float3 v = mul((float3x3)inverse_view, at - inverse_view[3].xyz);   // (the view's turn, undone)
    const float w = v.z / depth_map.z;
    if (!(w > 0.05)) return false;
    const float2 ndc = float2(v.x * projection.x + v.z * projection.z, v.y * projection.y + v.z * projection.w) / w;
    const float2 f = float2(0.5 + 0.5 * ndc.x, 0.5 - 0.5 * ndc.y) * size.xy + jitter.xy;
    if (!(all(f >= 0) && all(f <= size.xy - 1))) return false;
    px = int2(f + 0.5);
    const float d = depth[px];
    if (!(d < 1 && abs(view_w(d) - w) <= 0.02 * w + 0.05)) return false;
    const float sd = view_sun_depth[uint3(px, 0)];
    return !figure || (asuint(sd) >> 31) != 0 || abs(sd - d) > 2 * depth_map.w;
}
// What a ray sees, for a mirror: the surface it meets in the light that falls on it (its mean colour times the sun or
// moon, one lamp and the light the meters hold there), a character as a figure of its textures' average colour in the
// meters' light (truth_body), or the open sky's light. `far`: how far it went (65504: into the sky).
// `spread`, `lead`: the spot the ray covers, for the texture's level (nearest()). A character shows in its own colour.
// With true_job.w's bit 1, what is in the picture shows as the game drew it: a character there is its own pixel (its
// textures, its gear, the glows on it), and a piece of scenery takes what the game's effects laid over it there (a
// lantern's flare, a spell's light). Out of the picture, or hidden from the eye: as above.
// `unlit`: only how far it goes is wanted (its light would not be used): 0, and no light sought at what it meets.
float3 truth_seen(float3 from, float3 way, inout uint rng, out float far, float spread, float lead, bool unlit = false) {
    const Spot s = nearest(from, way, 4000, PICTURE_RAYS, spread, lead);
    far = s.met ? s.t : 65504.0;
    float body;
    float3 tint;
    int2 shown;
    if (truth_body(from, way, 0.05, s.met ? s.t : 4000, body, tint)) {   // a character nearer than that
        far = body;
        if (unlit) return 0;
        const float3 at = from + way * far;
        if ((true_job.w & 2) && truth_shown(at, shown, true)) return view_colour[shown].rgb;
        return tint * max(least.w * bounce_read(at, -way, -way).rgb, least.rgb);
    }
    if (unlit) return 0;
    if (!s.met)   // (the game's water, a trial; a mirror's sky as bright as the sky itself, at an HDR world's dial)
        return ((traced_job.x & 512) ? truth_sky_shown(way) : truth_sky(way)) * cave.z;
    if (s.back) return 0;
    const float3 at = from + way * s.t;
    const float off = 0.02 + 0.002 * s.t;
    float3 c = s.colour * (truth_direct(at, s.facing, s.facing, off, false, 0, false, rng) +
                           max(least.w * sun_colour.w * bounce_read(at, s.facing, s.facing).rgb, least.rgb));
    if ((true_job.w & 3) == 3 && truth_shown(at, shown, false)) c += max(view_colour[shown].rgb - view_before[shown].rgb, 0);
    return c;
}
// The sun's or moon's glint in a mirror (surface shine): the light a mirror of roughness `rough` sends toward `v` from
// it, as a lobe of that roughness squared (GGX, its height-correlated shadowing), never sharper than the light's own
// size, so a polished surface shows a small bright spot and a rough one a broad sheen. In the units of the rest of the
// light (a lit matte surface's colour times the light), at most 8 as a bounce's. The mirror ray alone never met it: the
// rays' sky has no sun or moon in it. `n`: the surface's normal; the caller has seen the light reach the point.
float3 truth_glint(float3 n, float3 v, float rough) {
    const float3 l = sun.xyz;
    const float nl = dot(n, l), nv = dot(n, v);
    if (!(nl > 0 && nv > 0)) return 0;
    const float a = max(rough * rough, asfloat(true_job.y)), a2 = a * a;
    const float nh = saturate(dot(n, normalize(l + v))), dd = nh * nh * (a2 - 1) + 1;
    const float vis = 0.5 / (nl * sqrt(nv * nv * (1 - a2) + a2) + nv * sqrt(nl * nl * (1 - a2) + a2));
    return min(sun_colour.rgb * (a2 / (dd * dd)) * vis * nl, 8);   // (pi D V n.l, the sun's colour being its light over pi)
}
// Which surfaces mirror, and how much of the shine dial each takes (true_job.w's bit 7; else every surface alike): by
// its material, never its colour. `kind`: its finish's kind (scenery_renderer.cpp: 0 not known, 1 known, 2 metal); its
// roughness then says how much and how sharp (truth_pixel's gloss: fabric and paper hardly any). Scenery with no
// material known is matte. A floor takes the dial whole (level within about 30 degrees), a wall a quarter of it.
// `face`: its true face (world).
// A character's material's roughness by its kind (material_maps.cpp's table: a character's picture carries its kind
// alone); 13 to 15 none.
static const uint kCharacterRough[16] = {0, 107, 215, 34, 224, 230, 179, 235, 235, 204, 48, 82, 18, 0, 0, 0};
float truth_shine(float3 face, uint kind) {
    if (!(true_job.w & 128)) return 1;
    return kind ? lerp(0.25, 1, smoothstep(0.5, 0.87, -face.y)) : 0;   // (+y is down)
}
// Water over the point `p` as the eye at `eye` sees it (the water's mirror, water_set.y): the eye above one of the frame's
// pieces of the water's surface, the point at that level or under it (the plane itself, the bed, a wader's legs), and
// the line between them through the piece's box. `at`: where that line meets the water's level. (+y is down.)
bool truth_water(float3 eye, float3 p, out float3 at) {
    at = p;
    if (!(water_set.y > 0) || traced_job.y) return false;
    for (uint i = 0; i < uint(water_set.x); ++i) {
        const float h = water_height[i >> 2][i & 3];
        if (!(eye.y < h - 0.05 && p.y > h - 0.05)) continue;
        const float3 q = lerp(eye, p, saturate((h - eye.y) / max(p.y - eye.y, 1e-4)));
        if (q.x < water_box[i].x || q.z < water_box[i].y || q.x > water_box[i].z || q.z > water_box[i].w) continue;
        at = q;
        return true;
    }
    return false;
}
// One frame's traced light for pixel `px`. False: not a surface of ours that wrote its own colour (the sky, water, the
// game's own draws): the game's picture stands. Else `colour`: its own colour times the light traced for it, fogged as
// the game fogs it; `albedo`, `normal`: what its surface is (for the grain remover).
//   `bounces`: how many bounces are traced; `cached`: what comes after the last one is read from the light meters there
//   (path tracing: the meters hold every further bounce without grain; a cut-out's own pixel traces none and takes the
//   meters' light at its own point); else the light ends there (the true picture's three bounces). The light that comes
//   by a bounce is scaled by least.w.
//   The least light (minimum brightness, `least`): added where the light meters hold less than it, as the picture's
//   own rule has it, so it is the same in every frame and never grains; where nothing stands near the surface in the
//   way the bounce ray went, all of it, else by how near (a place lit only by it keeps its corners).
//   Surface shine (traced_dials.z; our scenery alone: the game has no such data, so it is one dial for all of it): a
//   mirror ray leaves along the view's reflection, spread by the roughness; the surface shows what it sees by `mirror`
//   (a quarter of the dial looking straight at it, all of it at a grazing look) and its own colour by the rest.
//   `rough`, `specular`, `far`: what the grain remover is told of it (matte: 1, a plain non-metal's, 65504).
//   `mirrored`: the share of `colour` that is the water's mirror (0 off water): the game's water effects lie under it.
//   `mirror_light`: what the mirror ray saw, and its share of `colour` (a): our own grain remover smooths it apart from
//   the matte light, each without the surface's own colour (look_clean.hlsl).
// The water's mirror's share of a pixel's light (water_set.y, its dial): a tenth of it looking straight down, half at a
// grazing look (real water gives a fiftieth straight down, which the game's camera, looking down from behind, would hardly
// ever show), never more: at four fifths the sky's reflection covered the game's own colour (Valkurm's turquoise sea went
// pale grey-blue, its fish faded), and moving water must not turn to glass. `toward`: from the water toward the eye.
float water_share(float3 toward) { return water_set.y * lerp(0.1, 0.5, pow(1 - saturate(dot(float3(0, -1, 0), toward)), 5)); }
// What the water's mirror at `at` shows the eye (toward it: `toward`): a mirror ray off the water's level, at the water's
// roughness (0.08), the pixel's footprint. `far`: how far it went. `unlit`: only how far (truth_seen's).
float3 water_seen(float3 at, float3 toward, inout uint rng, out float far, bool unlit = false) {
    const float3 up = float3(0, -1, 0);
    const float rough = 0.08;
    float3 r = reflect(-toward, up);
    r = normalize(lerp(r, truth_cosine(r, rng), rough * rough));
    if (dot(r, up) <= 0) r = reflect(r, up);
    return truth_seen(at + up * 0.03, r, rng, far, 2 * size.w / projection.y, length(inverse_view[3].xyz - at), unlit);
}
// What pixel `px` shows, as path tracing (truth_pixel) and ray tracing's water mirror (`mirrors`) take it. `kind` 0: not
// a surface of ours that wrote its own colour (the sky, the game's own draws, a fading character): the game's picture
// stands; 1: the game's own water sheet (truth_sheet), `at` its point; 2: a surface of ours, its point, faces and finish,
// and with `wet` the water over it, `at` where the eye's line meets the water's level.
struct Look {
    uint kind;
    float d;                 // the depth
    uint2 l;                 // the lamp surface
    bool marked, character;  // the renderer's mark (a character, a tree's or a fence's pixel); a character's own
    float glowing, flash;    // a glowing body's own share; a newly selected target's flash (0 to 8)
    float keep;              // the share of the surface's own light the fog leaves
    float3 own, n, p, face;  // its own colour, smooth normal, point and true face
    float lift;              // how far its rays start off it
    float map_rough;         // its own roughness, its material's or its maps' (0: none, the dial's)
    uint finish;             // its material's kind, as the shine takes it (truth_shine: 0 not known, 1 known, 2 metal)
    float gear;              // a character's: its gear's shine (0 to 1)
    float3 card;             // a tree's or a fence's own card: its plane
    bool wet, own_water, sea;
    float3 at;
    float shallow;           // how much of the water's mirror its depth takes (shallow water comes in from none)
};
void truth_look(uint2 px, out Look s) {
    s = (Look)0;
    s.shallow = 1;
    const float d = depth[px], sd = view_sun_depth[uint3(px, 0)];
    const bool marked = (asuint(sd) >> 31) != 0;
    const uint2 l = view_lamps[uint3(px, 0)];
    s.d = d, s.l = l, s.marked = marked;
    float3 sheet;
    // Where our scenery under the game's sheet lies under our own water (its own colour's depth code), that water's path
    // below takes it, as on the water next to it: the sheet's own path there met ours at the sheet's edge, a straight
    // line with a paler sea beyond (Buburimu Peninsula).
    const float under_code = view_paint[uint3(px, 0)].a;
    const bool ours_under = (traced_job.x & 768) == 768 && view_sun_depth[uint3(px, 0)] < 1 && !marked && under_code > 0 && under_code < 0.998;
    const bool sheet_shown = truth_sheet(int2(px), sheet);
    if (sheet_shown && !ours_under) {   // the game's own water: its picture, and the water's mirror on it
        s.kind = 1, s.at = sheet;
        return;
    }
    // So too where the game draws something else over that scenery, under the water's surface or at it (Buburimu's other
    // straight line: a long strip the game draws a little under the level, its dark picture across the mirror): the
    // surface stands in front of it. What stands over the water (a boat, an effect) stays the game's.
    bool drawn_under = false;
    if (ours_under && !sheet_shown && d < 1 && abs(sd - d) > 2 * depth_map.w) {
        const float level = point_at(int2(px), asfloat(view_surface[uint3(px, 0)].x)).y - water_code_deep(under_code);
        drawn_under = point_at(int2(px), view_w(d)).y > level - 0.5;   // (+y is down)
    }
    if (!(sheet_shown || drawn_under || (d < 1 && abs(abs(sd) - d) <= 2 * depth_map.w)) || (marked && !true_job.z))
        return;   // (under the game's sheet the depth is the sheet's: ours lies just under it)
    // A fading character (the renderer's mark: 254 in the top byte of its surface, 255 on every other character): what
    // stands behind shows through it and a pixel holds one surface, so the picture stands there as the renderer blended
    // it. A character's pixel alone (marked, no card's distance stored at its depth): our scenery and its cut-outs keep
    // their fog share in that byte, 254 among its values, and a strip of ground at that share's distance went untraced.
    const float w_depth = view_w(d);
    const bool character = marked && !card_shown(asfloat(view_surface[uint3(px, 0)].x), w_depth);
    const uint top = l.x >> 24;
    if (character && top == 254) return;
    s.character = character;
    // A glowing body (an avatar, a trust; its top byte 128 + 125 times the share): the share of its light that is its own
    // (the picture's "glowing bodies' own light") stays as the picture lit it, the rest is traced (a glowing
    // body's light of its own: without it Carbuncle went near black at dusk under path tracing).
    s.glowing = character && top < 254 && top >= 128 ? (top - 128) / 125.0 : 0;
    // A newly selected target's flash (in the normal's bits 4 to 7 and 20 to 23: pipeline.cpp):
    // the picture has none, so a mirror never shows it; it is made that much brighter (0 to 8) at the end (truth_pixel).
    s.flash = marked ? (((l.y >> 4) & 15) | (((l.y >> 20) & 15) << 4)) * (8 / 255.0) : 0;
    // (a character's, a tree's or a fence's pixel, marked: the lamp surface's, as they are never layered)
    s.own = 2 * (!marked && (traced_job.x & 256) ? view_paint[uint3(px, 0)].rgb : float3(l.x & 255, (l.x >> 8) & 255, (l.x >> 16) & 255) / 255);
    s.keep = character ? 1 : top / 255.0;   // (a character's: in its colour)
    s.n = normalize(mul(float4(unoct(l.y), 0), inverse_view).xyz);   // its smooth normal
    if (marked) {   // a character's pixel: its point at its depth, its rays off along themselves. A tree's or a fence's: its
                    // card's exact point, its rays toward a light off the card on the light's side, as the sun pass's
                    // (started from the depth's point and along the light, a ray with the light near the card's plane met
                    // its own card: whole leaves went dark and lit again as the plant swayed and the camera moved)
        const float w = view_w(d);
        s.p = point_at(int2(px), w);
        s.face = s.n;
        s.lift = 0.02 + 4 * w * w * depth_map.w / abs(depth_map.x);
        const uint2 v = view_surface[uint3(px, 0)];   // (a cut-out wrote its card's exact distance and plane)
        const float exact = asfloat(v.x);
        if (card_shown(exact, w)) {
            s.p = point_at(int2(px), exact);
            s.card = normalize(mul(float4(unoct(v.y), 0), inverse_view).xyz);
            s.lift = 0.02 + 1e-5 * exact;
            // A metal cut-out (a grate, an iron fence, an ornament: scenery_renderer.cpp's ps_sun_cut marks it in the
            // normal's bit 2) mirrors as metal, at metal's roughness; every other cut-out stays matte.
            if ((l.y >> 2) & 1) {
                s.finish = 2;
                s.map_rough = kCharacterRough[3] / 255.0;
            }
        }
        // A character's shiny gear (plate, helmets: pipeline.cpp writes the strength the game adds its reflection picture
        // by in the lowest bits of its normal) is metal: our light cancels the game's picture, so it mirrors instead.
        if (character) {
            s.gear = (l.y & 15) * (4 / 255.0);
            // Its picture's material (pipeline.cpp; 0: none known), where the game marks no shine: its kind's roughness
            // (material_maps.cpp's table), metal as metal.
            const uint kind = (l.y >> 16) & 15;
            s.finish = s.gear > 0 || kind == 3 ? 2 : kind ? 1 : 0;
            if (!(s.gear > 0) && kind) s.map_rough = kCharacterRough[kind] / 255.0;
        }
    } else {        // our scenery's: its exact point and true face
        const uint2 v = view_surface[uint3(px, 0)];
        const float w = asfloat(v.x);
        s.p = point_at(int2(px), w);
        s.face = normalize(mul(float4(unoct(v.y), 0), inverse_view).xyz);
        s.lift = 0.02 + 1e-5 * w;
        const uint b = (v.y & 15) | ((v.y >> 12) & 0xF0);   // (in the true face's lowest bits: scenery_renderer.cpp)
        s.map_rough = (b & 63) / 63.0;
        s.finish = b >> 6;
    }
    // A surface with no colour of its own (not our scenery's) is the game's to show, unless it lies at the water's level
    // or under it (truth_water: the boxes of the game's untextured water planes), where it takes the water's mirror.
    s.wet = truth_water(inverse_view[3].xyz, s.p, s.at);
    // The zone's water (traced_job.x's bit 9): our scenery's own colour carries in its alpha how deep under the zone's
    // water this pixel lies (the root of its 64th; 0: dry), so the water's level stands that far over the point, and the
    // mirror lies wherever the game marks water. It comes in over the first 0.4 of depth: the game marks the wet sand
    // of a beach as water too (Valkurm's, a tenth of a unit under the level), where a full mirror was a grey sheet on dry
    // sand with the marking's straight edge. (A surface with no colour of its own, painted black, takes it whole.)
    // (own_water: wet by our own water's depth, its mirror over the fog; sea: under the game's own sea beyond the water it
    // marks, whole, the game's picture under it)
    if (!s.wet && !marked && (traced_job.x & 768) == 768 && water_set.y > 0 && !traced_job.y) {
        const float code = view_paint[uint3(px, 0)].a, deep = water_code_deep(code);
        const float3 eye_at = inverse_view[3].xyz, p = s.p;
        if (code > 0 && code < 0.998 && eye_at.y < p.y - deep - 0.05) {   // (1: the game's own picture of the sea, no mirror)
            s.at = lerp(eye_at, p, saturate((p.y - deep - eye_at.y) / max(p.y - eye_at.y, 1e-4)));
            s.sea = water_sea(code);
            s.shallow = (l.x & 0xFFFFFF) && code > 1.5 / 255 && !s.sea ? smoothstep(0, 0.4, deep) : 1;   // (1 255th: a picture of the water's surface, whole)
            s.wet = s.own_water = true;
        }
    }
    if ((l.x & 0xFFFFFF) || s.wet) s.kind = 2;
}
// The sun or moon on pixel `px` (truth_look's `s`, `pixel` its width there): the share the renderer wrote for it (today's
// own: the game's rounded light and bump maps, each piece's rule for taking it, closed-in places' part of it, the
// horizon's fade), kept where a ray to a random point of the light is free (the sun pass's own ray: our scenery's face
// turned from it, which keeps a share by the softened cut of rounded rock, from its far side as the sun pass's beyond()).
// Path tracing's light on the pixel, and ray tracing's mirrors' glint (truth_shine_seen).
float3 truth_sunlit(uint2 px, Look s, float pixel, inout uint rng) {
    float3 sunlit = 0;
    const float3 term = view_sun_term[uint3(px, 0)].rgb;
    truth_card = s.card;
    shadow_footprint = pixel;
    if (sun.w > 0.5 && any(term > 0)) {
        const float3 l = truth_cone(sun.xyz, asfloat(true_job.y), rng);
        const bool turned = !s.marked && dot(s.face, l) <= 0;
        // (the pixel's width across the light, as the sun pass's: on our scenery stretched by how it slants to the eye)
        if (!s.marked) shadow_footprint = pixel * saturate(abs(dot(s.face, l))) / max(dot(s.face, normalize(inverse_view[3].xyz - s.p)), 0.05);
        if (!truth_blocked(s.p + (turned ? -s.face : truth_off(s.face, l, s.marked)) * s.lift, l, 4000, s.marked ? 0.25 : 0, rng, turned))
            sunlit = term;
    }
    truth_card = 0;
    shadow_footprint = 0.25;
    return sunlit;
}
// Surface shine on a pixel of ours (truth_look's `s`) looked at along `toward` (path tracing's truth_pixel and ray
// tracing's `mirrors` alike): the share of its light its mirror takes (0: none), how rough that mirror is, what it lies
// on, and a metal's colour on what it sees.
struct Shine {
    float share;
    float rough;
    float3 n;      // the mirror's normal
    float3 face;   // the face its ray leaves by
    float3 tint;   // a metal's own colour (1: none)
};
Shine truth_shine_at(Look s, float3 toward) {
    Shine h;
    // What a mirror lies on: a metal cut-out's own card, turned to the eye (its smooth normal may face away: the game
    // lights a card's two sides alike); every other surface's smooth normal and true face, but the true face where the
    // smooth one leans over 20 degrees off it. A box's corners share their normals with its sides, so a bridge's boards
    // lean 45 to 58 degrees at their edges: there the mirror took a grazing look's share and the low sky, a ragged
    // lavender band along the deck (Windurst Waters). Rounded rock leans less; a character's true face is its smooth normal.
    const bool card_metal = s.finish && any(s.card != 0);
    h.n = card_metal ? (dot(s.card, toward) < 0 ? -s.card : s.card)
                     : normalize(lerp(s.n, s.face, 1 - smoothstep(0.906, 0.966, dot(s.n, s.face))));   // (25 and 15 degrees)
    h.face = card_metal ? h.n : s.face;
    // With a roughness of its own (its material's, or the material maps' texel), the dial is the roughness of the pack's
    // typical texel (0.42, its median) and the surface's own makes it blurrier or sharper, and a smoother surface mirrors
    // more than a rougher one (as much as the dial at the median, none at 1): worn stone against its cracks.
    h.rough = clamp(traced_dials.w, 0.05, 1);
    float gloss = 1;
    if (s.map_rough > 0) {
        h.rough = clamp(h.rough * s.map_rough / 0.42, 0.05, 1);
        gloss = saturate((1 - s.map_rough) / 0.58);
    }
    // (a character's gear: four times the game's strength, its usual 32 of 255 half the dial; a cut-out only as metal)
    const float shine = traced_dials.z > 0 && !traced_job.y
                        ? saturate(traced_dials.z) * (s.marked ? (s.gear > 0 ? saturate(4 * s.gear) : s.finish && (true_job.w & 128) ? (s.character ? gloss : truth_shine(h.n, s.finish) * gloss) : 0)
                                                               : truth_shine(s.face, s.finish) * gloss) : 0;
    const bool shiny = shine > 0.004 && !s.wet;   // (under half a step of 8 bits at a grazing look: no ray; water has its own)
    // A metal's mirror takes its own colour (brass, copper, gold); every other surface's mirror shows what it sees.
    h.tint = shiny && s.finish == 2 ? saturate(s.own) : 1;
    // A grazing look's rise toward a full mirror, capped by the roughness (as Lagarde's Fresnel with roughness): a rough
    // board's tiny faces turn every way, so it stays near its straight-down share; a polished one keeps the whole rise.
    h.share = shiny ? shine * lerp(0.25, max(1 - h.rough, 0.25), pow(1 - saturate(dot(h.n, toward)), 5)) : 0;
    return h;
}
// What a shiny pixel's mirror (truth_shine_at's `h`) sees along the view's reflection, spread by its roughness, with the
// sun's or moon's glint where the light reaches the pixel (`sun_free`), in a metal's colour. `closed`: its hit unlit.
float3 truth_shine_seen(Look s, Shine h, float3 toward, inout uint rng, out float far, bool closed, bool sun_free) {
    float3 r = reflect(-toward, h.n);
    r = normalize(lerp(r, truth_cosine(r, rng), h.rough * h.rough));
    if (dot(r, h.face) <= 0) r = reflect(r, h.face);
    float3 seen = truth_seen(s.p + h.face * s.lift, r, rng, far, max(2 * size.w / projection.y, 0.5 * h.rough * h.rough),
                             length(inverse_view[3].xyz - s.p), closed);
    if (sun_free && !closed) seen += truth_glint(h.n, toward, h.rough);
    return seen * h.tint;
}
bool truth_pixel(uint2 px, inout uint rng, uint bounces, bool cached, out float3 colour, out float3 albedo, out float3 normal,
                 out float rough, out float3 specular, out float far, out float3 mirrored, out float4 mirror_light) {
    colour = albedo = normal = mirrored = 0;
    mirror_light = 0;
    rough = 1;
    specular = 0;
    far = 65504.0;
    Look s;
    truth_look(px, s);
    if (s.kind == 1) {   // the game's own water: its picture, and the water's mirror on it
        const float3 back = normalize(inverse_view[3].xyz - s.at);
        rough = 0.08;
        const float3 seen = water_seen(s.at, back, rng, far);
        const float mirror = water_share(back);
        colour = lerp(truth_base(px), seen, mirror);
        albedo = 0.5 * (1 - mirror);
        normal = float3(0, -1, 0);
        specular = mirror;
        mirrored = mirror * seen;
        mirror_light = float4(seen, mirror);
        return true;
    }
    if (!s.kind) return false;
    const float d = s.d;
    const uint2 l = s.l;
    const bool marked = s.marked, character = s.character, wet = s.wet, own_water = s.own_water, sea = s.sea;
    const float glowing = s.glowing, flash = s.flash, keep = s.keep, lift = s.lift, map_rough = s.map_rough, gear = s.gear;
    const float shallow = s.shallow;
    const float3 own = s.own, n = s.n, p = s.p, face = s.face, card = s.card, water_at = s.at;
    const uint finish = s.finish;
    // (a character's own limbs within a quarter unit of its pixel pass, as the sun pass's)
    float3 by_lamps;
    truth_glass = !marked && ((l.y >> 1) & 1) != 0;   // a lamp's glass (our scenery's mark), for this point's own lamps only
    truth_card = card;
    truth_character = character;
    const float pixel = 2 * view_w(d) * size.w / projection.y;   // the pixel's width here (its lamps' rays: as the lamp pass's)
    shadow_footprint = pixel;
    const float3 direct = truth_direct(p, n, face, lift, marked, marked ? 0.25 : 0, true, rng, by_lamps);
    truth_glass = truth_character = false;
    // The sun or moon on the pixel itself (truth_sunlit)
    const float3 term = view_sun_term[uint3(px, 0)].rgb;
    const float3 sunlit = truth_sunlit(px, s, pixel, rng);
    const bool sun_free = any(sunlit > 0);   // (the mirror's glint below: the same ray)
    // The meters' light here, and closed-in places (today's rule: the scenery shader's `closed`, the same meters and edge,
    // true_job.w's upper half in 100 000ths): where no open sky is seen the game's own light stands as the renderer drew
    // it (its picture less the sun's share), with the lamps' traced light on it; nothing else is traced there. Between,
    // the two blend. Known before any bounce: a pixel the game's light replaces whole traces none, and its mirror's hit
    // is not lit. Only in the true picture's check view (view truth) without the game's light made ours: path tracing
    // forces that on, which turns the closed-in rule off (look_settings.hpp's look_effective), so its edge is 0 there.
    float sky;
    const float4 met = bounce_read(p, n, face, sky);
    const float3 held = least.w * met.rgb;   // the meters' light here, as today's picture takes it
    const float edge = (true_job.w >> 16) * 1e-5;
    const float inside = edge > 0 ? bounce_closed(met, sky, edge) : 0;
    const bool closed = inside >= 1 && !traced_job.y;
    // Surface shine's share here (below), known before any bounce too: a shiny pixel traces its mirror or its bounces,
    // the mirror by its share of what the two are likely to bring (a bounce taken as about 0.4 of what a mirror shows),
    // each one's light over its odds. (Both, each frame, cost a second path for what the grain remover made the same.)
    const float3 eye = inverse_view[3].xyz, toward = normalize(eye - p);
    const Shine h = truth_shine_at(s, toward);
    const bool shiny = h.share > 0;
    const float3 tint = h.tint;
    const float shine_share = h.share, shine_rough = h.rough;
    const bool pick = shiny && !closed;
    const float mirror_odds = pick ? clamp(shine_share / (shine_share + 0.4 * (1 - shine_share)), 0.1, 0.9) : 1;
    const bool mirror_only = pick && truth_random(rng) < mirror_odds, bounces_only = pick && !mirror_only;
    float3 bounced = 0, through = 1, at = p, facing = n, side = face;
    bool along = marked;
    float off = lift, open = 1;
    // A cut-out's own pixel (a leaf, a blade of grass, a trunk, a fence) under path tracing takes its bounced light from
    // the light meters, as today's picture does, and traces none: its rays met swaying leaves and blades and the sky
    // between them at random, too unlike from one pixel and frame to the next for the grain remover while the camera
    // moved (trees and grass flickered walking, and stood steady standing still).
    const bool steady = cached && marked && !character;
    // Contact shading: its own rule, look_sun.hlsl's ao_pixel, at its strength and reach, by a short ray of its own aimed
    // round the true face, as that one's is. (Round the smooth normal, as the light's rays go, it leaned out of a crease on
    // rounded rock: a cave's creases took a third of ray tracing's shading.) As there, only the nearest SOLID thing closes
    // a spot in: leaves and blades, met at random each frame and swaying, made a trunk's light come and go. And as there,
    // only on surfaces nearer than 160 units, fading out over the last third (look_role.cpp's gate[3], look_soft.hlsl):
    // without it, narrow cracks between far rock blocks (Bibiki Bay's cliffs, 400 units off) went near black and flashed.
    const float ao_strength = traced_dials.x * saturate(3 * (1 - view_w(d) / 160));
    const bool ao_ray = ao_strength > 0 && traced_dials.y > 0 && !steady && !closed;
    // (A pixel that picked its mirror runs no bounces: the answer would only scale the least light's lift, `lifted`.
    // With nothing to lift, no ray; its way is drawn all the same, so the mirror's random numbers stay as they were.)
    if (ao_ray && mirror_only && all(least.rgb <= held)) truth_cosine(face, rng);
    else if (ao_ray) {
        const float3 way = truth_cosine(face, rng);
        const float3 from = p + (marked ? way : face) * lift;
        const Spot s = nearest(from, way, traced_dials.y, PICTURE_RAYS);
        float body;
        float3 tint;
        // (bodies within 0.05 units passed, as ao_pixel's: a limb's neighbouring facets; a character's own arms and clothes
        // further off shade it. The 0.25 of the light's rays from its pixel is for its own limb toward a light.)
        const float closing = truth_body(from, way, 0.05, s.met ? s.t : traced_dials.y, body, tint) ? body : s.sight;
        if (closing < traced_dials.y) {
            const float far = closing / traced_dials.y;
            open = 1 - ao_strength * (1 - far * far);
        }
    }
    for (uint k = 0; k < (steady || closed || mirror_only ? 0 : bounces); ++k) {
        float3 way = truth_cosine(facing, rng);
        if (!along && dot(way, side) <= 0) way = reflect(way, side);   // never into its own face
        const float3 from = at + (along ? way : side) * off;
        const Spot s = nearest(from, way, 4000, PICTURE_RAYS);
        // A character in the way (its own pixel's first ray passes its own limbs within a quarter unit, as its sun ray
        // does): a figure of its textures' average colour in the light the meters hold there, as a mirror sees it; the
        // path ends on it.
        float body;
        float3 tint;
        const bool figure = truth_body(from, way, !k && marked ? 0.25 : 0.05, s.met ? s.t : 4000, body, tint);
        if (figure) {
            bounced += through * bleed(tint) * sun_colour.w * bounce_read(from + way * body, -way, -way).rgb;
            break;
        }
        if (!s.met) {
            bounced += through * truth_sky(way);
            // In a cave (the game's fixed light) the sky gives nothing, and the light comes from all round: a ray that
            // reaches it brings the meters' light where it left, as today's picture takes it (an open deck under a
            // fixed light went black: only rays that met something brought the game's light). (The first ray leaves the
            // pixel's own point, where the meters are read above: `met`, not read again.)
            if (cave.x > 0) {
                float3 there = met.rgb;
                if (k) there = bounce_read(at, facing, side).rgb;
                bounced += through * cave.x * there;
            }
            break;
        }
        if (s.back) break;   // the inside of a wall or of the ground: no light
        const float3 hit = bleed(s.colour);   // (what the light takes from it, as the meters' spots do)
        at = from + way * s.t;
        facing = side = s.facing;
        along = false;
        off = 0.02 + 0.002 * s.t;
        float3 here = truth_direct(at, facing, side, off, false, 0, false, rng);
        // The game's own light made ours: a closed-in spot sends it as the meters' spots do (spot_light), not as its colour
        // reflects it. (Without it a cave the meters held lit went black: the least light, measured against the meters,
        // added nothing, and the meters' light came only after the last bounce, through the dark rock's colour.)
        // One read of the meters here for it and for the light after the last bounce (a read is 16 to 48 texture samples),
        // after the spot's own rays, so nothing of it is held across them: read before them, and its light kept from one
        // bounce to the next, this pass took a sixth longer in the open, where neither use doubles the other.
        float3 given = 0;
        const bool gives = tune.y > 0 && any(s.fill), last = cached && k + 1 == bounces;
        if (gives || last) {
            float open_here;
            const float4 m = bounce_read(at, facing, side, open_here);
            if (gives) {
                given = fill_given(facing, hit, s.fill, m, open_here);
                // ... and its directional part on this pixel, as a meter takes it (meters()): the first ray's piece's
                // directional game light, from that light's way, where the pixel sees no open sky (a floor under a light
                // from above: all of it)
                if (!k && s.fill.y)
                    bounced += tune.y * max(1 - smoothstep(0, tune.z, sky), cave.x) *
                               float3((s.fill.y >> 16) & 31, (s.fill.y >> 21) & 63, s.fill.y >> 27) / float3(31, 63, 31) * 2 *
                               max(dot(n, bounce_unoct(float2(s.fill.y & 255, (s.fill.y >> 8) & 255) / 255 * 2 - 1)), 0);
            }
            if (last) here += sun_colour.w * m.rgb;   // every bounce after this one, as the meters there hold it
        }
        // What the spot reflects and the game's light it gives, together, never below none, as a meter's spot sends them
        // (spot_light): the given light takes off the game's directional light the spot already reflects from the
        // meters. (Each clamped apart, that light came twice: Fei'Yin a fifth brighter than ray tracing.)
        bounced += through * max(hit * here + given, 0);
        through *= hit;
    }
    // Contact shading on all the bounced light, as ray tracing takes it off all but the sun; never on the sun, moon or
    // lamps on the pixel itself (`direct`, `sunlit`). (On the meters' share alone, covered streets' corners hardly changed:
    // most of their light from all round is traced.)
    bounced = least.w * min(open * bounced, 8);   // (a rare ray that finds a lamp at arm's length must not blind)
    if (bounces_only) bounced /= 1 - mirror_odds;
    if (steady) bounced = held;
    const float3 lifted = open * max(least.rgb - held, 0);
    float3 light = direct + bounced + lifted;
    switch (traced_job.y) {   // the check views (look_protocol.hpp's TracedView...)
    case 1: light = direct; break;
    case 2: light = bounced; break;
    case 3: light = lifted; break;
    case 4: light = max(held, least.rgb); break;
    }
    // A character's pixel (marked, and no card of its own stored at its depth: look_sun.hlsl's card_at) at the
    // characters' dial, the sun's or moon's share below too. Its traced light at 1.3 times the dial: the game lights a
    // character by a copy of the sun about 1.3 times the world's, so the dial's 1 keeps it as bright as today's picture.
    const float body = character ? asfloat(traced_job.z) : 1;
    if (character) light *= 1.3 * body;
    float mirror = 0;
    float3 seen = 0;
    // Water over this pixel (truth_water): what the game draws of the water stays (its plane, and its moving water laid
    // back over this picture with the effects); a mirror ray off the water's level is laid over the pixel's own surface
    // by how flat the look is (water_share).
    if (wet) {
        rough = 0.08;
        mirror = shallow * water_share(toward);
    } else if (shiny) {
        rough = shine_rough;
        mirror = shine_share;
    }
    // Water and surface shine are exclusive. Trace once with the reflecting surface's own normal and footprint.
    if (wet)
        seen = water_seen(water_at, toward, rng, far, closed);
    else if (shiny && !bounces_only)
        seen = truth_shine_seen(s, h, toward, rng, far, closed, sun_free) / mirror_odds;
    // The fog colour of the pixel's own piece (each area has its own): its place among the frame's first three, in the
    // lowest bit of each half of the lamp surface's normal; 0, and every pixel with no fog share: the frame's.
    const uint area = (l.y & 1) | ((l.y >> 15) & 2);
    const uint f = area ? asuint(traced_more[area]) : true_job.x;
    colour = lerp(float3((f >> 16) & 255, (f >> 8) & 255, f & 255) / 255, own * light * (1 - mirror) + mirror * seen, keep);
    // Our own water's mirror lies on the water, over the fog its bed is seen through: the game colours deep water by an
    // area's own fog on the sea floor (Valkurm's lagoon), and a mirror under that fog showed on the beach's slope and
    // stopped at the area's edge, a straight line in the water.
    if (own_water) colour = lerp(sea ? truth_base(px) : lerp(float3((f >> 16) & 255, (f >> 8) & 255, f & 255) / 255, own * light, keep), seen, mirror);
    if (inside > 0 && !traced_job.y) colour = lerp(colour, max(truth_base(px) - term, 0) + keep * own * by_lamps, inside);
    if (glowing > 0 && !traced_job.y) colour = lerp(colour, max(truth_base(px) - term, 0), glowing);   // (its own light, as drawn)
    // (the share is in the picture's units, fogged already; path tracing's, `cached`, at the sun's dial; the sea's is in
    // the game's picture under it)
    if (traced_job.y <= 1 && !sea) colour += sunlit * (1 - mirror) * body * (cached ? cave.y : 1);
    // The relief's share of the light from all round (the renderer's relief_marked: the meters' light at the bent normal
    // over theirs at the smooth one) goes with the surface's colour the grain remover divides by, for the share of this
    // pixel's light that comes from all round (the meters' against the sun's or moon's on it): the bump map's shading
    // then stays as the texture does. The light itself is as traced; it carried that shading only as grain, which the
    // grain remover smoothed away (Fei'Yin's rock kept three quarters of ray tracing's detail).
    float relief = 1;
    if (!marked) {
        const uint q = ((l.y >> 2) & 15) | (((l.y >> 17) & 15) << 4);
        const float3 w = float3(0.2126, 0.7152, 0.0722);
        const float round_light = dot(keep * own * held, w), sun_light = dot(sunlit, w);
        if (q) relief = lerp(1, exp2((float(q) - 128) / 127), round_light / max(round_light + sun_light, 1e-6));
    }
    albedo = lerp(0.5, 0.5 * own * relief * (1 - mirror), keep);
    specular = mirror > 0 ? mirror * keep * tint : truth_specular(0.04, 1, dot(n, toward));
    if (own_water) { albedo = lerp(0.5, sea ? 0.5 : 0.5 * own, keep) * (1 - mirror); specular = mirror; }   // (the sea's: even, or the grain remover put each bed's own colour back)
    mirror_light = float4(seen, (own_water ? mirror : mirror * keep) * (traced_job.y ? 1 : (1 - inside) * (1 - glowing)));
    if (wet && (traced_job.x & 512)) mirrored = mirror_light.a * seen;
    // The target's flash: its light from all round (not the sun's) that much brighter, the added light white, as the game
    // pulls its flat light toward grey (on its own colour: the texture keeps its hue); the colour the grain remover
    // divides by goes up with it, so the flash is not smoothed over frames as light is (it lagged on the way up and fell
    // at once).
    if (flash > 0 && !traced_job.y) {
        const float3 w = float3(0.2126, 0.7152, 0.0722);
        const float up = flash * dot(max(colour - sunlit * (1 - mirror) * body, 0), w) / max(dot(colour, w), 1e-4);
        colour += up * dot(colour, w) * own / max(dot(own, w), 1e-4);
        albedo *= 1 + up;
    }
    normal = n;
    return true;
}
[numthreads(8, 8, 1)]
void truth(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)size.x || id.y >= (uint)size.y) return;
    const uint2 px = id.xy;
    uint rng = hash(px.x | (px.y << 16)) ^ hash(show.z * 0x9e3779b9u + 0x632be5abu);
    float3 colour, albedo, normal, specular, mirrored;   // (the water's mirror stays under the effects in this view)
    float4 mirror_light;
    float rough, far;
    const bool ours = truth_pixel(px, rng, kTruthBounces, false, colour, albedo, normal, rough, specular, far, mirrored, mirror_light);
    if (!ours) colour = view_colour[px].rgb;   // the game's picture, its effects in it
    const uint i = px.y * uint(size.x) + px.x;
    const float4 total = (show.y ? truth_sum[i] : float4(0, 0, 0, 0)) + float4(colour, 1);
    truth_sum[i] = total;
    // The game's effects over our surface (spells, glows, particles), laid over the light.
    const float3 mean = total.rgb / total.w;
    lit[px] = float4(saturate(ours && (true_job.w & 1) ? effects(mean, view_colour, view_before, px) : mean), 1);
}

// ---- Ray tracing's reflections (Slot::water and surface shine outside path tracing) --------------------------------
// Path tracing's mirrors over ray tracing's picture (the sun pass's), after the sun pass and before the air is laid on
// (look_role.cpp's mirror_pass): the same pixel (truth_look), water (water_share, water_seen) and surface shine
// (truth_shine_at, truth_shine_seen), laid over the picture as path tracing lays them over its own light: the water's on
// the game's water sheet and on our own water (Water (Trial)) over the pixel as drawn, over the game's effects too (its
// moving water), as path tracing lays it with Water (Trial); on the game's water planes and our surfaces under the
// pixel's fog. A shiny pixel sends its mirror ray every frame (path tracing picks it or a bounce). Where no open sky is
// seen and the game's own light stands (bounce_closed), none.
[numthreads(8, 8, 1)]
void mirrors(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)size.x || id.y >= (uint)size.y) return;
    const uint2 px = id.xy;
    uint rng = hash(px.x | (px.y << 16)) ^ hash(show.z * 0x9e3779b9u + 0x632be5abu);
    // (smoothed after, traced_job.x's bit 11: the mirror light and the surface it lies on written apart, for our own grain
    // remover's mirror lane, look_clean.hlsl; nothing at a pixel with no mirror)
    const bool apart = (traced_job.x & 2048) != 0;
    if (apart) trace_mirror[px] = 0, trace_normal[px] = 0;
    Look s;
    truth_look(px, s);
    if (!s.kind) return;
    const bool water = s.kind == 1 || s.wet;
    const float3 toward = normalize(inverse_view[3].xyz - (s.kind == 1 ? s.at : s.p));
    Shine h = (Shine)0;
    if (!water) {   // (the game's water sheet has no surface of ours to shine)
        h = truth_shine_at(s, toward);
        if (!(h.share > 0)) return;
    }
    float inside = 0;
    const float edge = (true_job.w >> 16) * 1e-5;
    if (s.kind == 2 && edge > 0) {
        float sky;
        const float4 met = bounce_read(s.p, s.n, s.face, sky);
        inside = bounce_closed(met, sky, edge);
        if (inside >= 1) return;
    }
    float far;
    float3 seen;
    float mirror;
    if (water) {
        seen = water_seen(s.at, toward, rng, far);
        mirror = (s.kind == 2 ? s.shallow * (1 - inside) : 1) * water_share(toward);
    } else {   // surface shine: its glint where the sun or moon reaches the pixel: the sun pass's own answer where it traced
               // it this frame, else one ray (as path tracing's light on it; none where the sun has no share)
        const float shaded = (traced_job.x & 4096) ? view_shade[px].x : -1;
        const bool sun_free = shaded >= 0 ? shaded < 0.5 && sun.w > 0.5 && any(view_sun_term[uint3(px, 0)].rgb > 0)
                                          : any(truth_sunlit(px, s, 2 * view_w(s.d) * size.w / projection.y, rng) > 0);
        seen = truth_shine_seen(s, h, toward, rng, far, false, sun_free);
        mirror = h.share * (1 - inside) * (1 - s.glowing);   // (a glowing body's own light stays, as path tracing's)
    }
    const float4 was = lit[px];
    float3 colour = lerp(was.rgb, seen, mirror);
    float share = mirror;   // (the mirror light's share of the colour: by the fog's below)
    if (s.kind == 2 && !s.own_water) {   // (the fog colour of the pixel's own piece, as truth_pixel's)
        const uint area = (s.l.y & 1) | ((s.l.y >> 15) & 2);
        const uint f = area ? asuint(traced_more[area]) : true_job.x;
        const float3 fog = float3((f >> 16) & 255, (f >> 8) & 255, f & 255) / 255;
        // A surface's mirror lies under the game's effects (a spell's glow), as path tracing lays them: the light they
        // add is taken off before and put back after (this picture adds its own light to the game's, so the glow in
        // it is the game's own). The water's lies over them, as path tracing's with Water (Trial).
        const float3 added = !water && (true_job.w & 1) ? max(view_colour[px].rgb - view_before[px].rgb, 0) : 0;
        const float3 base = max(was.rgb - added, 0);
        colour = base + mirror * (s.keep * seen - (base - (1 - s.keep) * fog)) + added;
        share = mirror * s.keep;
    }
    if (apart && share > 0) {   // the picture without the mirror's light, which `add` lays back on smoothed
        colour -= share * seen;
        trace_mirror[px] = float4(seen, share);
        trace_normal[px] = float4(water ? float3(0, -1, 0) : h.n, water ? 0.08 : h.rough);
    }
    lit[px] = float4(max(colour, 0), was.a);
}

// ---- Path tracing (Slot::traced) -----------------------------------------------------------------------------------
// The true picture's light at one frame for every pixel, grainy: nothing is added up here. Its first bounces are
// traced (traced_job.x of them) and what comes after is read from the light meters, which hold it without grain.
// DLSS Ray Reconstruction then removes the grain and brings the picture to the result's size (look_rr.cpp), told each
// pixel's surface by the pictures written beside the light (a surface is matte unless surface shine gives it a mirror:
// truth_pixel's shine). The game's effects are not in our light (the picture before them is the base
// wherever a pixel is not ours: water, the sky, the game's own draws, a fading character): they are laid over it here,
// before the grain is removed (look_common.hlsli's effects: exact for effects that add light and for those that darken, close for
// those that blend), and Ray Reconstruction gets the picture without them beside it (trace_under), which tells it what
// is an effect. (Added after it, by the helper's last step, one frame's hard edge of the water lay on the smoothed edge of
// whatever stood before it, and flashed.)
[numthreads(8, 8, 1)]
void traced(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)size.x || id.y >= (uint)size.y) return;
    const uint2 px = id.xy;
    uint rng = hash(px.x | (px.y << 16)) ^ hash(show.z * 0x9e3779b9u + 0x632be5abu);
    float3 colour, albedo, normal, specular, mirrored = 0;
    float4 mirror_light = 0;
    float rough, far;
    float3 ball = 0;
    const bool balled = lamp_more.x && lamp_ball(px, ball);   // the check: the ball in this pixel's place, a pixel not ours
    if (!balled && truth_pixel(px, rng, clamp(traced_job.x & 255, 1, kTruthBounces), true, colour, albedo, normal, rough, specular, far, mirrored, mirror_light)) {
        if (traced_job.y == 5) colour = albedo;
        if (traced_job.y == 6) colour = normal * 0.5 + 0.5;
        if (traced_job.y == 5 || traced_job.y == 6) mirror_light = 0;   // (these check views hold no light)
        trace_albedo[px] = float4(saturate(albedo), 1);
        trace_normal[px] = float4(normal, rough);
        trace_specular[px] = float4(saturate(specular), 1);
        trace_far[px] = far;
    } else {
        colour = balled ? ball : truth_base(px) * (depth[px] >= 1 ? cave.z : 1);   // (the open sky at its dial)
        trace_albedo[px] = float4(0.5, 0.5, 0.5, 1);
        trace_normal[px] = 0;
        trace_specular[px] = 0;
        trace_far[px] = 65504.0;
        mirror_light = 0;
    }
    trace_under[px] = float4(colour, 1);
    trace_mirror[px] = mirror_light;
    // (The water's mirror lies on the water the game draws as an effect, not under it: darkened by the sea's sheet, the
    // open sea mirrored nothing beside a lagoon that did.)
    if ((true_job.w & 1) && !balled) colour = effects(colour - mirrored, view_colour, view_before, px) + mirrored;
    trace_colour[px] = float4(colour, 1);
}
