// Path tracing's own grain remover, for every graphics card (Ray Reconstruction is NVIDIA's): the traced picture's
// grain taken out at the render size, then FSR brings it to the result's size as it does the game's picture (with DLSS,
// Ray Reconstruction does both: look_role.cpp's traced_pass runs this only before FSR). Our own code from the published idea (spatiotemporal variance-guided filtering,
// Schied et al. 2017: each pixel's light added up over the frames it stayed in view, then smoothed among its neighbours on
// the same surface, by less where its light is already steady).
//
// The light is filtered without each pixel's own colour, so a texture's detail never blurs, only the light on it. A pixel
// holds two lights, and each is filtered on its own (every program runs once for each: job.step.w's bit 4): the matte
// light, which is the traced picture less its mirror's share, divided by twice its diffuse colour (look_bounce.hlsl
// writes it at half) and multiplied back at the end; and what its mirror ray saw (look_bounce.hlsl's trace_mirror), which
// the surface's colour does not tint (a metal's own colour is in it already). (Both as one light, divided by the diffuse and specular colours together, kept the
// texture's pattern wherever the two lights differed, and the smoothing blurred it: with surface shine a far floor kept
// half its detail.) A pixel not ours (the sky, water, the game's own draws, a fading character: no normal of its own) is
// the traced picture as it is.
//
// `gather`: this frame's light added to the pixel's history, found where it stood last frame (the motion vectors), when
//   the surface there is the same (its normal and view distance); with it the light's first two moments (its brightness
//   and the brightness squared), whose difference is how grainy the pixel still is. The history is first kept within this
//   frame's light around the pixel (its mean, give or take twice its spread; as temporal anti-aliasing clamps its
//   history), so a moving shadow does not trail.
// `spread`: that grain's measure for each pixel, from its own history once it has four frames, else from its neighbours.
// `smooth`: one step of the smoothing (an a-trous wavelet: the same five taps each way, `step.z` pixels apart, 1, 2, 4,
//   8): neighbours on the same surface (normal, and view distance as the surface's slope predicts it), by how close their
//   light is to the pixel's, against its grain. No step's result goes back into the history: fed back (as the paper
//   does, with its first step's), each frame laid that smoothing on the history again, and the light's detail of a few
//   pixels went: tree shadows kept three fifths of it, and the picture a little way off looked out of focus.
// `finish`: the matte light multiplied back by the pixel's colour, the mirror's light added by its share, the game's
//   effects laid over it, into the picture the upscaler reads.
// `add`: ray tracing's reflections (look_role.cpp's mirror_clean), where only the mirror light is smoothed: its gather
//   writes the surfaces too (job.step.w's bit 7), and its last smoothing step's result is added to the sun pass's picture
//   by its share (look_bounce.hlsl's `mirrors` took that share off it).
// `prepare`: in their place, AMD's Ray Regeneration (look_fsr.hpp's FsrRegen) where it is chosen and runs: its pictures
//   from ours, the two lights as one (divided by the diffuse and specular colours together); AMD's result is then
//   `finish`'s first smoothing picture.
Texture2D<float4> under : register(t0);     // the traced picture before the game's effects
Texture2D<float4> traced : register(t1);    // ... and after them
Texture2D<float4> albedo : register(t2);    // half the diffuse colour (look_bounce.hlsl's `truth_pixel`)
Texture2D<float4> specular : register(t3);
Texture2D<float4> normal : register(t4);    // the world normal (0: not ours); a: roughness
Texture2D<float> depth : register(t5);      // the world depth as stored (near 0, far 1)
Texture2D<float2> motion : register(t6);    // to last frame's place, in pixels
Texture2D<float4> view_colour : register(t7);   // the game's picture (with its effects)
Texture2D<float4> view_before : register(t8);   // ... before them
RWTexture2D<float4> history[4] : register(u0);  // the light added up (rgb), and over how many frames (a; 0: no such light
                                                // here): the matte light's two, then the mirror light's two
RWTexture2D<float2> moments[4] : register(u4);  // its brightness and brightness squared, added up the same way
RWTexture2D<float4> surface[2] : register(u8);  // the world normal and 1 / the view distance (0: not ours)
RWTexture2D<float4> smoothed[2] : register(u10); // the light (rgb) and its grain (a; under 0: no such light here), one
                                                 // smoothing step to the next (the mirror light's steps, then the matte's)
