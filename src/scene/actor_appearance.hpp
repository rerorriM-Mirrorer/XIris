#pragma once
#include "protocol.hpp"
#include "../native/client_discovery.hpp"
#include <algorithm>
#include <cstring>
#include <optional>

namespace xi12::scene {
template <class T> T appearance_read(uint32_t address) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void *>(address), sizeof value);
    return value;
}
inline uint32_t appearance_word(uint32_t address) { return appearance_read<uint32_t>(address); }
struct AppearanceState {
    Material material;
    uint32_t ambient;
    bool reflection_bound;
};

// Ordinary opaque Lower Jeuno fixture. Actor mode and area are the exact
// fields returned by the verified virtuals used by the original light stage.
inline std::optional<AppearanceState> early_appearance(const native::ActorRender &client, uint32_t actor,
    bool defer_lights = false, const char **cause = nullptr) {
    const auto table = appearance_word(actor);
    const auto zone = appearance_word(client.zone);
    const auto refuse = [&](const char *why) -> std::optional<AppearanceState> { if (cause) *cause = why; return {}; };
    if (!zone) return refuse("no zone environment");
    if (appearance_word(table + 0x188) != client.area_getter || appearance_word(table + 0x230) != client.mode_getter)
        return refuse("not the ordinary NPC class");
    // The body colour (actor +0x660): the game keeps only its red, green and blue (0x100CBF18, AND 0xFFFFFF; the draw's
    // alpha comes from the two fades), so a colour that differs only in its alpha byte draws like a neutral one (the
    // raptor dismount sets 0x00808080, 0x1008BB59). A real tint is copied into the material's ambient below.
    const auto colour = appearance_word(actor + 0x660);
    // Actor +0x88 bit 9 is the forced target flash (the sub-target cursor sets it every frame; the flash, run in the
    // late material stage with the body's own pulse state, clears it when a pulse ends): no special draw, our draw takes
    // it as the game does (actor_handoff.cpp; refusing it left the sub-target without shadows).
    // Actor +0x714 is the body's aura: the draw step's helper (0x100D6D40 in the local client) copies into it, once,
    // the type-0x5E resource also held at +0x85C (avatars and a few other models carry one), and the body draw reads
    // it through its draw wrapper (actor +0x674, as wrapper +0xA0) to draw the glowing outline around the body
    // (discover_actor_aura). The near-camera fade also reads +0x85C (its start and end at the model's size times 1.2);
    // its result (+0x664) is what our draw already uses. Our draw adds the outline when the client's aura passes were
    // found; otherwise such a body stays on the game's drawing.
    if (const auto aura = appearance_word(actor + 0x714); aura && appearance_word(aura) && !client.aura_setting)
        return refuse("aura outline (actor+0x714): the client's aura passes were not found");
    AppearanceState result{};
    auto &material = result.material;
    auto &state = material.state;
    state[AlphaTest] = 1;
    state[AlphaFunc] = 5; // GREATER
    state[AlphaRef] = 69;
    const auto mip = appearance_word(client.mip_filter) ? 2u : 0u;
    for (auto &stage : material.stages) {
        auto &s = stage.state;
        s[AddressU] = s[AddressV] = 3; // CLAMP
        s[AddressW] = 1; // WRAP
        s[MagFilter] = s[MinFilter] = 2; // LINEAR
        s[MipFilter] = mip;
        s[MaxAnisotropy] = 1;
    }
    auto &primary = material.stages[0].state;
    primary[ColorOp] = primary[AlphaOp] = 5; // MODULATE2X
    primary[ColorArg1] = primary[AlphaArg1] = 2; // TEXTURE
    primary[ColorArg2] = 1; // CURRENT
    primary[AlphaArg2] = 3; // TFACTOR
    // Without the discovered reflection layout every body counts as reflection-bound: none is drawn without knowing.
    const auto reflection = client.reflection_found ? appearance_word(actor + client.reflection.env) : 1u;
    result.reflection_bound = !client.reflection_found || (reflection && appearance_word(reflection));

    // This scope has a single zero-contribution directional light. The zone
    // tint and the original directional interpolation do not change its RGB.
    if (!defer_lights) {
        const auto light = appearance_read<Light>(actor + 0x388);
        if (light.type != 3 || light.diffuse[0] || light.diffuse[1] || light.diffuse[2])
            return refuse("unexpected early light");
        for (unsigned i = 1; i < 5; i++)
            if (appearance_word(actor + 0x388 + i * sizeof(Light)))
                return refuse("unexpected early light");
        material.light_count = 1;
        material.lights[0] = light;
    }

    // These zone getters fill caller-owned values. They do not write device
    // state or run the original mutable actor-light stage.
    using AmbientQuery = void(__thiscall *)(uint32_t, uint32_t *, uint32_t, uint32_t);
    using FogQuery = void(__thiscall *)(uint32_t, uint32_t *, uint32_t *, uint32_t *, uint32_t, uint32_t);
    const auto area = appearance_word(actor + 0x5e4);
    const auto env_mode = uint32_t(appearance_word(actor + 0xa8) == 0);
    reinterpret_cast<AmbientQuery>(client.query_ambient)(zone, &result.ambient, env_mode, area);

    const auto cd = appearance_word(client.device);
    const bool table_fog = appearance_read<uint8_t>(cd + 0x92d) != 0;
    const bool vertex_fog = !table_fog && appearance_read<uint8_t>(cd + 0x92e) != 0;
    if (!table_fog && !vertex_fog)
        return refuse("fog mode unavailable");
    state[ZEnable] = state[ZWrite] = state[BlendOp] = 1;
    state[Cull] = state[Lighting] = state[Normalize] = state[FogEnable] = 1;
    state[ZFunc] = 4; // LEQUAL
    state[SrcBlend] = 2; // ONE
    state[DstBlend] = 1; // ZERO
    state[ColorWrite] = 15;
    state[Ambient] = result.ambient;
    state[TFactor] = 0x80808080;
    state[FogTable] = table_fog ? 3u : 0u; // LINEAR
    state[FogVertex] = vertex_fog ? 3u : 0u;
    state[RangeFog] = vertex_fog && appearance_read<uint8_t>(cd + 0x92f);
    reinterpret_cast<FogQuery>(client.query_fog)(zone, &state[FogColor], &state[FogEnd], &state[FogStart],
                                                env_mode, area);
    std::memcpy(material.surface, reinterpret_cast<const void *>(client.material), sizeof material.surface);
    // CXiSkeletonActor_DrawModel, before its SetMaterial call at 0x1002B8F9: the material's ambient is the body colour, each byte / 128
    // (byte 0 into red, byte 1 green, byte 2 blue); 0x80 in each is the neutral 1.0. Its alpha (the fade there) does
    // not reach lighting's output; it stays 1 as before.
    for (unsigned i = 0; i < 3; ++i) material.surface[4 + i] = float((colour >> (8 * i)) & 0xff) * 0.0078125f;
    material.surface[7] = 1.f;
    return result;
}
} // namespace xi12::scene
