#pragma once
#include <cstdint>

namespace xi12::scene {
// Versioned local IPC. All offsets/counts are bytes or fixed-width elements.
// IDs are session-local, monotonically assigned; no game/COM pointers cross
// IPC.
#pragma pack(push, 4)
// Appearance (empty payload, id=actor) starts its observed draw list this
// frame. Absence of Appearance retains the previous list; lifetime comes from
// Actor. Following arrays: uint16 bone words[2*(one+two)], remap[remaps],
// duplicate[duplicates], float source[one*6+two*14] (plus mirror source if
// present), normalized commands.
struct Mesh {
    uint32_t one, two, duplicates, mirrored, remaps, commands_bytes;
};
struct Pose {
    uint64_t revision;
    uint32_t frame, bones;
}; // then float4x4[bones]
struct Motion {
    uint64_t clip;
    uint32_t layer, reserved;
    float time, weight, amount, next;
};
struct Animation {
    uint32_t frame, bones, nodes, reserved;
    float position[3], direction[3], scale[3]; // scale in x,y,z order
}; // id=model; then bone mask bytes[bones], Motion[nodes]
enum RenderField : uint32_t {
    ZEnable,
    ZWrite,
    ZFunc,
    Cull,
    BlendEnable,
    SrcBlend,
    DstBlend,
    BlendOp,
    AlphaTest,
    AlphaFunc,
    AlphaRef,
    ColorWrite,
    ZBias,
    Lighting,
    Normalize,
    Specular,
    LocalViewer,
    Ambient,
    TFactor,
    FogEnable,
    FogColor,
    FogTable,
    FogVertex,
    FogStart,
    FogEnd,
    FogDensity,
    RangeFog,
    RenderCount
};
constexpr uint32_t render_states[RenderCount] = {7,  14, 23,  22, 27,  19,  20, 171, 15,
                                                 25, 24, 168, 47, 137, 143, 29, 142, 139,
                                                 60, 28, 34,  35, 140, 36,  37, 38,  48};
enum StageField : uint32_t {
    ColorOp,
    ColorArg1,
    ColorArg2,
    AlphaOp,
    AlphaArg1,
    AlphaArg2,
    TexCoord,
    TexTransform,
    AddressU,
    AddressV,
    AddressW,
    MagFilter,
    MinFilter,
    MipFilter,
    LodBias,
    MaxMip,
    MaxAnisotropy,
    BorderColor,
    StageCount
};
constexpr uint32_t stage_states[StageCount] = {1,  2,  3,  4,  5,  6,  11, 24, 13,
                                               14, 25, 16, 17, 18, 19, 20, 21, 15};
struct Stage {
    uint32_t state[StageCount];
    float matrix[16];
};
struct Light {
    uint32_t type;
    float diffuse[4], specular[4], ambient[4], position[3], direction[3];
    float range, falloff, attenuation0, attenuation1, attenuation2, theta, phi;
};
struct Material {
    uint32_t state[RenderCount];
    float surface[17]; // D3DMATERIAL8: diffuse, ambient, specular, emissive, power
    uint32_t light_count;
    Light lights[8];
    Stage stages[2];
};
struct Draw {
    uint64_t mesh, textures[2];
    uint32_t first, count, topology, mirror;
};
struct RecipeDraw {
    Draw draw;
    uint32_t authored[11]; // Original 44-byte V2 material recipe; no pointers.
};
#pragma pack(pop)
static_assert(sizeof(Mesh) == 24 && sizeof(Pose) == 16);
static_assert(sizeof(Animation) == 52 && sizeof(Motion) == 32);
static_assert(sizeof(Draw) == 40 && sizeof(Light) == 104);
} // namespace xi12::scene
