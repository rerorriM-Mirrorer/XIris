#include "look_passes.hpp"
#include "pipeline.hpp"
#include "xi.hpp"
#include <algorithm>
#include <cstring>
#include <d3dcompiler.h>

namespace xi12::native {
namespace {
using Microsoft::WRL::ComPtr;
constexpr UINT kConstants = 32;   // the passes' root constants (cbuffer C)
// One full-screen triangle; constants: source size, target size, mode (0 bilinear, 1 sharp, 2 sharp from ps_across's
// rows), names present, and a
// colour the result is multiplied by (VR's eyes: the game's screen tint, fades; 1 everywhere else).
constexpr char shader[] = R"(
cbuffer C : register(b0) { float2 src_size; float2 dst_size; float sharp; float names; float sharpen; float layers; float3 tint;
                           float names_moved;
                           float outline; float outline_width; float2 depth_size;      // Cel Shading's outlines (0: none)
                           float outline_detail; float kinds_on; float outline_fade; float cel;   // cel: its flat tones
                           float3 depth_map; float cel_bands;   // the projection's _43, _34, _33 (0: unknown)
                           // Along the motion picture (each pixel's place last frame minus now): the steady pass finds the
                           // lines' history at its pixel plus motion_step x the motion (1: a real frame, back to the last;
                           // a made frame's -share: on to the real frame); the move pass moves the depth by motion_step (the
                           // share) x the motion. history_blend: the steady pass's weight of this frame's lines (0: no history).
                           float motion_step; float history_blend;
                           float pq;   // NVIDIA's made frames with an HDR world: their white over 10000 nits (0: none)
                           float frosted;   // the window pass: an Invisible body's layer (body_layer) is bound
                           // Other programs' outlines (0 copies: none): the copies' distance (window pixels) and number,
                           // and the camera shift the rings' mask was drawn with (its pixels, y down).
                           float ring_pixels; float ring_samples; float2 ring_jitter; };
// Frame generation's names (names_moved of them): each name's window rectangle in the names layer and where a made frame
// moves it (xy).
cbuffer Moved : register(b1) { float4 name_rect[64]; float4 name_shift[64]; };
Texture2D<float4> src : register(t0);
Texture2D<float4> layer : register(t1);
Texture2D<float4> on_black : register(t2);   // frame generation's interface: the window image black under it ...
Texture2D<float4> on_white : register(t3);   // ... and white (times the copy's tint)
Texture2D<float> kinds : register(t5);   // the motion pass's kind of each pixel over 255 (1: a character), where kinds_on
Texture2D<float2> motion_picture : register(t6);   // the steady and move passes: each pixel's place last frame minus now
Texture2D<float> world_depth : register(t4);   // Cel Shading: the world's depth (the world picture's size before DLSS)
Texture2D<float> ink_picture : register(t7);   // the window pass: the lines (0 none, 1 black); the steady pass: this frame's
Texture2D<float> ink_before : register(t8);    // the steady pass: the steadied lines of the last real frame
Texture2D<float4> body_layer : register(t9);   // the window pass: an Invisible body, premultiplied (frosted)
Texture2D<float4> rows : register(t10);        // the window pass, sharp 2: the world's rows weighed across (ps_across)
Texture2D<float4> ring_mask : register(t11);   // the window pass: other programs' outlined bodies (look_motion.hlsl ps_rings)
Texture2D<float2> ring_depth : register(t12);  // and their depth and body number (both the window's size; 0: none)
SamplerState lin : register(s0);
)" XI12_HLSL_WHOLE_PICTURE R"(// Catmull-Rom (B = 0, C = 0.5): sharp, interpolating, the usual "sharp" resize kernel.
float cr(float x) { x = abs(x); return x < 1 ? (1.5 * x - 2.5) * x * x + 1 : x < 2 ? ((-0.5 * x + 2.5) * x - 4) * x + 2 : 0; }
// The source as the result is: NVIDIA's made frames with an HDR world come in HDR10's form (look_protocol.hpp,
// between_pq; the helper's look_pq.hlsl), turned back to the result's gamma-encoded light.
static bool one_to_one = false;
float4 from_pq(float4 c) {
    if (one_to_one || pq <= 0) return c;
    const float3 p = pow(saturate(c.rgb), 1 / 78.84375);
    const float3 l = pow(max(p - 0.8359375, 0) / (18.8515625 - 18.6875 * p), 1 / 0.1593017578125);
    return float4(pow(l / pq, 1 / 2.2), c.a);
}
float4 src_at(int2 p) { return from_pq(src.Load(int3(p, 0))); }
float4 src_near(float2 uv) { return from_pq(src.SampleLevel(lin, uv, 0)); }
float4 resized(float2 pos) {
    if (one_to_one || all(src_size == dst_size)) return src_at(int2(pos));                 // 1:1: an exact copy
    const float2 uv = pos / dst_size;
    if (sharp == 0) return src_near(uv);                                     // the game's own copy is bilinear
    // Widen the kernel by the ratio when shrinking, so every source pixel is weighed (no aliasing).
    const float2 ratio = max(src_size / dst_size, 1);
    const float2 p = uv * src_size - 0.5, base = floor(p);
    const int2 reach = int2(ceil(2 * ratio));
    float4 sum = 0; float weight = 0;
    if (sharp == 2) {   // the rows already weighed across (ps_across): down only. The kernel is the product of the two.
        [loop] for (int y = 1 - reach.y; y <= reach.y; ++y) {
            const float t = base.y + y, w = cr((t - p.y) / ratio.y);
            sum += w * rows.Load(int3(int(pos.x), clamp(t, 0, src_size.y - 1), 0));
            weight += w;
        }
        return max(sum / weight, 0);
    }
    [loop] for (int y = 1 - reach.y; y <= reach.y; ++y)
    [loop] for (int x = 1 - reach.x; x <= reach.x; ++x) {
        const float2 t = base + float2(x, y), d = (t - p) / ratio;
        const float w = cr(d.x) * cr(d.y);
        sum += w * src_at(int2(clamp(t, 0, src_size - 1)));
        weight += w;
    }
    return max(sum / weight, 0);   // (the caller clamps: an HDR world keeps what is above white)
}
// The sharp shrink's first half (window(), a world picture larger than the window): each row of the world weighed across
// at the window's width, into a float picture the world's height (above white and the kernel's dips below black kept).
float4 ps_across(float4 pos : SV_Position) : SV_Target {
    const float ratio = max(src_size.x / dst_size.x, 1), p = pos.x / dst_size.x * src_size.x - 0.5, base = floor(p);
    const int reach = int(ceil(2 * ratio));
    float4 sum = 0; float weight = 0;
    [loop] for (int x = 1 - reach; x <= reach; ++x) {
        const float t = base + x, w = cr((t - p) / ratio);
        sum += w * src_at(int2(clamp(t, 0, src_size.x - 1), int(pos.y)));
        weight += w;
    }
    return sum / weight;
}
// Contrast-adaptive sharpening (after AMD's FidelityFX CAS, MIT): the pixel pushed away from its four neighbours by a
// share that shrinks where the neighbourhood is already near black or white, so edges sharpen without clipping halos.
float3 sharpened(int2 p, float3 e) {
    const int2 hi = int2(src_size) - 1;
    const float3 b = saturate(src_at(clamp(p + int2(0, -1), 0, hi)).rgb), d = saturate(src_at(clamp(p + int2(-1, 0), 0, hi)).rgb);
    const float3 f = saturate(src_at(clamp(p + int2(1, 0), 0, hi)).rgb), h = saturate(src_at(clamp(p + int2(0, 1), 0, hi)).rgb);
    const float3 lo = min(e, min(min(b, d), min(f, h))), top = max(e, max(max(b, d), max(f, h)));
    const float3 w = sqrt(saturate(min(lo, 1 - top) / max(top, 1e-5))) * (-1 / lerp(8.0, 5.0, sharpen));
    return saturate((e + (b + d + f + h) * w) / (1 + 4 * w));
}
// The name a names-layer pixel belongs to: of the names' rectangles that hold it, the one whose centre is nearest (a name
// is laid out around its centre); -1: none.
int owner(float2 q, uint count) {
    int best = -1;
    float nearest = 1e30;
    [loop] for (uint k = 0; k < count; ++k) {
        const float4 r = name_rect[k];
        if (all(q >= r.xy && q < r.zw)) {
            const float2 d = q - 0.5 * (r.xy + r.zw);
            if (dot(d, d) < nearest) { nearest = dot(d, d); best = int(k); }
        }
    }
    return best;
}
)" R"(   // (two literals, one shader: each under the compiler's limit for one)
// Cel Shading's outlines. The depth buffer's value is linear across the screen on any flat surface, so its second difference
// (a + b - 2c over a pixel and the two either side of it) is zero on floors and walls however steeply they are seen. It is
// measured against 1 - depth (in proportion to 1 / distance), so a break counts by its share of the distance: the same
// line near and far. A made frame of frame generation reads its own depth and kinds (the move pass, below).
// At the window's size (DLAA, Native AA) the depth is read in whole pixels: an edge then moves less from frame to frame
// with the camera shift. Smaller (upscaling), between its pixels: whole pixels would step unevenly across a flat wall,
// which the fold test sees as a fine grid of folds; a flat surface's depth is linear, so reading between keeps it exact.
float depth_at(float2 pos) {
    const float2 p = pos / dst_size * depth_size;
    return all(depth_size == dst_size) ? world_depth.Load(int3(clamp(int2(p), 0, int2(depth_size) - 1), 0))
                                       : world_depth.SampleLevel(lin, p / depth_size, 0);
}
float view_distance(float d) {
    const float q = d * depth_map.y - depth_map.z;
    return depth_map.x != 0 && q != 0 ? abs(depth_map.x / q) : 0;   // (0: the camera is not known this frame)
}
// Cel Shading's flat tones: this pixel's colour brought to one of a few tones. The brightness is first smoothed over the surface
// the pixel lies on (neighbours at another depth, or much lighter or darker, count for little: the next object and a
// texture's hard edges stay out of it), so the tone follows the light and shade and not the texture's grain; that is
// stepped into `cel_bands` tones with a narrow blend between two, and the colour scaled by tone over brightness, which
// keeps its hue and its texture. Below the darkest tone and above the brightest nothing changes (nights stay dark,
// lights stay bright), and the sky keeps its gradients.
float brightness(float3 c) { return dot(saturate(c), float3(0.299, 0.587, 0.114)); }
float toned(float2 pos, float3 colour) {   // the factor the colour is multiplied by
    const float c = depth_at(pos);
    if (c >= 1) return 1;
    const float here = brightness(colour), nearness = max(1 - c, 1e-7), reach = 5.0 * dst_size.y / 1080.0;
    static const float2 ring[8] = { float2(1, 0), float2(0.7071, 0.7071), float2(0, 1), float2(-0.7071, 0.7071),
                                    float2(-1, 0), float2(-0.7071, -0.7071), float2(0, -1), float2(0.7071, -0.7071) };
    float sum = here, weight = 1;
    for (int k = 0; k < 16; ++k) {
        const float2 p = clamp(pos + ring[k & 7] * (k < 8 ? reach : 0.5 * reach), 0.5, dst_size - 0.5);
        const float l = brightness(src_near(p / dst_size).rgb);
        const float same = saturate(1 - 8 * abs(depth_at(p) - c) / nearness), apart = (l - here) / 0.1;
        const float w = same / (1 + apart * apart);
        sum += l * w; weight += w;
    }
    const float smooth = sum / weight, bands = max(2.0, round(cel_bands)), t = smooth * bands;
    float tone = smooth;
    if (t > 0.5 && t < bands - 0.5) {
        const float u = t - 0.5, f = floor(u);
        tone = (f + 0.5 + smoothstep(0.42, 0.58, u - f)) / bands;
    }
    return lerp(1.0, clamp(tone / max(smooth, 1e-3), 0.25, 4.0), cel);
}
// One direction: x, a break in depth with this pixel on its far side (the line lies on the background, around the nearer
// shape); y, a fold in one surface (a ledge, a plate's edge, a crest in the ground).
float2 outline_pair(float c, float a, float b) {
    const float nearest = max(1 - min(c, min(a, b)), 1e-7);
    const float second = abs(a + b - 2 * c), bend = second / nearest;
    const float da = (c - a) / nearest, db = (c - b) / nearest;   // above 0: that side is nearer than this pixel
    float broken = smoothstep(0.06, 0.18, min(bend, max(da, db) * 2));
    // A gap with nearer things on both sides (the sky between two leaves) is no outline: foliage would be all lines.
    broken *= 1 - smoothstep(0.06, 0.18, min(da, db));
    // A fold: the slope changes by a large share of itself, and it is not a break (those have their line already).
    const float turn = second / (abs(a - c) + abs(b - c) + nearest * 4e-4);
    const float fold = max(c, max(a, b)) < 1 ? smoothstep(0.5, 0.8, turn) * (1 - smoothstep(0.02, 0.06, bend)) : 0;
    return float2(broken, fold);
}
// The same break seen from its near side: this pixel on the nearer shape, at its very edge. The line reaches this far into
// the shape, over the edge's own blended pixels (the smoothed edge and the sharpening's light fringe lie on the shape's
// side of the depth's edge, and showed as a gap between a shape and its line on a light ground). A shape only a few
// pixels wide, with farther things on both sides, is left as it is: a blade or a leaf would be all line.
float outline_inner(float c, float a, float b) {
    const float nearest = max(1 - min(c, min(a, b)), 1e-7);
    const float bend = abs(a + b - 2 * c) / nearest, da = (a - c) / nearest, db = (b - c) / nearest;   // above 0: farther
    return smoothstep(0.06, 0.18, min(bend, max(da, db) * 2)) * (1 - smoothstep(0.06, 0.18, min(da, db)));
}
// The motion pass's kind at a window position (MotionKind: 1 a character, 3 a plant swaying in the wind), where kinds_on.
float kind_at(float2 pos) { return kinds.Load(int3(clamp(int2(pos / dst_size * depth_size), 0, int2(depth_size) - 1), 0)) * 255; }
// The lines' darkness at a window position (0: none, 1: black).
float outline_ink(float2 pos) {
    // The strength is the line's weight: at 1 a bold black line of the full width, lower a finer and lighter one (never
    // a wide grey band, which reads as a blur on a pale ground).
    const float reach = max(1.0, outline_width * (dst_size.y / 1080.0) * (0.4 + 0.6 * outline));
    // The fold lines keep one fine width whatever the outline's: over a longer reach the facets of a rounded model (a
    // face, a chest) add up to a fold and are lined.
    const float fine = max(1.0, 0.7 * dst_size.y / 1080.0);
    const float c = depth_at(pos);
    static const float2 dirs[4] = { float2(1, 0), float2(0, 1), float2(0.7071, 0.7071), float2(0.7071, -0.7071) };
    float broken = 0, fold = 0, nearest = c;
    // A plant's leaves and blades are lined against the ground and the sky, not against each other: every gap in a tree's
    // crown is a break in depth, and lined it fills the tree with black. No fold lines on them either.
    const bool plant = kinds_on > 0 && abs(kind_at(pos) - 3) < 0.5;
    for (int i = 0; i < 4; ++i) {
        const float2 s = dirs[i];
        // The line's weight follows the gap it marks, as a drawing's does: looked for at the full reach first, then drawn
        // at a share of it by how far behind the nearer shape this pixel lies (the gap: 1 - near distance / far distance).
        // A figure against a far hillside or the sky keeps the full width; a fold of the ground against the ground just
        // behind it, or a foot against the floor it stands on, gets a fine line. Far lines narrow as well as lighten.
        const float a = depth_at(pos + s * reach), b = depth_at(pos - s * reach);
        const float near_side = min(c, min(a, b));
        nearest = min(nearest, near_side);
        float weight = lerp(0.35, 1.0, smoothstep(0.3, 0.9, (c - near_side) / max(1 - near_side, 1e-7)));
        // A character's outline keeps the full width whatever lies behind it: seen from above, a figure has only the
        // ground a little behind it all round, and by the gap alone its line would be finer than a rock's.
        bool over_plant = false;   // (this pixel a plant, the nearer shape another)
        if (kinds_on > 0 && near_side < c) {
            const float kind = kind_at(a < b ? pos + s * reach : pos - s * reach);
            if (abs(kind - 1) < 0.5) weight = 1;
            over_plant = plant && abs(kind - 3) < 0.5;
        }
        const float away = view_distance(near_side);
        if (outline_fade < 200 && away > max(outline_fade, 1)) weight *= max(0.35, max(outline_fade, 1) / away);
        const float r = max(1.0, reach * weight);
        // Two reaches a pixel apart: the line's outer edge fades over that pixel.
        const float a1 = depth_at(pos + s * r), b1 = depth_at(pos - s * r);
        const float a2 = depth_at(pos + s * (r + 1)), b2 = depth_at(pos - s * (r + 1));
        if (!over_plant) broken = max(broken, 0.5 * (outline_pair(c, a1, b1).x + outline_pair(c, a2, b2).x));
        const float fa = depth_at(pos + s * fine), fb = depth_at(pos - s * fine);
        if (outline_detail > 0 && !plant) fold = max(fold, outline_pair(c, fa, fb).y);
        if (!plant || abs(kind_at(fa > fb ? pos + s * fine : pos - s * fine) - 3) >= 0.5) broken = max(broken, outline_inner(c, fa, fb));
    }
    float ink = max(broken, fold * outline_detail) * (1 - (1 - outline) * (1 - outline));
    // Far lines thin out, as a drawing leaves the leaves of a distant tree unlined. The slider's top (200) never thins
    // them; its bottom thins them from a unit away.
    const float distance = view_distance(nearest);
    if (outline_fade < 200 && distance > max(outline_fade, 1)) ink *= max(outline_fade, 1) / distance;
    return ink;
}
// The lines in two passes before the window pass, which darkens by the result (ink_picture). The ink pass draws this
// frame's. The steady pass blends them with the last real frame's steadied lines, found where this pixel was along the
// motion: the depth carries DLSS's sub-pixel camera shift, so an edge's pixels blink from frame to frame, and the blend
// holds them at their average. The history is held within this frame's lines around the pixel (3 x 3), so where a line
// has gone (a character walked on) none trails behind.
float ps_ink(float4 pos : SV_Position) : SV_Target { return outline_ink(pos.xy); }
// The history at a window position, with Catmull-Rom: a line moved by part of a pixel keeps its darkness (bilinear would
// blur it a little more every frame).
float ink_before_at(float2 at) {
    const float2 p = at - 0.5, b = floor(p);
    float sum = 0, weight = 0;
    [unroll] for (int y = -1; y <= 2; ++y)
        [unroll] for (int x = -1; x <= 2; ++x) {
            const float2 t = b + float2(x, y);
            const float w = cr(t.x - p.x) * cr(t.y - p.y);
            sum += w * ink_before.Load(int3(clamp(t, 0, dst_size - 1), 0));
            weight += w;
        }
    return sum / weight;
}
float ps_steady(float4 pos : SV_Position) : SV_Target {
    const int2 p = int2(pos.xy), hi = int2(dst_size) - 1;
    const float ink = ink_picture.Load(int3(p, 0));
    if (history_blend <= 0) return ink;
    float lo = ink, top = ink;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x) {
            const float v = ink_picture.Load(int3(clamp(p + int2(x, y), 0, hi), 0));
            lo = min(lo, v); top = max(top, v);
        }
    // The motion of the nearest surface within the lines' reach: an outline's outer half lies on the background beside a
    // shape and moves with the shape, not with the background under it (TAA takes the nearest motion around a pixel so).
    static const float2 ways[8] = { float2(1, 0), float2(-1, 0), float2(0, 1), float2(0, -1),
                                    float2(0.7071, 0.7071), float2(-0.7071, -0.7071), float2(0.7071, -0.7071), float2(-0.7071, 0.7071) };
    const float reach = max(1.0, outline_width * (dst_size.y / 1080.0) * (0.4 + 0.6 * outline)) + 1;
    float2 nearest_at = pos.xy;
    float nearest = depth_at(pos.xy);
    [unroll] for (int k = 0; k < 16; ++k) {
        const float2 q = clamp(pos.xy + ways[k & 7] * (k < 8 ? reach : 1), 0.5, dst_size - 0.5);
        const float d = depth_at(q);
        if (d < nearest) { nearest = d; nearest_at = q; }
    }
    const int2 at = clamp(int2(nearest_at / dst_size * depth_size), 0, int2(depth_size) - 1);
    const float2 step = motion_step * motion_picture.Load(int3(at, 0)) * dst_size / depth_size, from = pos.xy + step;
    if (any(from < 0) || any(from > dst_size)) return ink;   // (outside last frame's picture: no history)
    // The blink shows when the picture is (nearly) still; moving, this frame's lines count for more, up to all of it at 8
    // pixels a frame, where a history read along the motion is least sure.
    const float blend = lerp(history_blend, 1, saturate(length(step) / 8));
    return lerp(clamp(ink_before_at(from), lo, top), ink, blend);
}
)" R"(   // (another literal: the compiler's limit for one)
// Other programs' outlines (actor_outlines.hpp), as their own drawing makes them on the game's renderer: the outlined body
// copied ring_pixels away in ring_samples directions, kept off the body itself and off anything nearer than the body (a
// wall in front, or another outlined body: a ring crosses an outlined body behind it, as theirs does); premultiplied. The mask is the window's; the world depth the world picture's (depth_size), drawn with
// the camera shift. (The slack: a body's depth bias, up to 31 steps of a 24-bit depth.)
float4 ring_at(float2 pos) {
    const int2 last = int2(dst_size) - 1;
    const float body = ring_depth.Load(int3(pos, 0)).y;
    const float d = world_depth.Load(int3(clamp(int2(pos * depth_size / dst_size + ring_jitter), 0, int2(depth_size) - 1), 0));
    float4 best = 0;
    const uint n = uint(ring_samples);
    [loop] for (uint i = 0; i < n; ++i) {
        const float a = 6.2831853 * i / n;
        const int2 from = int2(floor(pos - ring_pixels * float2(cos(a), sin(a))));
        if (any(from < 0) || any(from > last)) continue;
        const float4 m = ring_mask.Load(int3(from, 0));
        const float2 z = ring_depth.Load(int3(from, 0));
        if (m.a > best.a && z.y != body && d >= z.x - 4e-6) best = m;
    }
    return best;
}
// world: an HDR world's light (the helper's float result, above white kept), taken through the same multiplies as the
// picture up to the game's interface (none in it: the screen pass shows it where the finished frame is that light as the
// game copied it, a made frame's as its real frame's); the picture itself is the same as without it.
float4 window_colour(float4 pos, out float3 world) {
    float4 c = resized(pos.xy);
    float3 above = max(c.rgb - 1, 0);
    c = saturate(c);
    if (sharpen > 0 && all(src_size == dst_size)) c.rgb = sharpened(int2(pos.xy), c.rgb);   // (1:1: DLSS's output)
    if (!one_to_one && cel > 0) { const float f = toned(pos.xy, c.rgb); c.rgb = saturate(c.rgb * f); above *= f; }
    if (!one_to_one && outline > 0) { const float f = 1 - ink_picture.Load(int3(pos.xy, 0)); c.rgb *= f; above *= f; }
    if (!one_to_one && frosted != 0) {   // an Invisible body over the picture, what shows through it frosted (issue 98)
        const float4 b = body_layer.Load(int3(pos.xy, 0));
        if (b.a > 0) {
            // Twelve taps on two rings, about 6 pixels across at 1080 lines: a hard shadow's edge behind the body goes soft.
            // The world picture holds no body, so only what is behind it is blurred. The body's own alpha is about 0.38;
            // its outline's thinner pixels take less of the blur. (An HDR world's light above white is blurred alike.)
            const float2 uv = pos.xy / dst_size, step = 3 * dst_size.y / 1080 / dst_size;
            float3 sum = c.rgb, sum_above = above;
            [unroll] for (int k = 0; k < 12; ++k) {
                const float a = k * 0.5236 + (k & 1) * 0.2618, r = k < 6 ? 1.0 : 2.0;
                const float3 t = src.SampleLevel(lin, uv + r * step * float2(cos(a), sin(a)), 0).rgb;
                sum += saturate(t); sum_above += max(t - 1, 0);
            }
            const float blur = saturate(b.a * 4);
            c.rgb = lerp(c.rgb, sum / 13, blur);
            above = lerp(above, sum_above / 13, blur) * (1 - b.a);
            c = float4(c.rgb * (1 - b.a) + b.rgb, c.a * (1 - b.a) + b.a);
        }
    }
    if (!one_to_one && ring_samples > 0) {   // other programs' outlines, under the names
        const float4 r = ring_at(pos.xy);
        c = float4(c.rgb * (1 - r.a) + r.rgb, c.a);
        above *= 1 - r.a;
    }
    if (names != 0) {   // premultiplied names layer over the world, before the game's colour multiply (fades)
        float4 n = 0;
        if (names_moved > 0) {
            // A made frame: each name's pixels from where they were, moved by that name's own step. Names overlap where their
            // characters stand close: a pixel moves only with the name it belongs to (owner), so one name never takes
            // another's step. Pixels of the names pass that belong to no name stay where they are.
            const uint count = uint(names_moved);
            bool found = false;
            [loop] for (uint j = 0; j < count && !found; ++j) {
                const float2 from = pos.xy - name_shift[j].xy;
                const float4 r = name_rect[j];
                if (all(from >= r.xy && from < r.zw && from >= 0 && from < dst_size) && owner(from, count) == int(j)) {
                    const float4 v = layer.Load(int3(from, 0));
                    if (v.a > 0) { n = v; found = true; }
                }
            }
            if (!found && owner(pos.xy, count) < 0) n = layer.Load(int3(pos.xy, 0));
        } else n = layer.Load(int3(pos.xy, 0));
        c = float4(c.rgb * (1 - n.a) + n.rgb, c.a * (1 - n.a) + n.a);
        above *= 1 - n.a;
    }
    c.rgb = saturate(c.rgb * tint);
    world = c.rgb + above * tint;
    if (layers != 0) {   // the game's interface over this picture as it went over the real frame's (every blend linear in it)
        const int3 p = int3(pos.xy, 0);
        const float3 b = on_black.Load(p).rgb, w = on_white.Load(p).rgb;
        c.rgb = saturate(b + (w - b) * c.rgb);
    }
    return c;
}
float4 ps_window(float4 pos : SV_Position) : SV_Target { float3 world; return window_colour(pos, world); }
// Ordinary 1:1 SDR frames need neither the resize kernel nor HDR conversion or the extra effect layers.
float4 ps_same(float4 pos : SV_Position) : SV_Target {
    one_to_one = true;
    float3 world;
    return window_colour(pos, world);
}
// With an HDR world: the picture, and the world's own light beside it.
struct Both { float4 picture : SV_Target0; float4 world : SV_Target1; };
Both ps_window_hdr(float4 pos : SV_Position) {
    Both o;
    float3 world;
    o.picture = window_colour(pos, world);
    o.world = float4(world, 1);
    return o;
}
// DLSS's effects mask: where the finished world picture (src) differs from the picture before the game's first effect
// (layer), by its largest channel less a step of 8 bits, times the gain (`sharp`). None where nothing wrote the depth
// (world_depth, where depth_size says there is one): that is the sky, which the game draws after its first effect, so
// all of it counted as an effect, and FSR, which holds its history back under the mask, flickered at every edge
// against the sky (far trees' leaves, a tower's outline).
float ps_mask(float4 pos : SV_Position) : SV_Target {
    const int2 p = int2(pos.xy);
    if (depth_size.x > 0 && world_depth.Load(int3(min(int2(floor(pos.xy * depth_size / dst_size)), int2(depth_size) - 1), 0)) >= 1) return 0;
    const float3 d = abs(src.Load(int3(p, 0)).rgb - layer.Load(int3(p, 0)).rgb);
    return saturate((max(d.r, max(d.g, d.b)) - 0.01) * sharp);
}
// Frame generation's interface: the finished frame (src) wherever it differs from the window image the game copied under
// its interface (layer) by more than a step (`sharp`); elsewhere nothing is written and the made frame under it stays.
float4 ps_interface(float4 pos : SV_Position) : SV_Target {
    const int2 p = int2(pos.xy);
    const float4 f = src.Load(int3(p, 0));
    const float3 d = abs(f.rgb - layer.Load(int3(p, 0)).rgb);
    if (max(d.r, max(d.g, d.b)) <= sharp) discard;
    return f;
}
float ps_depth(float4 pos : SV_Position) : SV_Depth {
    const int2 t = min(int2(floor(pos.xy * src_size / dst_size)), int2(src_size) - 1);
    return src.Load(int3(t, 0)).r;
}
)" R"(
// Frame generation's made frames: Cel Shading's depth and kinds moved forward, so a made frame's lines lie on its own
// shapes. Each pixel of the real frame's depth goes to its place in the made frame (plus the share of its own motion), and
// where two land on one place the nearer stays (an atomic minimum of the depth's float bits << 2 | kind: below 1 they fit
// in 30 bits and order as the depths do). Then each place left empty is filled: a gap the made frame uncovers (the
// background beside a moving shape, the screen's edge) or a crack between two pixels of one stretched surface. A flat
// surface must stay exactly flat through both, or the lines' fold test reads its kinks as folds (whole pixels alone drew a
// net of curved lines over walls and floors while the camera turned). A very strong stretch (the camera pressed against a
// wall as it turns) still leaves some.
RWTexture2D<uint> shapes : register(u0);
RWTexture2D<float> moved_depth : register(u1);
RWTexture2D<float> moved_kind : register(u2);
static const uint kEmpty = 0xffffffff;
float depth_of(uint v) { return asfloat(v >> 2); }
[numthreads(8, 8, 1)]
void cs_clear(uint3 id : SV_DispatchThreadID) { if (all(id.xy < uint2(depth_size))) shapes[id.xy] = kEmpty; }
// Each pixel lands on the whole pixel its moved centre falls in, its depth carried to that pixel's centre along its
// surface's slope (the smaller of the slopes either side: at an edge, its own surface's).
[numthreads(8, 8, 1)]
void cs_move(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= uint2(depth_size))) return;
    const int2 p = int2(id.xy), hi = int2(depth_size) - 1;
    const float2 to = float2(p) + 0.5 + motion_step * motion_picture.Load(int3(p, 0));
    if (any(to < 0) || any(to >= depth_size)) return;
    const float d = world_depth.Load(int3(p, 0));
    float placed = 1;
    uint kind = 0;   // (the sky: kind 0, so its key never reads as empty)
    if (d < 1) {
        const float l = world_depth.Load(int3(max(p - int2(1, 0), 0), 0)), r = world_depth.Load(int3(min(p + int2(1, 0), hi), 0));
        const float u = world_depth.Load(int3(max(p - int2(0, 1), 0), 0)), b = world_depth.Load(int3(min(p + int2(0, 1), hi), 0));
        const float2 slope = float2(abs(d - l) < abs(r - d) ? d - l : r - d, abs(d - u) < abs(b - d) ? d - u : b - d);
        placed = clamp(d + dot(slope, floor(to) + 0.5 - to), 0, 0.99999994);
        kind = kinds_on > 0 ? min(uint(kinds.Load(int3(p, 0)) * 255 + 0.5), 3) : 0;
    }
    InterlockedMin(shapes[uint2(to)], (asuint(placed) << 2) | kind);
}
// An empty place: the nearest filled one each of 8 ways (1, 2, 4 ... 32 pixels out). The farthest of those is the
// background. Each one on its surface (within a tenth of its distance) is carried on to this place along its way by the
// slope to the pixel beyond it, and those are averaged, the nearer weighing more: on a flat surface every way gives the
// surface's own depth here, a crack or a gap alike.
[numthreads(8, 8, 1)]
void cs_fill(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= uint2(depth_size))) return;
    uint v = shapes[id.xy];
    float d = depth_of(v);
    if (v == kEmpty) {
        static const int2 ways[8] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1), int2(1, 1), int2(-1, -1), int2(1, -1), int2(-1, 1) };
        uint found[8]; float reach[8], carried[8];
        uint far = 0;
        [unroll] for (int i = 0; i < 8; ++i) {
            found[i] = kEmpty; reach[i] = 1;
            int2 q = int2(id.xy);
            [loop] for (int r = 1; r <= 32 && found[i] == kEmpty; r *= 2) {
                q = int2(id.xy) + ways[i] * r;
                if (any(q < 0) || any(q >= int2(depth_size))) break;
                found[i] = shapes[q]; reach[i] = r;
            }
            carried[i] = depth_of(found[i]);
            if (found[i] == kEmpty) continue;
            far = max(far, found[i]);
            const int2 beyond = q + ways[i];
            if (all(beyond >= 0) && all(beyond < int2(depth_size)) && carried[i] < 1) {   // (the sky has no slope)
                const uint w = shapes[beyond];
                const float n = depth_of(w);
                if (w != kEmpty && abs(n - carried[i]) <= 0.1 * (1 - carried[i]))
                    carried[i] = clamp(carried[i] - (n - carried[i]) * reach[i], 0, 0.99999994);
            }
        }
        if (far == 0) {   // (nothing near: the real frame's own)
            d = world_depth.Load(int3(id.xy, 0));
            v = kinds_on > 0 ? min(uint(kinds.Load(int3(id.xy, 0)) * 255 + 0.5), 3) : 0;
        } else {
            const float back = depth_of(far), within = 0.1 * (1 - back);
            float sum = 0, weight = 0;
            [unroll] for (int j = 0; j < 8; ++j)
                if (found[j] != kEmpty && back - depth_of(found[j]) <= within) { sum += carried[j] / reach[j]; weight += 1 / reach[j]; }
            d = sum / weight;
            v = far;
        }
    }
    moved_depth[id.xy] = d;
    moved_kind[id.xy] = (v & 3) / 255.0;
}
)";
}

