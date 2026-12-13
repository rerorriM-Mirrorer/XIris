// The motion picture's programs (look_motion.cpp). Compiled by the build with the Windows SDK's fxc
// (src/d3d8/CMakeLists.txt) and embedded; MEASURES, BINS and CLASSES follow look_motion.hpp's MotionStats.
cbuffer Frame : register(b0) {
    float4 size;          // real width, height, 1/width, 1/height of the world picture
    float4 projection;    // P._11, P._22, P._31, P._32 of this frame
    float4 depth_map;     // P._43, P._34*P._33, P._34, fresh
    row_major float4x4 relative;              // this frame's view space to last frame's
    row_major float4x4 previous_projection;
    float4 view;          // check view, motion made, previous picture kept, one step of the world depth
    float4 jitter;        // Stage 3: this frame's camera shift (xy), the kept previous picture's (zw); real pixels, y down
};
cbuffer Draw : register(b1) { row_major float4x4 to_clip; row_major float4x4 previous_to_clip; float4 draw; };   // kind/255, bias, cut-out
Texture2D cutout : register(t5);        // a cut-out surface's base texture
SamplerState cut_sampler : register(s1);
Texture2D<float> depth : register(t0);
Texture2D<float2> motion : register(t1);
Texture2D<float> kind : register(t2);
Texture2D<float4> world : register(t3);
Texture2D<float4> previous : register(t4);
SamplerState lin : register(s0);

