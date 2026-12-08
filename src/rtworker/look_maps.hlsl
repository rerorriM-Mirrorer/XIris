// The sun's and moon's shadow maps (look_maps.hpp): our scenery's shapes, its cut-outs and the characters drawn from the
// light into one depth map per cascade, for a card without ray tracing (or when asked for). Compiled at build time with
// the Windows SDK's dxc (shader model 6.0) and embedded in the helper.
//
// A placement's world matrix comes per instance as three rows; the cascade's clip space as three rows in the constants.
// Cut-outs keep the ray's own rule (look_sun.hlsl's casts(): round(saturate(4 x vertex alpha x texel alpha) x 255) above
// 96); a fading cut-out or character casts on the texels its fade is above a fixed dither of the map.
cbuffer cascade : register(b0) {
    float4 clip_x, clip_y, clip_z;   // world to the cascade's clip space (x, y in -1 to 1, depth 0 to 1)
    uint textured;                   // a cut-out part: 1 it samples its texture, 0 its vertex alpha alone
    uint body_fade;                  // a character: its fade (255 solid)
};
Texture2D<float4> image : register(t0);
SamplerState wrap : register(s0);

float4 clip_of(float3 w) {
    const float4 h = float4(w, 1);
    return float4(dot(clip_x, h), dot(clip_y, h), dot(clip_z, h), 1);
}
float3 world_of(float3 p, float4 r0, float4 r1, float4 r2) {
    const float4 h = float4(p, 1);
    return float3(dot(r0, h), dot(r1, h), dot(r2, h));
}
// look_sun.hlsl's dither without the frame's shift: the map holds still.
float dither(uint2 px) {
    uint h = px.x | (px.y << 16);
    h ^= h >> 16;
    h *= 0x7feb352d;
    h ^= h >> 15;
    h *= 0x846ca68b;
    h ^= h >> 16;
    return (h >> 8) * (1.0 / 16777216);
}

float4 solid(float3 position : POSITION, float4 r0 : WORLD0, float4 r1 : WORLD1, float4 r2 : WORLD2) : SV_Position {
    return clip_of(world_of(position, r0, r1, r2));
}

struct Card {
    float4 position : SV_Position;
    float2 uv : TEXCOORD;
    float alpha : ALPHA;
    nointerpolation uint fade : FADE;
};
Card card(float3 position : POSITION, float4 colour : COLOR, float2 uv : TEXCOORD, float4 r0 : WORLD0, float4 r1 : WORLD1,
          float4 r2 : WORLD2, uint fade : FADE) {
    Card c;
    c.position = clip_of(world_of(position, r0, r1, r2));
    c.uv = uv;
    c.alpha = colour.a;
    c.fade = fade;
    return c;
}
void cut(Card c) {
    const float texel = textured ? image.Sample(wrap, c.uv).a : 1;
    if (!(floor(saturate(4 * c.alpha * texel) * 255 + 0.5) > 96.5) || (c.fade < 255 && float(c.fade) <= dither(uint2(c.position.xy)) * 255))
        discard;
}

// The characters: their positions are the world's.
float4 body(float3 position : POSITION) : SV_Position { return clip_of(position); }
void body_cut(float4 position : SV_Position) {
    if (body_fade < 255 && float(body_fade) <= dither(uint2(position.xy)) * 255)
        discard;
}