RWTexture2D<float4> picture : register(u12);   // 8-bit, or float in an HDR world
RWTexture2D<float> regen_depth : register(u13);  // (AMD's Ray Regeneration only: `prepare`)
// What each pixel's mirror ray saw (rgb) and that light's share of the traced picture (a; 0: no mirror), as
// look_bounce.hlsl wrote it; the mirror light's last smoothing step leaves its result here (rgb) for `finish`.
RWTexture2D<float4> mirror : register(u14);
struct Job {
    float4 size;        // width, height, 1/width, 1/height
    float4 depth_map;   // P._43, P._34*P._33 (the view distance from the stored depth)
    uint4 step;         // x: this frame's history (0, 1); y: 1 no history (start afresh); z: the smoothing's spacing;
                        // w: bit 1 the game's effects laid over, bits 2 and 3
                        // which `smoothed` is read and written, bit 4 the mirror light (`finish`: the two lights apart),
                        // bit 5 the step's result goes to `mirror`, bit 6 the mirror light's gather writes the surfaces
                        // (no matte light: ray tracing's reflections)
};
ConstantBuffer<Job> job : register(b0);
#define MOST_FRAMES 32.0   // the history's weight is never under 1/32 of the new frame's... (1 / its frames)
#define LEAST_SHARE 0.1    // ... nor the light's share under a tenth (it follows a change within about ten frames)
#define LEAST_MOMENTS 0.2
#define CLAMP_SPREAD 2.0   // the history's clamp: this frame's mean around the pixel, give or take twice its spread
#define CLAMPED_FRAMES 3.0 // ... and a clamped history counts as this many frames at most
float bright(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
float3 reflects(uint2 px) { return max(2 * albedo[px].rgb + specular[px].rgb, 0.02); }   // (the two lights as one: AMD's)
float3 matte(uint2 px) { return max(2 * albedo[px].rgb, 0.02); }
bool ours(uint2 px) { const float3 n = normal[px].xyz; return dot(n, n) > 0.25; }
// This frame's light at a pixel of ours, without the surface's own colour: the matte light, or (`lane` 1) what the mirror
// saw; false where there is none (a pixel with no mirror has no mirror light).
bool light_at(uint2 px, uint lane, out float3 light) {
    const float4 m = mirror[px];
    light = lane ? m.rgb : max(under[px].rgb - m.a * m.rgb, 0) / matte(px);
    return !lane || m.a > 0;
}
float inverse_w(float d) { return (d - job.depth_map.y) / job.depth_map.x; }
#include "look_common.hlsli"   // (effects: the game's effects over a light that is not the game's)

// This frame's light's brightness around each pixel (a 5 x 5 square), for the history's clamp: the group's 8 x 8 pixels
// and two more each way, -1 where a pixel is not ours.
groupshared float around[12 * 12];
float light_bright(int2 q, uint lane) {
    float3 light;
    if (any(q < 0) || q.x >= (int)job.size.x || q.y >= (int)job.size.y || !ours(uint2(q)) || !light_at(uint2(q), lane, light)) return -1;
    return min(bright(light), 16);
}
[numthreads(8, 8, 1)]
void gather(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 in_group : SV_GroupThreadID, uint index : SV_GroupIndex) {
    const uint lane = (job.step.w >> 4) & 1;
    const int2 corner = int2(group.xy) * 8 - 2;
    for (uint k = index; k < 144; k += 64)
        around[k] = light_bright(corner + int2(k % 12, k / 12), lane);
    GroupMemoryBarrierWithGroupSync();
    if (id.x >= (uint)job.size.x || id.y >= (uint)job.size.y) return;
    const uint2 px = id.xy;
    const uint frame = job.step.x & 1, now = 2 * lane + frame, last = now ^ 1;   // (the surface is the matte light's run's)
    float3 light = 0;
    const bool mine = ours(px);
    if (!mine || !light_at(px, lane, light)) {
        history[now][px] = 0;
        moments[now][px] = 0;
        if ((!lane && !mine) || (job.step.w & 64)) surface[frame][px] = 0;
        return;
    }
    const float3 n = normalize(normal[px].xyz);
    const float iw = inverse_w(depth[px]);
    if (!lane || (job.step.w & 64)) surface[frame][px] = float4(n, iw);
    const float b = bright(light);
    if (b > 16) light *= 16 / b;   // (a rare ray that finds a lamp close by must not stay a speck for 32 frames)
    const float lb = min(b, 16);
    // Last frame's place, its four pixels around it, each counted where its surface is this one's.
    float4 sum = 0;
    float2 sum_m = 0;
    float total = 0;
    if (!job.step.y) {
        const float2 at = float2(px) + 0.5 + motion[px] - 0.5;
        const int2 base = int2(floor(at));
        const float2 t = at - float2(base);
        [unroll] for (uint k = 0; k < 4; ++k) {
            const int2 q = base + int2(k & 1, k >> 1);
            if (any(q < 0) || q.x >= (int)job.size.x || q.y >= (int)job.size.y) continue;
            const float4 s = surface[frame ^ 1][q];
            if (s.w <= 0 || dot(s.xyz, n) < 0.9 || abs(1 / s.w - 1 / iw) > 0.05 / iw + 0.05) continue;
            const float4 before = history[last][q];
            if (before.a <= 0) continue;   // (no such light there last frame)
            const float w = ((k & 1) ? t.x : 1 - t.x) * ((k >> 1) ? t.y : 1 - t.y);
            sum += w * before;
            sum_m += w * moments[last][q];
            total += w;
        }
    }
    float frames = 1;
    float3 added = light;
    float2 m = float2(lb, lb * lb);
    if (total > 0.01) {
        float4 before = sum / total;
        // The history kept within what this frame shows around the pixel (its light's mean, give or take twice its spread
        // there): where a shadow or a light moved, the old light is pulled in and the history shortened, so it follows
        // within a frame or two instead of trailing (a running character's shadow smeared behind its feet).
        float mean = 0, square = 0, count = 0;
        for (int y = 0; y < 5; ++y)
            for (int x = 0; x < 5; ++x) {
                const float a = around[(in_group.y + y) * 12 + in_group.x + x];
                if (a < 0) continue;
                mean += a, square += a * a, ++count;
            }
        mean /= count;   // (count is at least 1: the pixel itself)
        const float spread = sqrt(max(square / count - mean * mean, 0)), hb = bright(before.rgb);
        const float lo = mean - CLAMP_SPREAD * spread, hi = mean + CLAMP_SPREAD * spread;
        if (hb < lo || hb > hi) {
            before.rgb = hb > 1e-4 ? before.rgb * (clamp(hb, lo, hi) / hb) : light;
            before.a = min(before.a, CLAMPED_FRAMES);
        }
        frames = min(before.a + 1, MOST_FRAMES);
        added = lerp(before.rgb, light, max(1 / frames, LEAST_SHARE));
        m = lerp(sum_m / total, m, max(1 / frames, LEAST_MOMENTS));
    }
    history[now][px] = float4(added, frames);
    moments[now][px] = m;
}

[numthreads(8, 8, 1)]
void spread(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)job.size.x || id.y >= (uint)job.size.y) return;
    const uint2 px = id.xy;
    const uint frame = job.step.x & 1, now = 2 * ((job.step.w >> 4) & 1) + frame;
    const float4 h = history[now][px];
    const float4 s = surface[frame][px];
    if (s.w <= 0 || h.a <= 0) { smoothed[0][px] = float4(0, 0, 0, -1); return; }
    const float2 m = moments[now][px];
    // The grain of the light as added up, not of one frame's: a history of N frames holds a mean N times steadier (its
    // least share of a new frame makes it as steady as (2 - share) / share frames at most). Measured against one
    // frame's grain, light that had long settled was still smoothed as if it were fresh.
    float grain = max(m.y - m.x * m.x, 0) / clamp(h.a, 1, (2 - LEAST_SHARE) / LEAST_SHARE);
    if (h.a < 4) {   // too few frames yet: the moments of its neighbours on the same surface (7 x 7)
        float2 sm = 0;
        float total = 0;
        for (int y = -3; y <= 3; ++y)
            for (int x = -3; x <= 3; ++x) {
                const int2 q = int2(px) + int2(x, y);
                if (any(q < 0) || q.x >= (int)job.size.x || q.y >= (int)job.size.y) continue;
                const float4 sq = surface[frame][q];
                const float4 hq = history[now][q];
                if (sq.w <= 0 || hq.a <= 0) continue;
                const float w = pow(saturate(dot(sq.xyz, s.xyz)), 32) * (abs(sq.w - s.w) < 0.05 * s.w ? 1 : 0);
                const float b = min(bright(hq.rgb), 16);
                sm += w * float2(b, b * b);
                total += w;
            }
        sm /= max(total, 1e-6);
        grain = max(sm.y - sm.x * sm.x, 0);
    }
    smoothed[0][px] = float4(h.rgb, grain);
}

