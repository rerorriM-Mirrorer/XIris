// What more than one of the helper's programs computes, written once so the copies cannot drift apart. Included after
// the program's own declarations. The part under LOOK_VIEW reads the view's constants (inverse_view, projection,
// depth_map, size, jitter): the sun pass (look_sun.hlsl) and path tracing (look_bounce.hlsl) have them and define it;
// grain removal (look_clean.hlsl) and the shadow maps (look_maps.hlsl) take the part above it. The lamps' shared
// functions are in look_lamps.hlsli.
#ifndef LOOK_COMMON_HLSLI
#define LOOK_COMMON_HLSLI
// A 32-bit integer hash: the sun pass's and the shadow maps' dither, path tracing's random numbers.
uint hash(uint x) {
    x ^= x >> 16;
    x *= 0x7feb352d;
    x ^= x >> 15;
    x *= 0x846ca68b;
    x ^= x >> 16;
    return x;
}
// Our raster's true face normal (view space), from its octahedral 16 + 16 bits (x low, y high; pipeline.hpp's oct16).
float3 unoct(uint q) {
    const float2 e = float2(asint(uint2(q << 16, q)) >> 16) / 32767;
    float3 n = float3(e, 1 - abs(e.x) - abs(e.y));
    const float t = saturate(-n.z);
    n.xy += float2(n.x >= 0 ? -t : t, n.y >= 0 ? -t : t);
    return normalize(n);
}
// A cut-out's stored card distance (scenery_renderer.cpp's ps_sun_cut) is the surface shown when it is the depth's own
// within a fiftieth. A character writes none: what is stored under it is the scenery behind, farther off. Within a
// thousandth, whole trees and patches of grass came out up to a hundredth off in some frames while walking, were taken
// for characters, and flashed to the picture without path tracing.
bool card_shown(float exact, float w) { return abs(exact - w) <= 0.02 * w; }
// The game's effects at pixel `px` laid over light `light` that is not the game's (path tracing's, grain removal's), from
// the game's picture `colour` and the same before its effects `before`: what they added, as light (exact for an effect
// that adds light, a spell's glow), and what they darkened, by the share they darkened it (exact for one that darkens,
// smoke). Taken as one difference, a spell's dark smoke over shade took more than the traced light held there (the
// picture before effects has no shadow under path tracing) and went black.
float3 effects(float3 light, Texture2D<float4> colour, Texture2D<float4> before, uint2 px) {
    const float3 v = colour[px].rgb, b = before[px].rgb;
    return light * lerp(1, min(v, b) / max(b, 1e-4), step(1.0 / 255, b)) + max(v - b, 0);   // (untouched: the same to the bit)
}
#ifdef LOOK_VIEW
// The picture's rays meet a swaying plant as it stands this frame (look_scene.cpp: its instance with mask 1; its
// first pose, kept for the light meters, has mask 2; a still shape has both).
#define PICTURE_RAYS 1
float view_w(float d) { return depth_map.x / (d - depth_map.y); }
// The world point pixel `px` shows at view distance `w` (the unshifted point (i, j) - jitter).
float3 point_at(int2 px, float w) {
    const float2 at = float2(px) - jitter.xy;
    const float2 ndc = float2(2 * at.x * size.z - 1, 1 - 2 * at.y * size.w);
    const float z = depth_map.z * w;
    const float3 p = float3((ndc.x * w - z * projection.z) / projection.x, (ndc.y * w - z * projection.w) / projection.y, z);
    return mul(float4(p, 1), inverse_view).xyz;
}
#endif
#endif
