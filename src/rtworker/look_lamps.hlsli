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
    uint4 lamp_wide[LAMP_WIDE / 4];     // the wide lamps' numbers
    uint4 lamp_cells[LAMP_CELLS / 4];   // each column (x + z * columns across x): its first entry in lamp_index (bits 10
                                        // to 31) and how many (bits 0 to 9)
    uint4 lamp_index[LAMP_INDEX / 8];   // the columns' lamp numbers, 16 bits each
};
uint lamp_kind(uint i) { return (lamp_kinds[i / 64][(i / 16) & 3] >> (2 * (i % 16))) & 3; }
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
#endif