[numthreads(8, 8, 1)]
void smooth(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)job.size.x || id.y >= (uint)job.size.y) return;
    const int2 px = int2(id.xy);
    const uint frame = job.step.x & 1, from = (job.step.w >> 2) & 1, into = (job.step.w >> 3) & 1;
    const float4 c = smoothed[from][px];
    const float4 s = surface[frame][px];
    if (s.w <= 0 || c.a < 0) {   // (no such light here: `mirror` holds none either)
        if (!(job.step.w & 32)) smoothed[into][px] = c;
        return;
    }
    const int2 last = int2(job.size.xy) - 1;
    // The surface's slope in 1 / view distance (even across a flat surface on screen): the gentler side each way, so an
    // edge beside the pixel does not count.
    const float l = surface[frame][max(px - int2(1, 0), 0)].w, r = surface[frame][min(px + int2(1, 0), last)].w;
    const float u = surface[frame][max(px - int2(0, 1), 0)].w, d = surface[frame][min(px + int2(0, 1), last)].w;
    const float2 slope = float2(abs(r - s.w) < abs(s.w - l) ? r - s.w : s.w - l, abs(d - s.w) < abs(s.w - u) ? d - s.w : s.w - u);
    // The grain against which light differences count: its own, eased by its eight neighbours'.
    float g = 0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            const float k = (x == 0 ? 0.5 : 0.25) * (y == 0 ? 0.5 : 0.25);
            g += k * max(smoothed[from][clamp(px + int2(x, y), 0, last)].a, 0);
        }
    const float against = 4 * sqrt(max(g, 1e-10)) + 1e-4;
    const float cb = bright(c.rgb);
    const float kernel[3] = {3.0 / 8, 1.0 / 4, 1.0 / 16};
    float3 sum = 0;
    float sum_grain = 0, total = 0;
    const int spacing = (int)job.step.z;
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x) {
            const int2 q = px + int2(x, y) * spacing;
            if (any(q < 0) || any(q > last)) continue;
            const float4 sq = surface[frame][q];
            const float4 cq = smoothed[from][q];
            if (sq.w <= 0 || cq.a < 0) continue;
            const float2 apart = float2(x, y) * spacing;
            const float wn = pow(saturate(dot(sq.xyz, s.xyz)), 64);
            const float wz = exp(-abs(sq.w - s.w) / (abs(dot(slope, apart)) + 0.01 * s.w));
            const float wl = exp(-abs(bright(cq.rgb) - cb) / against);
            const float w = kernel[abs(x)] * kernel[abs(y)] * wn * wz * wl;
            sum += w * cq.rgb;
            sum_grain += w * w * cq.a;
            total += w;
        }
    const float4 result = total > 1e-6 ? float4(sum / total, sum_grain / (total * total)) : c;
    if (job.step.w & 32) mirror[px] = float4(result.rgb, mirror[px].a);
    else smoothed[into][px] = result;
}