// The distance along the view (clip w) of a depth: d = P._34*P._33 + P._43 / w.
float view_w(float d) { return depth_map.x / (d - depth_map.y); }
float4 vs_full(uint id : SV_VertexID) : SV_Position {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
}
// Every draw is moved half a real pixel (the game's pixel centres) and by the frame's camera shift, so pixel (i, j)
// shows the point at (i, j) - jitter.xy, unshifted.
float2 ndc_of(float2 at) { return float2(2 * at.x * size.z - 1, 1 - 2 * at.y * size.w); }
// The motion the camera alone gives the surface at an unshifted point: rebuilt in this frame's view space from its
// depth, moved into last frame's view space and projected with last frame's projection. The sky (depth 1) is a direction.
float2 camera_motion(float2 at, float d) {
    const float2 ndc = ndc_of(at);
    const float s = depth_map.z;
    float4 p;
    if (d < 1) {
        const float w = view_w(d), z = s * w;
        p = float4((ndc.x * w - z * projection.z) / projection.x, (ndc.y * w - z * projection.w) / projection.y, z, 1);
    } else p = float4((ndc.x - s * projection.z) / projection.x, (ndc.y - s * projection.w) / projection.y, s, 0);
    const float4 c = mul(mul(p, relative), previous_projection);
    return c.w <= 0 ? float2(0, 0) : (c.xy / c.w - ndc) * float2(0.5, -0.5) * size.xy;
}
struct Out { float2 motion : SV_Target0; float kind : SV_Target1; float depth : SV_Target2; };
Out ps_camera(float4 pos : SV_Position) {
    const int2 px = int2(pos.xy);
    const float d = depth.Load(int3(px, 0));
    Out o;
    o.motion = depth_map.w != 0 ? float2(0, 0) : camera_motion(float2(px) - jitter.xy, d);
    o.kind = 0;
    o.depth = d;   // the depth DLSS is given: the world depth as stored
    return o;
}
struct Replay { float4 pos : SV_Position; float4 now : NOW; float4 before : BEFORE; float2 uv : TEXCOORD0; float alpha : ALPHA; };
Replay vs_replay(float3 p : POSITION, float3 q : PREVIOUS, float4 colour : COLOR, float2 uv : TEXCOORD) {
    Replay o;
    o.uv = uv; o.alpha = colour.a;   // a surface without attributes reads zeros (only cut-outs use them)
    o.now = mul(float4(p, 1), to_clip);
    o.before = mul(float4(q, 1), previous_to_clip);
    o.pos = o.now;
    // The half-pixel shift and the frame's camera shift every world draw gets: the same pixels as drawn, so the depth
    // test below reads the surface the picture shows. now and before stay unshifted: the motion is unshifted.
    o.pos.xy += float2(size.z, -size.w) * (1 + 2 * jitter.xy) * o.now.w;
    return o;
}
// Only where this surface is the one the world picture shows: the stored depth, less the draw's bias (steps toward the
// camera), at this surface's distance, within a small share, three depth steps there and the surface's slope.
bool shown(Replay v) {
    const float w = v.now.w;
    const float tolerance = max(0.002, 0.0005 * w) + 3 * w * w * view.w / abs(depth_map.x) + 0.5 * fwidth(w);
    const float d = depth.Load(int3(v.pos.xy, 0));
    return d < 1 && abs(view_w(d + draw.y * view.w) - w) <= tolerance;
}
struct Moved { float2 motion : SV_Target0; float kind : SV_Target1; };
Moved ps_replay(Replay v) {
    // A cut-out surface covers only what its draw covered: the scenery shader's own rule (scenery_renderer.cpp ps_main).
    if (draw.z > 0.5) {
        const float texel = draw.z > 1.5 ? 1 : cutout.Sample(cut_sampler, v.uv).a;
        clip(floor(saturate(4 * texel * v.alpha) * 255 + .5) - 96.5);
    }
    if (!shown(v) || v.before.w <= 0) discard;
    Moved o;
    o.kind = draw.x;
    o.motion = (v.before.xy / v.before.w - v.now.xy / v.now.w) * float2(0.5, -0.5) * size.xy;
    return o;
}
// The rings' mask (other programs' outlines, actor_outlines.hpp; LookMotion::rings): at the window's size (jitter.zw
// here) and without the frame's camera shift, only the game's half pixel, so the rings stand still under DLSS and FSR.
Replay vs_rings(float3 p : POSITION, float3 q : PREVIOUS, float4 colour : COLOR, float2 uv : TEXCOORD) {
    Replay o;
    o.uv = uv; o.alpha = colour.a;
    o.now = mul(float4(p, 1), to_clip);
    o.before = o.now;
    o.pos = o.now;
    o.pos.xy += float2(1, -1) / jitter.zw * o.now.w;
    return o;
}
// A body asked for: its outline's colour times its opacity, and the opacity; its depth. Not where the world depth (the
// world picture's pixel there, with the camera shift) holds something nearer than the body by more than a small share
// of its distance: a wall, another character. draw: the colour (0xRRGGBB, a whole number), bias, opacity, the body's
// number (1, 2, ...: 0 is none).
struct Ringed { float4 colour : SV_Target0; float2 depth : SV_Target1; };
Ringed ps_rings(Replay v) {
    const float2 at = v.pos.xy * size.xy / jitter.zw + jitter.xy;
    const float d = depth.Load(int3(clamp(int2(at), 0, int2(size.xy) - 1), 0));
    const float w = v.now.w;
    if (d < 1 && view_w(d + draw.y * view.w) < w - max(0.05, 0.02 * w)) discard;
    const uint c = uint(draw.x);
    Ringed o;
    o.colour = float4(float3((c >> 16) & 255, (c >> 8) & 255, c & 255) / 255 * draw.z, draw.z);
    o.depth = float2(v.pos.z, draw.w);
    return o;
}
// Where last frame's picture showed the point this pixel shows, before any motion: the camera shifts differ.
float2 still_at(float2 centre) { return centre + jitter.zw - jitter.xy; }
// A place outside last frame's picture has no history (the camera shift's edge): left out, not clamped.
bool outside(float2 at) { return any(at < 0.5) || any(at > size.xy - 0.5); }
// Last frame's picture at a position in pixels, re-sampled with Catmull-Rom: sharp, and exact when the position falls
// on a pixel centre, so the error of a sub-pixel motion is not inflated by a bilinear blur of fine detail.
float3 previous_at(float2 pos) {
    const float2 p = pos - 0.5, b = floor(p), t = p - b;
    const float2 w[4] = { t * (-0.5 + t * (1 - 0.5 * t)), 1 + t * t * (-2.5 + 1.5 * t), t * (0.5 + t * (2 - 1.5 * t)), t * t * (-0.5 + 0.5 * t) };
    const int2 last = int2(size.xy) - 1;
    float3 s = 0;
    [unroll] for (int y = 0; y < 4; ++y)
        [unroll] for (int x = 0; x < 4; ++x)
            s += w[x].x * w[y].y * previous.Load(int3(clamp(int2(b) + int2(x - 1, y - 1), int2(0, 0), last), 0)).rgb;
    return saturate(s);
}
float3 hue(float h) { return saturate(abs(frac(h + float3(0, 2, 1) / 3) * 6 - 3) - 1); }
float4 ps_view(float4 pos : SV_Position) : SV_Target {
    const int2 px = int2(pos.xy);
    const float3 c = world.Load(int3(px, 0)).rgb;
    const float3 grey = dot(c, float3(0.299, 0.587, 0.114)) * 0.3;
    const uint mode = uint(view.x);
    if (mode == 3) {   // depth (what DLSS is given): near white, far dark; the sky dark blue
        const float d = depth.Load(int3(px, 0));
        if (d >= 1) return float4(0.04, 0.06, 0.18, 1);
        const float t = saturate(log2(max(view_w(d), 0.5) / 0.5) / log2(4000.0));
        return float4((1 - t).xxx, 1);
    }
    if (view.y == 0) return float4(grey, 1);   // no motion picture this frame
    const float2 m = motion.Load(int3(px, 0));
    if (mode == 1) {   // motion: the colour is the direction, the strength the speed (24 pixels a frame and more: full)
        const float len = length(m);
        return float4(lerp(grey, hue(atan2(m.y, m.x) / 6.2831853 + 0.5), len > 0 ? saturate(sqrt(len / 24)) : 0), 1);
    }
    if (mode == 4) {   // kind: camera only grey, characters orange, moving scenery cyan, wind green
        const uint k = min(uint(kind.Load(int3(px, 0)) * 255 + 0.5), 3);
        const float3 colours[4] = { grey, float3(1, .55, .1), float3(.1, .8, 1), float3(.3, 1, .3) };
        return float4(lerp(grey, colours[k], k ? 0.75 : 0), 1);
    }
    // error: how far this frame's colour is from last frame's at the place the motion says the pixel came from
    if (view.z == 0) return float4(grey * float3(1, .6, 1), 1);   // no picture of last frame yet
    const float2 still = still_at(pos.xy);
    if (outside(still)) return float4(grey, 1);   // no history here: the camera shift's edge
    const float3 e = abs(c - previous_at(still + m));
    return float4(lerp(grey, float3(1, .15, .05), saturate(max(e.r, max(e.g, e.b)) * 4)), 1);
}
#define BINS 64
#define MEASURES 4
#define CLASSES 5
#define STRIDE (1 + MEASURES + MEASURES * BINS)
#define BUCKETS (4 * CLASSES)
RWByteAddressBuffer totals : register(u0);
groupshared uint local_totals[BUCKETS * STRIDE];
groupshared uint local_skipped;
uint error_bin(uint steps) { return steps < 32 ? steps : min(32 + (steps - 32) / 7, BINS - 1); }
[numthreads(16, 16, 1)]
void cs_stats(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    for (uint i = gi; i < BUCKETS * STRIDE; i += 256) local_totals[i] = 0;
    if (gi == 0) local_skipped = 0;
    GroupMemoryBarrierWithGroupSync();
    const int2 px = int2(id.xy) * 2;   // every other pixel each way
    const float2 still = still_at(float2(px) + 0.5);   // with the shift off: the pixel centre itself
    if (px.x < int(size.x) && px.y < int(size.y) && outside(still)) InterlockedAdd(local_skipped, 1);
    else if (px.x < int(size.x) && px.y < int(size.y)) {
        const uint k = min(uint(kind.Load(int3(px, 0)) * 255 + 0.5), 3);
        const float3 c = world.Load(int3(px, 0)).rgb;
        const float2 m = motion.Load(int3(px, 0));
        // The camera's motion as the 16-bit motion picture would hold it, so storage rounding is not counted as motion.
        const float2 cam = f16tof32(f32tof16(camera_motion(float2(px) - jitter.xy, depth.Load(int3(px, 0)))));
        // The pixel's own motion (ours less the camera's), beyond what 16 bits can resolve: its class. Camera-only pixels
        // have none by definition.
        const float own = k ? max(0, length(m - cam) - exp2(-10) * max(length(m), length(cam))) : 0;
        const uint cls = own < 0.05 ? 0 : own < 0.25 ? 1 : own < 0.5 ? 2 : own < 1 ? 3 : 4;
        // Last frame's colour where our motion, the camera's motion alone, no motion, and our motion with its own part
        // reversed say this pixel came from. Without a camera shift `still` is the pixel centre, where the re-sample is
        // the exact pixel.
        const float3 at[MEASURES] = { previous_at(still + m), previous_at(still + cam), previous_at(still),
                                      previous_at(still + 2 * cam - m) };
        const uint base = (k * CLASSES + cls) * STRIDE;
        InterlockedAdd(local_totals[base], 1);
        [unroll] for (uint n = 0; n < MEASURES; ++n) {
            const float3 e = abs(c - at[n]);
            const uint steps = uint(max(e.r, max(e.g, e.b)) * 255 + 0.5);   // 8-bit steps
            InterlockedAdd(local_totals[base + 1 + n], steps);
            InterlockedAdd(local_totals[base + 1 + MEASURES + n * BINS + error_bin(steps)], 1);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint j = gi; j < BUCKETS * STRIDE; j += 256) if (local_totals[j]) totals.InterlockedAdd(j * 4, local_totals[j]);
    if (gi == 0 && local_skipped) totals.InterlockedAdd(BUCKETS * STRIDE * 4, local_skipped);
}
