// Which of the game's effects give light, in which group, and whose (src/native/effect_kinds.hpp), offline.
#include "effect_kinds.hpp"
#include <cstdio>
#include <initializer_list>

using namespace xi12::native;
int main() {
    unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL %d: %s\n", __LINE__, #x); return 1; } } while (0)
    CHECK(effect_tag("cris") == 0x73697263u);   // as the game's memory holds it: 'c' 'r' 'i' 's'
    const uint32_t spell[]{ effect_tag("main"), effect_tag("bers"), effect_tag("2850") };
    const auto group = [&](uint32_t action, std::initializer_list<uint32_t> chain, bool glow = false, bool pet = false) {
        return effect_group(action, chain.begin(), chain.size(), glow, pet);
    };
    // Each action kind's group, wherever it came from; Dancer and Rune Fencer with job abilities.
    const struct { uint32_t action; EffectGroup group; } actions[]{ { 4, EffectSpells }, { 6, EffectAbilities }, { 14, EffectAbilities },
        { 15, EffectAbilities }, { 3, EffectSkills }, { 11, EffectMonsters }, { 13, EffectPets }, { 5, EffectItems } };
    for (const auto &a : actions) {
        CHECK(effect_group(a.action, spell, 3, false, false) == a.group);
        CHECK(effect_group(a.action, spell, 3, true, true) == a.group);   // (an action's own group, glow or pet aside)
    }
    // Melee and ranged give none; neither does a kind the game has not used.
    for (const uint32_t action : { 1u, 2u, 7u, 12u, 16u }) CHECK(effect_group(action, spell, 3, false, true) == EffectNone);
    // A synthesis, every outcome: the crystal effect's top, with no action or the item's.
    CHECK(group(0, { effect_tag("ednn"), effect_tag("cris") }) == EffectCrafting);
    CHECK(group(5, { effect_tag("loop"), effect_tag("cris") }) == EffectCrafting);
    CHECK(group(4, { effect_tag("loop"), effect_tag("cris") }) == EffectSpells);
    // A glow on gear; a casting circle, also a trust's; a pet's or trust's arrival.
    CHECK(group(0, { effect_tag("lop0"), effect_tag("aura"), effect_tag("60hm") }, true) == EffectGlows);
    CHECK(group(0, { effect_tag("ner2"), effect_tag("neri"), effect_tag("effe"), effect_tag("syst") }) == EffectSpells);
    CHECK(group(0, { effect_tag("nefa"), effect_tag("fath"), effect_tag("effe"), effect_tag("syst") }, false, true) == EffectSpells);
    CHECK(group(0, { effect_tag("cst0"), effect_tag("ban_") }, false, true) == EffectPets);
    // Everything else with no action stays dark: hits in `syst`, a cure's sparkles and numbers, scenery, a placeholder.
    CHECK(group(0, { effect_tag("hit0"), effect_tag("effe"), effect_tag("syst") }) == EffectNone);
    CHECK(group(0, { effect_tag("p001"), effect_tag("damv") }) == EffectNone);
    CHECK(group(0, { effect_tag("umi1"), effect_tag("effe") }) == EffectNone);
    CHECK(effect_group(0, nullptr, 0, false, false) == EffectNone);
    // A job emote (issue 221): a job's folder right under a race's emote file; nothing else in those files, and no job
    // folder elsewhere.
    const uint32_t war[]{ effect_tag("fl01"), effect_tag("war0"), effect_tag("hm_e") };
    const uint32_t run[]{ effect_tag("cir1"), effect_tag("run0"), effect_tag("gl_e") };
    const uint32_t bow[]{ effect_tag("p001"), effect_tag("bow0"), effect_tag("hm_e") };
    const uint32_t elsewhere[]{ effect_tag("fl01"), effect_tag("war0"), effect_tag("syst") };
    CHECK(effect_job_emote(war, 3) && effect_job_emote(run, 3));
    CHECK(!effect_job_emote(bow, 3) && !effect_job_emote(elsewhere, 3) && !effect_job_emote(war, 1) && !effect_job_emote(nullptr, 0));
    CHECK(effect_group(0, war, 3, false, false) == EffectEmotes && effect_group(0, bow, 3, false, false) == EffectNone);
    CHECK(effect_group(4, war, 3, false, false) == EffectSpells);   // (an action decides first)

    // Whose: you at 0x412, players 0x400 to 0x6ff.
    CHECK(effect_who(0x412, 0x412, 0x400, 0x700) == WhoMine);
    CHECK(effect_who(0x413, 0x412, 0x400, 0x700) == WhoPlayers);
    CHECK(effect_who(0x123, 0x412, 0x400, 0x700) == WhoOthers);
    CHECK(effect_who(0x712, 0x412, 0x400, 0x700) == WhoPets);
    CHECK(effect_who(UINT32_MAX, 0x412, 0x400, 0x700) == WhoUnknown);
    CHECK(effect_who(0x412, 0x412, 0, 0) == WhoUnknown);   // (the client's ranges not found)
    for (const bool mine : { false, true })
        for (const bool players : { false, true })
            for (const bool others : { false, true }) {
                CHECK(effect_who_lights(WhoMine, mine, players, others) == mine);
                CHECK(effect_who_lights(WhoPlayers, mine, players, others) == players);
                CHECK(effect_who_lights(WhoOthers, mine, players, others) == others);
                CHECK(effect_who_lights(WhoPets, mine, players, others) == (mine || players));
                CHECK(effect_who_lights(WhoUnknown, mine, players, others));
            }
    std::printf("effect kinds: %u checks passed\n", checks);
    return 0;
}