bool LookPasses::init(Renderer &r) {
    r_ = &r;
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 13, 0, 0, 0};
    D3D12_DESCRIPTOR_RANGE sampler{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[4]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.Num32BitValues = kConstants;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &range};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable = {1, &sampler};
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;   // b1: frame generation's moved names (the window pass)
    params[3].Descriptor = {1, 0};
    params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC desc{4, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob, error, vs, ps_window, ps_same, ps_window_hdr, ps_across, ps_depth, ps_mask, ps_interface, ps_ink, ps_steady, cs_clear,
        cs_move, cs_fill;
    if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) ||
        FAILED(r.dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_)))) {
        log("native: look passes root signature failed");
        return false;
    }
    auto compile = [&](const char *entry, const char *target, ComPtr<ID3DBlob> &out) {   // through the shader cache
        if ((out = r.shaders->compile(std::string(shader, sizeof shader - 1), entry, target, nullptr, D3DCOMPILE_OPTIMIZATION_LEVEL3))) return true;
        log("native: look passes shader %s failed (the compile line before)", entry);
        return false;
    };
    if (!compile("vs_main", "vs_5_0", vs) || !compile("ps_window", "ps_5_0", ps_window) || !compile("ps_depth", "ps_5_0", ps_depth) ||
        !compile("ps_mask", "ps_5_0", ps_mask) || !compile("ps_interface", "ps_5_0", ps_interface))
        return false;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
    p.pRootSignature = root_.Get();
    p.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    p.SampleMask = UINT_MAX;
    p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    p.RasterizerState.DepthClipEnable = TRUE;
    p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    p.SampleDesc.Count = 1;
    p.PS = {ps_window->GetBufferPointer(), ps_window->GetBufferSize()};
    p.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    p.NumRenderTargets = 1;
    p.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;   // W is the game's A8R8G8B8
    if (FAILED(r.dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&window_pso_)))) { log("native: look window pass failed"); return false; }
    if (compile("ps_same", "ps_5_0", ps_same)) {
        p.PS = {ps_same->GetBufferPointer(), ps_same->GetBufferSize()};
        if (FAILED(r.dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&same_pso_)))) log("native: 1:1 window pass unavailable");
    }
    if (compile("ps_window_hdr", "ps_5_0", ps_window_hdr)) {   // with an HDR world: its light beside the picture
        p.PS = {ps_window_hdr->GetBufferPointer(), ps_window_hdr->GetBufferSize()};
        p.BlendState.RenderTarget[1].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        p.NumRenderTargets = 2;
        p.RTVFormats[1] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        if (FAILED(r.dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&window_hdr_pso_)))) log("native: the HDR world's window pass failed; the world at white");
        p.BlendState.RenderTarget[1].RenderTargetWriteMask = 0;
        p.NumRenderTargets = 1;
        p.RTVFormats[1] = DXGI_FORMAT_UNKNOWN;
    }
    if (compile("ps_across", "ps_5_0", ps_across)) {   // the sharp shrink's rows (failing: the shrink in one pass, as before)
        p.PS = {ps_across->GetBufferPointer(), ps_across->GetBufferSize()};
        p.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        if (FAILED(r.dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&across_pso_)))) log("native: the window copy's row pass failed; the shrink in one pass");
        p.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
    }
    p.PS = {ps_interface->GetBufferPointer(), ps_interface->GetBufferSize()};
    if (FAILED(r.dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&interface_pso_)))) log("native: frame generation's interface pass failed; no made frames");
    p.PS = {ps_mask->GetBufferPointer(), ps_mask->GetBufferSize()};
    p.RTVFormats[0] = DXGI_FORMAT_R8_UNORM;
    if (FAILED(r.dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&mask_pso_)))) log("native: the effects mask pass failed; DLSS gets none");
    // Cel Shading's lines (R8 too) and a made frame's moved shapes (compute: constants as b0, t4 to t6, u0 to u2).
    if (compile("ps_ink", "ps_5_0", ps_ink) && compile("ps_steady", "ps_5_0", ps_steady)) {
        p.PS = {ps_ink->GetBufferPointer(), ps_ink->GetBufferSize()};
        if (SUCCEEDED(r.dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&ink_pso_)))) {
            p.PS = {ps_steady->GetBufferPointer(), ps_steady->GetBufferSize()};
            if (FAILED(r.dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&steady_pso_)))) ink_pso_.Reset();
        }
    }
    if (!ink_pso_) log("native: Cel Shading's line passes failed; no outlines");
    D3D12_DESCRIPTOR_RANGE reads{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 4, 0, 0}, writes{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 3, 0, 0, 0};
    D3D12_ROOT_PARAMETER move[3]{params[0], {}, {}};
    move[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    move[1].ParameterType = move[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    move[1].DescriptorTable = {1, &reads};
    move[2].DescriptorTable = {1, &writes};
    const D3D12_ROOT_SIGNATURE_DESC move_desc{3, move, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    blob.Reset(); error.Reset();
    bool moving = SUCCEEDED(D3D12SerializeRootSignature(&move_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) &&
                  SUCCEEDED(r.dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&move_root_))) &&
                  compile("cs_clear", "cs_5_0", cs_clear) && compile("cs_move", "cs_5_0", cs_move) && compile("cs_fill", "cs_5_0", cs_fill);
    D3D12_COMPUTE_PIPELINE_STATE_DESC c{};
    c.pRootSignature = move_root_.Get();
    const auto compute = [&](ID3DBlob *cs, ComPtr<ID3D12PipelineState> &out) {
        c.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
        return SUCCEEDED(r.dev->CreateComputePipelineState(&c, IID_PPV_ARGS(&out)));
    };
    moving = moving && compute(cs_clear.Get(), clear_pso_) && compute(cs_move.Get(), move_pso_) && compute(cs_fill.Get(), fill_pso_);
    if (!moving) { fill_pso_.Reset(); log("native: Cel Shading's move pass failed; made frames' lines from the real frame's shapes"); }
    p.PS = {ps_depth->GetBufferPointer(), ps_depth->GetBufferSize()};
    p.BlendState.RenderTarget[0].RenderTargetWriteMask = 0;
    p.NumRenderTargets = 0;
    p.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
    p.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
    p.DepthStencilState.DepthEnable = TRUE;
    p.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    p.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    if (FAILED(r.dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&depth_pso_)))) { log("native: look depth pass failed"); window_pso_.Reset(); return false; }
    return true;
}

