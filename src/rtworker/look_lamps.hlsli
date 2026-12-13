// Lamps and torches: this job's lamps, and a grid
// of world columns over them, each listing the lamps whose reach can touch it, so a pixel of the picture (look_sun.hlsl's
// `lamps`) or a light meter's spot (look_bounce.hlsl) looks at those alone. Lamps whose reach covers much of the grid
// ("wide" ones) are looked at everywhere. One block a job, the same for both programs, filled by the helper
// (look_role.cpp's LampBlock: the same layout, checked there).
#ifndef LOOK_LAMPS_HLSLI
#define LOOK_LAMPS_HLSLI
#define LAMPS_MAX 512
#define LAMP_CELLS 4096      // the grid's columns at most (64 x 64)
#define LAMP_INDEX 8192      // the columns' lamp numbers at most (two in a word)
#define LAMP_WIDE 32         // wide lamps at most
cbuffer lamp_job : register(b1) {
    uint4 lamp_set;          // x: how many lamps; y: the picture's dial on their light (a float's bits); z: marked pixels
                             // too; w: soft lamp shadows
    uint4 lamp_more;         // x: a check, every lamp as a ball of its colour; y: the light meters' dial (a float's bits;
                             // 0: the meters take no lamps); z: how many wide lamps; w: a lamp's own body (within 1 unit
                             // of its light) takes its light whichever way it faces
    uint4 lamp_columns;      // x, y: the grid's columns across world x and z (0: none)
    float4 lamp_grid;        // x, y: the grid's corner (world x, z); z: one over a column's width
    float4 lamp_at[LAMPS_MAX];      // each: its point in the world; w: its reach
    float4 lamp_colour[LAMPS_MAX];  // each: its colour times its power; w: its width in units (soft shadows)
    uint4 lamp_kinds[LAMPS_MAX / 64];   // two bits a lamp (lamp i: word i / 16): 0 the game's light where the game has it,
                                        // 1 the game's light lit from the lamp you see, 2 a light of our own, 3 a spell's
                                        // (effect_lights.inl: spell_ball below)
    uint4 lamp_own[LAMPS_MAX / 16];     // a byte a lamp (lamp i: word i / 4): its own body, which never blocks its light
                                        // (the bodies' geometry number; 255: none)
    uint4 lamp_peak[LAMPS_MAX / 16];    // a byte a lamp (lamp i: word i / 4): its ceiling, in 255ths (lamp_most)
    uint4 lamp_wide[LAMP_WIDE / 4];     // the wide lamps' numbers
    uint4 lamp_cells[LAMP_CELLS / 4];   // each column (x + z * columns across x): its first entry in lamp_index (bits 10
                                        // to 31) and how many (bits 0 to 9)
    uint4 lamp_index[LAMP_INDEX / 8];   // the columns' lamp numbers, 16 bits each
};
uint lamp_kind(uint i) { return (lamp_kinds[i / 64][(i / 16) & 3] >> (2 * (i % 16))) & 3; }
// A lamp's own body (lamp_own), or no_body: an effect's light sits inside its caster or target, and that body alone lets it
// through; everyone else's still blocks it.
static const uint no_body = 0xFFFFFFFF;
uint lamp_own_body(uint i) { const uint b = (lamp_own[i / 16][(i / 4) & 3] >> (8 * (i % 4))) & 255; return b == 255 ? no_body : b; }
// The most of its brightest colour lamp `i` gives a surface (lamp_peak; 0: 1, the usual, as the game's lit corners are
// capped). A job emote's light, a unit over the floor, lit it at its full colour, pure white or solid gold: its ceiling
// is lower, so the floor under it no longer blows out and what is farther away is lit as before (effect_lights.inl).
float lamp_most(uint i) { const uint v = (lamp_peak[i / 16][(i / 4) & 3] >> (8 * (i % 4))) & 255; return v ? v / 255.0 : 1; }
// Where a lamp's shadow rays stop, in units from its point: 1 (a lamp's own fitting stands around its flame), or half its
// width where that is more: a crystal's light is as wide as the crystal, so nothing inside the crystal blocks it.
float lamp_stop(uint i) { return max(1, 0.5 * lamp_colour[i].w); }
// A spell's light is a ball of light about a body's size, not a point: its point often sits inside the caster, whose
// skin faces away from it and went dark, lit only on its inner sides, flickering as the point moved. A character's point
// within the ball takes the light whichever way it faces, as if lit from outside (1 within 1 unit, fading to 0 at 1.75:
// the ordinary rule), and a blocker takes only the light beyond that share. 0: outside it, or not a spell's light.
float spell_ball(uint i, float gap) { return lamp_kind(i) == 3 ? saturate((1.75 - gap) / 0.75) : 0; }
// The share of that light (as any lamp gives it, capped) a character's point takes where the ball lights it: a coloured
// light's whole, a light with little colour of its own by how much it has (none for a pure grey). Every white-magic spell
// opens with about a second of pale light at full strength (Cure, Haste, Shell, Poisona alike) that, over the whole body,
// washed the caster out in white; the coloured light after it is kept. Whichever way the point faces: the opening's light
// sits in the ring at the caster's feet, among the legs, where every point faces it (the spell census of December 5, 2026).
float spell_ball_share(uint i, float ball) {
    const float3 c = lamp_colour[i].rgb;
    const float most = max(c.r, max(c.g, c.b));
    const float colourful = most > 0 ? saturate(2 * (1 - min(c.r, min(c.g, c.b)) / most)) : 1;
    return lerp(1, colourful, ball);
}
// The lamps that may reach world point `p`: the wide ones, then its column's. Walk k from 0 below `count` with lamp_of.
struct LampWalk { uint first, count; };
LampWalk lamp_walk(float3 p) {
    LampWalk w;
    w.first = 0;
    w.count = lamp_more.z;
    const float2 c = floor((p.xz - lamp_grid.xy) * lamp_grid.z);
    if (all(c >= 0) && c.x < float(lamp_columns.x) && c.y < float(lamp_columns.y)) {
        const uint cell = uint(c.y) * lamp_columns.x + uint(c.x);
        const uint word = lamp_cells[cell / 4][cell & 3];
        w.first = word >> 10;
        w.count += word & 1023;
    }
    return w;
}
uint lamp_of(LampWalk w, uint k) {
    if (k < lamp_more.z)
        return lamp_wide[k / 4][k & 3];
    const uint e = w.first + k - lamp_more.z;
    const uint pair = lamp_index[e / 8][(e / 2) & 3];
    return (e & 1) ? pair >> 16 : pair & 0xFFFF;
}
// What lamp `i` gives a point `gap` units off (d2: its square, reach: the lamp's), facing it by `toward` (its normal's
// cosine), or the lamp's own glass (`body`: lit evenly at the lamp's full colour, whichever way it faces): its light
// fading to nothing at its reach, never more than 1 of its brightest colour (its ceiling: lamp_most), and its own colour
// kept (the whole light is scaled down). The sun pass's lamps and path tracing's.
float3 lamp_gives(uint i, float gap, float d2, float reach, float toward, bool body) {
    const float edge = gap / reach, window = saturate(1 - edge * edge * edge * edge);
    const float3 gives = lamp_colour[i].rgb * (window * window / (body ? max(max(lamp_colour[i].r, max(lamp_colour[i].g, lamp_colour[i].b)), 1e-4)
                                                                     : max(d2, 1e-2) / toward));
    return gives / max(1, max(gives.r, max(gives.g, gives.b)) / lamp_most(i));
}
#ifdef LOOK_VIEW
// (look_common.hlsli's point_at and view_w, and the program's own `depth`, the world depth as stored.)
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
#endif
#endif