[numthreads(8, 8, 1)]
void finish(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)job.size.x || id.y >= (uint)job.size.y) return;
    const uint2 px = id.xy;
    if (!ours(px)) { picture[px] = float4(max(traced[px].rgb, 0), 1); return; }   // (an 8-bit store clamps at white)
    const float4 m = mirror[px];
    float3 c = smoothed[(job.step.w >> 2) & 1][px].rgb;
    c = (job.step.w & 16) ? c * matte(px) + m.a * m.rgb : c * reflects(px);   // (as one light: AMD's Ray Regeneration's result)
    if (job.step.w & 2) c = effects(c, view_colour, view_before, px);
    picture[px] = float4(max(c, 0), 1);
}

[numthreads(8, 8, 1)]
void add(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)job.size.x || id.y >= (uint)job.size.y) return;
    const uint2 px = id.xy;
    const float4 m = mirror[px];
    if (m.a > 0) picture[px] = float4(max(picture[px].rgb + m.a * m.rgb, 0), picture[px].a);
}
// AMD's pictures from ours: the light without the pixel's colour and a typical bounce's reach (history[0]: rgb, a), the
// octahedral normal with its roughness (history[1]), the colour it is divided by (smoothed[1]: AMD's diffuse albedo, not
// encoded), the view distance (regen_depth; a pixel not ours far beyond AMD's bounds, so it passes through).
float2 octahedral(float3 n) {
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    float2 k = sign(n.xy);
    k = float2(k.x == 0 ? 1 : k.x, k.y == 0 ? 1 : k.y);
    if (n.z < 0) n.xy = (1 - abs(n.yx)) * k;
    return n.xy * 0.5 + 0.5;
}
[numthreads(8, 8, 1)]
void prepare(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)job.size.x || id.y >= (uint)job.size.y) return;
    const uint2 px = id.xy;
    if (!ours(px)) {
        history[0][px] = float4(under[px].rgb, 0);
        history[1][px] = float4(0.5, 0.5, 1, 0);
        smoothed[1][px] = float4(1, 1, 1, 1);
        regen_depth[px] = 1e7;
        return;
    }
    float3 light = under[px].rgb / reflects(px);
    const float b = bright(light);
    if (b > 16) light *= 16 / b;
    history[0][px] = float4(light, 2.0);   // (a bounce's typical reach in the world's units: unknown per pixel)
    history[1][px] = float4(octahedral(normalize(normal[px].xyz)), normal[px].a, 0);
    smoothed[1][px] = float4(reflects(px), 1);
    regen_depth[px] = 1 / inverse_w(depth[px]);
}
