// Bounce light: reading the light meters. One text for both programs: the
// look helper's passes include it (look_bounce.hlsl, compiled by dxc) and the renderer's scenery shader gets it as a
// string (src/d3d8/CMakeLists.txt writes it out for scenery_renderer.cpp, compiled by D3DCompile), so the two can never
// read the pictures differently. Written from the published method (Majercik et al. 2019, "Dynamic Diffuse Global
// Illumination with Ray-Traced Irradiance Fields"): no code of NVIDIA's is copied.
//
// Before this text the includer declares:
//   Texture2D<float4> bounce_light;   each meter's light by direction
//   Texture2D<float2> bounce_reach;   how far each meter sees by direction, and that squared
//   SamplerState bounce_linear;       linear, clamped
//   float4 bounce_grid[3];            each grid's first cell (x, y, z: whole numbers) and its meter spacing in units
//   float4 bounce_middle;             the point the grids are centred on (world units) and, in w, how many cells up or
//                                     down from it each grid's middle sits
// The layout is look_protocol.hpp's: a meter's world cell wrapped into its grid's size gives its number in its z layer,
// x + y * nx; its square is in column (that number % BOUNCE_ROW_SQUARES) and row (the grid's first row + z * nx * ny /
// BOUNCE_ROW_SQUARES + that number / BOUNCE_ROW_SQUARES), so a grid follows the character without its meters moving. The
// finest grid is 64 x 32 x 64 meters (out to the 50 units the game shows characters at), the others 32 x 16 x 32.
#define BOUNCE_GRIDS 3
#define BOUNCE_ROW_SQUARES 512
#define BOUNCE_ROWS 320
#define BOUNCE_LIGHT_TILE 8
#define BOUNCE_REACH_TILE 16
static const int3 kBounceCount[BOUNCE_GRIDS] = { int3(64, 32, 64), int3(32, 16, 32), int3(32, 16, 32) };
static const int kBounceRowBase[BOUNCE_GRIDS] = { 0, 256, 288 };
// Where a cell's meter sits in it, in cells. Not on whole heights: the game's floors often are, and a meter lying in a
// floor would see under it.
static const float3 kBounceAt = float3(0.5, 0.37, 0.5);
// A unit vector on the square [-1, 1] x [-1, 1] (octahedral), and back.
float2 bounce_oct(float3 n) {
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    if (n.z >= 0) return n.xy;
    return (1 - abs(n.yx)) * float2(n.x >= 0 ? 1 : -1, n.y >= 0 ? 1 : -1);
}
float3 bounce_unoct(float2 e) {
    float3 n = float3(e, 1 - abs(e.x) - abs(e.y));
    const float t = saturate(-n.z);
    n.xy += float2(n.x >= 0 ? -t : t, n.y >= 0 ? -t : t);
    return normalize(n);
}
// The meter of world cell `cell`: where it is, and the corner of its square in a picture of `tile`-texel squares.
float3 bounce_meter(int3 cell, float spacing) { return (float3(cell) + kBounceAt) * spacing; }
// A grid's place `s` (0 to its size - 1 on each axis) as its square's column and row.
uint2 bounce_place(int3 s, int grid) {
    const int3 n = kBounceCount[grid];
    const uint number = uint(s.x + s.y * n.x);
    return uint2(number % BOUNCE_ROW_SQUARES, uint(kBounceRowBase[grid]) + uint(s.z) * uint(n.x * n.y / BOUNCE_ROW_SQUARES) + number / BOUNCE_ROW_SQUARES);
}
float2 bounce_square(int3 cell, int grid, float tile) {
    return float2(bounce_place(cell & (kBounceCount[grid] - 1), grid)) * tile;
}
// Where direction `n` falls in a square at `corner` (texels; the square's outer ring is its border), as the sampler wants it.
float2 bounce_light_at(float2 corner, float3 n) {
    return (corner + 1 + (bounce_oct(n) * 0.5 + 0.5) * (BOUNCE_LIGHT_TILE - 2)) /
           float2(BOUNCE_ROW_SQUARES * BOUNCE_LIGHT_TILE, BOUNCE_ROWS * BOUNCE_LIGHT_TILE);
}
float2 bounce_reach_at(float2 corner, float3 n) {
    return (corner + 1 + (bounce_oct(n) * 0.5 + 0.5) * (BOUNCE_REACH_TILE - 2)) /
           float2(BOUNCE_ROW_SQUARES * BOUNCE_REACH_TILE, BOUNCE_ROWS * BOUNCE_REACH_TILE);
}
// The light grid `g`'s meters hold for a surface at world point `p` that faces `n` (unit; the way its light is asked
// for), whose true face is `face` (unit; the point is lifted off the surface along it before the meters are asked).
// rgb: the light, in the game's own units (as its ambient light); a: how much the meters know there, 0 to 1: nothing
// far from the grids' middle point (below), or where no meter sees the point. `sky`: how much open sky the same meters
// see, 0 (a roof all over) to 1 (the open), by the same weights.
float4 bounce_read_grid(float3 p, float3 n, float3 face, int g, out float sky) {
    sky = 0;
    const float spacing = bounce_grid[g].w;
    const float3 lifted = p + face * (0.25 * spacing);
    const float3 q = lifted / spacing - kBounceAt;
    const float3 low = floor(q), f = q - low;
    // How much this grid may say here, by the point's distance in cells from the grids' middle point (which glides with
    // the character): all of it within half its size less 5 cells (4.5 up and down: the finest grid 27 cells across and
    // 11.5 in height, 54 and 23 units), nothing beyond half its size less 3 (2.5). So the outermost cells are never read
    // (their meters may still be measuring after a step), and the hand-over to the next grid does not jump when the grid
    // follows the point by a whole cell.
    const float3 middle = bounce_middle.xyz / spacing - kBounceAt + float3(0, bounce_middle.w, 0);
    const float3 margin = float3(kBounceCount[g]) * 0.5 - abs(q - middle) - float3(3, 2.5, 3);
    const float inside = saturate(min(margin.x, min(margin.y, margin.z)) * 0.5);
    if (inside <= 0) return 0;
    float3 sum = 0;
    float weight = 0, open = 0;
    // Let scenery issue the eight independent reads together. Keep the loop for path tracing (faster there)
    // and character draws (unrolling added a third of a second compiling each new kind of draw).
#ifdef XI12_OWN
    [unroll]
#else
    [loop]
#endif
    for (int i = 0; i < 8; ++i) {
        const int3 corner = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        const int3 cell = int3(low) + corner;
        const float3 meter = bounce_meter(cell, spacing);
        // A meter behind the surface counts for little, smoothly.
        const float toward = (dot(normalize(meter - p), n) + 1) * 0.5;
        float w = toward * toward + 0.2;
        // A meter that cannot see the point counts for little: where the point is farther than the meter sees that way on
        // average, by how unusual that distance is among what it sees (Chebyshev's bound, cubed).
        const float3 from = lifted - meter;
        const float r = length(from);
        const float2 seen = bounce_reach.SampleLevel(bounce_linear, bounce_reach_at(bounce_square(cell, g, BOUNCE_REACH_TILE), from / max(r, 1e-5)), 0);
        if (r > seen.x) {
            const float spread = abs(seen.x * seen.x - seen.y), bound = spread / (spread + (r - seen.x) * (r - seen.x));
            w *= bound * bound * bound;
        }
        w = max(w, 1e-6);
        if (w < 0.2) w *= w * w * 25;   // small weights fall away faster, so a meter behind a wall does not tint
        const float3 t = lerp(1 - f, f, float3(corner));
        w *= t.x * t.y * t.z;
        // (blended on a square-root scale, which the eye reads as even; the open sky as it is: one value a square)
        const float4 held = bounce_light.SampleLevel(bounce_linear, bounce_light_at(bounce_square(cell, g, BOUNCE_LIGHT_TILE), n), 0);
        sum += w * sqrt(max(held.rgb, 0));
        open += w * held.a;
        weight += w;
    }
    const float3 e = sum / max(weight, 1e-12);
    sky = open / max(weight, 1e-12);
    return float4(e * e, inside * saturate(weight * 50));
}
// The same over all the grids, the finest that knows first: rgb the light times how much is known, a how much is known;
// `sky` the open sky the meters see times how much is known.
float4 bounce_read(float3 p, float3 n, float3 face, out float sky) {
    float4 r = 0;
    sky = 0;
    [loop] for (int g = 0; g < BOUNCE_GRIDS; ++g) {
        [branch] if (r.a < 0.999) {
            float open;
            const float4 s = bounce_read_grid(p, n, face, g, open);
            r.rgb += (1 - r.a) * s.a * s.rgb;
            sky += (1 - r.a) * s.a * open;
            r.a += (1 - r.a) * s.a;
        }
    }
    return r;
}
float4 bounce_read(float3 p, float3 n, float3 face) {
    float sky;
    return bounce_read(p, n, face, sky);
}
// How closed in a point is, 0 to 1, from bounce_read's answer `met` and `sky`: all of it where the meters that know the
// place see no open sky at all, none from the share `edge` of the open sky up (native.rt_lamps_enclosed_sky), and none
// where the meters know nothing.
float bounce_closed(float4 met, float sky, float edge) {
    return met.a * (1 - smoothstep(0, edge, sky / max(met.a, 1e-6)));
}