void LookPasses::bind(UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE first, D3D12_CPU_DESCRIPTOR_HANDLE second, const float *constants,
                      const D3D12_CPU_DESCRIPTOR_HANDLE *more, const MovedNames *moved, const D3D12_CPU_DESCRIPTOR_HANDLE *depth,
                      const D3D12_CPU_DESCRIPTOR_HANDLE *kind, const D3D12_CPU_DESCRIPTOR_HANDLE *motion,
                      const D3D12_CPU_DESCRIPTOR_HANDLE *ink, const D3D12_CPU_DESCRIPTOR_HANDLE *before,
                      const D3D12_CPU_DESCRIPTOR_HANDLE *body, const D3D12_CPU_DESCRIPTOR_HANDLE *across,
                      const D3D12_CPU_DESCRIPTOR_HANDLE *rings) {
    // (b1 always set: the moved names, or zeros nothing reads)
    const UploadAlloc names = r_->upload(moved ? sizeof(MovedNames) : 256, 256);
    if (names.cpu) {
        if (moved) std::memcpy(names.cpu, moved, sizeof(MovedNames));
        else std::memset(names.cpu, 0, 256);
    }
    auto *l = r_->list;
    l->SetGraphicsRootSignature(root_.Get());
    l->SetGraphicsRoot32BitConstants(0, kConstants, constants, 0);
    l->SetGraphicsRootConstantBufferView(3, names.gpu);
    const D3D12_CPU_DESCRIPTOR_HANDLE table[13]{first, second, more ? more[0] : r_->null_srv_2d, more ? more[1] : r_->null_srv_2d,
                                               depth ? *depth : r_->null_srv_2d, kind ? *kind : r_->null_srv_2d,
                                               motion ? *motion : r_->null_srv_2d, ink ? *ink : r_->null_srv_2d,
                                               before ? *before : r_->null_srv_2d, body ? *body : r_->null_srv_2d,
                                               across ? *across : r_->null_srv_2d, rings ? rings[0] : r_->null_srv_2d,
                                               rings ? rings[1] : r_->null_srv_2d};
    l->SetGraphicsRootDescriptorTable(1, r_->gpu_srv_table(table, 13));
    D3D12_SAMPLER_DESC sd{};
    sd.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sd.MaxLOD = D3D12_FLOAT32_MAX;
    l->SetGraphicsRootDescriptorTable(2, r_->gpu_sampler_table(&sd, 1));
    const D3D12_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    const D3D12_RECT scissor{0, 0, LONG(width), LONG(height)};
    l->RSSetViewports(1, &viewport);
    l->RSSetScissorRects(1, &scissor);
    l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

bool LookPasses::mask(D3D12_CPU_DESCRIPTOR_HANDLE target, UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE after,
                      D3D12_CPU_DESCRIPTOR_HANDLE before, float gain, const D3D12_CPU_DESCRIPTOR_HANDLE *depth, UINT depth_width,
                      UINT depth_height) {
    if (!mask_pso_) return false;
    const float c[kConstants]{float(width), float(height), float(width), float(height), gain, 0, 0, 0, 1, 1, 1, 0, 0, 0,
                              depth ? float(depth_width) : 0.f, depth ? float(depth_height) : 0.f};   // (depth_size)
    r_->list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    bind(width, height, after, before, c, nullptr, nullptr, depth);
    r_->list->SetPipelineState(mask_pso_.Get());
    r_->list->DrawInstanced(3, 1, 0, 0);
    return true;
}

bool LookPasses::lay_interface(D3D12_CPU_DESCRIPTOR_HANDLE target, UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE finished,
                           D3D12_CPU_DESCRIPTOR_HANDLE copied, float step) {
    if (!interface_pso_) return false;
    const float c[kConstants]{float(width), float(height), float(width), float(height), step, 0, 0, 0, 1, 1, 1};
    r_->list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    bind(width, height, finished, copied, c);
    r_->list->SetPipelineState(interface_pso_.Get());
    r_->list->DrawInstanced(3, 1, 0, 0);
    return true;
}

void LookPasses::window(D3D12_CPU_DESCRIPTOR_HANDLE target, UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE world,
                        UINT world_width, UINT world_height, const D3D12_CPU_DESCRIPTOR_HANDLE *names, bool sharp, const float *tint,
                        float sharpen, const D3D12_CPU_DESCRIPTOR_HANDLE *layers, const MovedNames *moved, const Outline *outline,
                        const D3D12_CPU_DESCRIPTOR_HANDLE *body, Picture *hdr, float pq, bool two_pass, const Ring *ring) {
    const bool move = names && moved && moved->count;
    float c[kConstants]{float(world_width), float(world_height), float(width), float(height), sharp ? 1.f : 0.f, names ? 1.f : 0.f,
                      sharpen, layers ? 1.f : 0.f, tint ? tint[0] : 1.f, tint ? tint[1] : 1.f, tint ? tint[2] : 1.f,
                      move ? float((std::min)(moved->count, MovedNames::kMost)) : 0.f,
                      outline ? outline->strength : 0.f, outline ? outline->width : 0.f, outline ? float(outline->depth_width) : 1.f,
                      outline ? float(outline->depth_height) : 1.f,
                      outline ? outline->detail : 0.f, outline && outline->has_kind ? 1.f : 0.f, outline ? outline->fade : 0.f,
                      outline ? outline->cel : 0.f,
                      outline ? outline->depth_map[0] : 0.f, outline ? outline->depth_map[1] : 0.f, outline ? outline->depth_map[2] : 0.f,
                      outline ? outline->cel_bands : 0.f};
    c[27] = body ? 1.f : 0.f;   // (frosted)
    if (ring) {
        c[28] = ring->pixels; c[29] = ring->samples; c[30] = ring->jitter[0]; c[31] = ring->jitter[1];
        c[14] = float(ring->width); c[15] = float(ring->height);   // (depth_size: the same world depth as Cel Shading's)
    }
    // Cel Shading's pictures are dropped when it is off (at 5120 x 2160 with frame generation they come to about 130 MB).
    if (!outline || outline->strength <= 0.f)
        for (Picture *p : {&ink_, &steady_[0], &steady_[1]}) drop(*p);
    if (!outline) for (Picture *p : {&shapes_, &moved_depth_, &moved_kind_}) drop(*p);
    D3D12_CPU_DESCRIPTOR_HANDLE ink{};
    if (outline && outline->strength > 0.f && !lines(*outline, width, height, c, ink)) c[12] = 0;   // (no lines this frame)
    c[26] = pq;
    // The sharp shrink of a world picture larger than the window, where the caller allows it: the rows weighed across
    // first, into a picture the window's width and the world's height, then down here (sharp 2). At 2x, 8 + 16 source
    // reads a pixel instead of 64; the same picture up to the half floats' rounding. The picture is let go once the copy
    // no longer needs it (about 180 MB at 5120 x 2160 and 2x).
    D3D12_CPU_DESCRIPTOR_HANDLE across{};
    if (two_pass) {
        if (sharp && across_pso_ && (world_width > width || world_height > height) &&
            make(across_, width, world_height, DXGI_FORMAT_R16G16B16A16_FLOAT, false)) {
            r_->transition(across_.res.Get(), across_.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
            const D3D12_CPU_DESCRIPTOR_HANDLE rows = r_->rtv_cpu.at(across_.view);
            r_->list->OMSetRenderTargets(1, &rows, FALSE, nullptr);
            bind(width, world_height, world, r_->null_srv_2d, c);
            r_->list->SetPipelineState(across_pso_.Get());
            r_->list->DrawInstanced(3, 1, 0, 0);
            across = read(across_);
            c[4] = 2.f;
        } else drop(across_);
    }
    if (hdr && !(window_hdr_pso_ && make(*hdr, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, false))) hdr = nullptr;
    if (hdr) r_->transition(hdr->res.Get(), hdr->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const D3D12_CPU_DESCRIPTOR_HANDLE targets[2]{target, hdr ? r_->rtv_cpu.at(hdr->view) : target};
    r_->list->OMSetRenderTargets(hdr ? 2 : 1, targets, FALSE, nullptr);
    const D3D12_CPU_DESCRIPTOR_HANDLE rings[2]{ring ? ring->mask : D3D12_CPU_DESCRIPTOR_HANDLE{}, ring ? ring->body : D3D12_CPU_DESCRIPTOR_HANDLE{}};
    bind(width, height, world, names ? *names : r_->null_srv_2d, c, layers, move ? moved : nullptr,
         outline ? &outline->depth : ring ? &ring->depth : nullptr, outline && outline->has_kind ? &outline->kind : nullptr, nullptr,
         ink.ptr ? &ink : nullptr, nullptr, body, across.ptr ? &across : nullptr, ring ? rings : nullptr);
    const bool same = width == world_width && height == world_height && !pq && !outline && !body && !ring && same_pso_;
    r_->list->SetPipelineState(hdr ? window_hdr_pso_.Get() : same ? same_pso_.Get() : window_pso_.Get());
    r_->list->DrawInstanced(3, 1, 0, 0);
}

D3D12_CPU_DESCRIPTOR_HANDLE LookPasses::read(Picture &p) {
    if (!p.res) return {};
    r_->transition(p.res.Get(), p.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return r_->srv_cpu.at(p.srv);
}

bool LookPasses::make(Picture &p, UINT w, UINT h, DXGI_FORMAT format, bool writes) {
    if (p.res && p.width == w && p.height == h) return true;
    drop(p);
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = format; d.SampleDesc.Count = 1;
    d.Flags = writes ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    p.state = writes ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_RENDER_TARGET;
    if (FAILED(r_->dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, p.state, nullptr, IID_PPV_ARGS(&p.res)))) {
        log("native: a look picture %ux%u (format %d) could not be made", w, h, int(format));
        p = {};
        return false;
    }
    p.srv = r_->srv_cpu.alloc();
    r_->dev->CreateShaderResourceView(p.res.Get(), nullptr, r_->srv_cpu.at(p.srv));
    p.writes = writes;
    if (writes) { p.view = r_->srv_cpu.alloc(); r_->dev->CreateUnorderedAccessView(p.res.Get(), nullptr, nullptr, r_->srv_cpu.at(p.view)); }
    else { p.view = r_->rtv_cpu.alloc(); r_->dev->CreateRenderTargetView(p.res.Get(), nullptr, r_->rtv_cpu.at(p.view)); }
    p.width = w; p.height = h;
    return true;
}
void LookPasses::drop(Picture &p) {
    if (!p.res) return;
    r_->release_later(p.res.Detach());
    r_->srv_cpu.release(p.srv);
    (p.writes ? r_->srv_cpu : r_->rtv_cpu).release(p.view);
    p = {};
}

// The lines for one frame at the window's size: this frame's (the ink pass), then steadied against the history (the steady
// pass). A real frame writes the other steady picture and makes it the history; a made frame (after its real frame, in
// the same frame) writes there too but leaves the history as it is.
bool LookPasses::lines(const Outline &o, UINT w, UINT h, const float *constants, D3D12_CPU_DESCRIPTOR_HANDLE &out) {
    if (!ink_pso_) return false;
    const bool resized = !ink_.res || ink_.width != w || ink_.height != h;
    if (!make(ink_, w, h, DXGI_FORMAT_R8_UNORM, false) || !make(steady_[0], w, h, DXGI_FORMAT_R8_UNORM, false) ||
        !make(steady_[1], w, h, DXGI_FORMAT_R8_UNORM, false)) return false;
    const bool made = o.share > 0;
    // The history: the last real frame's (this frame's, for a made one), unless the motion starts afresh (a cut, a zone)
    const bool history = !resized && o.has_motion && !o.fresh && steady_frame_ + (made ? 0 : 1) == r_->frame;
    if (!made) steady_frame_ = r_->frame;
    float c[kConstants];
    std::memcpy(c, constants, sizeof c);
    c[24] = made ? -o.share : 1.f;
    c[25] = history ? 0.15f : 0.f;   // (this frame's share: a blinking edge settles within about 10 frames)
    Picture &before = steady_[steady_now_], &after = steady_[steady_now_ ^ 1];
    if (!made) steady_now_ ^= 1;
    r_->transition(ink_.res.Get(), ink_.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE target = r_->rtv_cpu.at(ink_.view);
    r_->list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    bind(w, h, r_->null_srv_2d, r_->null_srv_2d, c, nullptr, nullptr, &o.depth, o.has_kind ? &o.kind : nullptr);
    r_->list->SetPipelineState(ink_pso_.Get());
    r_->list->DrawInstanced(3, 1, 0, 0);
    r_->transition(ink_.res.Get(), ink_.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    r_->transition(before.res.Get(), before.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    r_->transition(after.res.Get(), after.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    target = r_->rtv_cpu.at(after.view);
    r_->list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    const D3D12_CPU_DESCRIPTOR_HANDLE ink = r_->srv_cpu.at(ink_.srv), last = r_->srv_cpu.at(before.srv);
    bind(w, h, r_->null_srv_2d, r_->null_srv_2d, c, nullptr, nullptr, &o.depth, nullptr, o.has_motion ? &o.motion : nullptr, &ink, &last);
    r_->list->SetPipelineState(steady_pso_.Get());
    r_->list->DrawInstanced(3, 1, 0, 0);
    r_->transition(after.res.Get(), after.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    out = r_->srv_cpu.at(after.srv);
    return true;
}

bool LookPasses::move_shapes(Outline &o) {
    if (!fill_pso_ || !o.has_motion || o.share <= 0) return false;
    const UINT w = o.depth_width, h = o.depth_height;
    if (!make(shapes_, w, h, DXGI_FORMAT_R32_UINT, true) || !make(moved_depth_, w, h, DXGI_FORMAT_R32_FLOAT, true) ||
        !make(moved_kind_, w, h, DXGI_FORMAT_R8_UNORM, true)) return false;
    float c[kConstants]{};
    c[14] = float(w); c[15] = float(h); c[17] = o.has_kind ? 1.f : 0.f; c[24] = o.share;
    for (Picture *p : {&shapes_, &moved_depth_, &moved_kind_}) r_->transition(p->res.Get(), p->state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const D3D12_CPU_DESCRIPTOR_HANDLE reads[3]{o.depth, o.has_kind ? o.kind : r_->null_srv_2d, o.motion};
    const D3D12_CPU_DESCRIPTOR_HANDLE writes[3]{r_->srv_cpu.at(shapes_.view), r_->srv_cpu.at(moved_depth_.view), r_->srv_cpu.at(moved_kind_.view)};
    const D3D12_GPU_DESCRIPTOR_HANDLE read_table = r_->gpu_srv_table(reads, 3), write_table = r_->gpu_srv_table(writes, 3);
    auto *l = r_->list;
    l->SetComputeRootSignature(move_root_.Get());
    l->SetComputeRoot32BitConstants(0, kConstants, c, 0);
    l->SetComputeRootDescriptorTable(1, read_table);
    l->SetComputeRootDescriptorTable(2, write_table);
    D3D12_RESOURCE_BARRIER written{};
    written.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; written.UAV.pResource = shapes_.res.Get();
    const UINT x = (w + 7) / 8, y = (h + 7) / 8;
    l->SetPipelineState(clear_pso_.Get()); l->Dispatch(x, y, 1); l->ResourceBarrier(1, &written);
    l->SetPipelineState(move_pso_.Get()); l->Dispatch(x, y, 1); l->ResourceBarrier(1, &written);
    l->SetPipelineState(fill_pso_.Get()); l->Dispatch(x, y, 1);
    r_->transition(moved_depth_.res.Get(), moved_depth_.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    r_->transition(moved_kind_.res.Get(), moved_kind_.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    o.depth = r_->srv_cpu.at(moved_depth_.srv); o.kind = r_->srv_cpu.at(moved_kind_.srv);
    return true;
}

void LookPasses::depth(D3D12_CPU_DESCRIPTOR_HANDLE target, UINT width, UINT height, D3D12_CPU_DESCRIPTOR_HANDLE world_depth,
                       UINT world_width, UINT world_height) {
    const float c[kConstants]{float(world_width), float(world_height), float(width), float(height), 0, 0, 0, 0, 1, 1, 1};
    r_->list->OMSetRenderTargets(0, nullptr, FALSE, &target);
    bind(width, height, world_depth, r_->null_srv_2d, c);
    r_->list->SetPipelineState(depth_pso_.Get());
    r_->list->DrawInstanced(3, 1, 0, 0);
}
}
