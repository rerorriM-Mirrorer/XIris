// Your character among the game's entities (local_player, src/native/client_discovery.hpp), offline: the selection never
// taken for you (an enemy, another player), a cutscene's NPC on the control handle, a new index after zoning.
#include "client_discovery.hpp"
#include <cstdio>
#include <cstring>

using xi12::native::PlayerPresence;
using xi12::native::local_player;

namespace {
constexpr uint32_t Limit = 2048, Players = 1024, PlayersEnd = 1792;
struct Entity { uint32_t pad[4], id, pad2[3], flags; };   // id at +0x10, flags at +0x20
struct Handle { uint32_t pad, id, index; };              // id at +4, index at +8
Entity entities[8];
uintptr_t entries[Limit];
Handle user, control;
bool player(uint32_t i) { return i >= Players && i < PlayersEnd; }
void place(int which, uint32_t index, uint32_t id) { entities[which] = {}; entities[which].id = id; entities[which].flags = 1; entries[index] = uintptr_t(&entities[which]); }
}

int main() {
    unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL %d: %s\n", __LINE__, #x); return 1; } } while (0)
    const PlayerPresence p{uintptr_t(&user), uintptr_t(&control), uintptr_t(entries), Limit, 8, 4, 0x10, 0, 0x20, 1};
    place(0, 1025, 104);           // you
    place(1, 122, 0x0100417A);     // a Marine Dhalmel
    place(2, 1030, 200);           // another player
    place(3, 300, 0x01000300);     // a cutscene's NPC
    const auto you = uintptr_t(&entities[0]);
    uint32_t id = 0, index = 0;
    const auto find = [&](bool event) { return local_player(p, event, player, id, index); };

    // Nothing selected: you.
    user = {0, 104, 1025}; control = {0, 104, 1025};
    CHECK(find(false) == you && index == 1025);
    // An enemy selected (the user handle follows it): still you, not the enemy (the light's centre jumped to it).
    user = {0, 0x0100417A, 122};
    CHECK(find(false) == you);
    // Another player selected: a player's index on the user handle, still not you.
    user = {0, 200, 1030};
    CHECK(find(false) == you);
    // A cutscene hands the control handle to its NPC: you, kept by your id.
    control = {0, 0x01000300, 300};
    CHECK(find(true) == you);
    // The control handle on an NPC outside an event (the moment before the flag): not taken.
    CHECK(find(false) == you && index == 1025);
    // Zoning: your entity at a new index, found by your id even during an event.
    entries[1025] = 0;
    place(4, 1040, 104);
    CHECK(find(true) == uintptr_t(&entities[4]) && index == 1040);
    // Back in the world the control handle names you at the new index.
    control = {0, 104, 1040};
    CHECK(find(false) == uintptr_t(&entities[4]));
    // Your entity gone (between zones): none.
    entities[4].flags = 0;
    CHECK(find(false) == 0);
    // A fresh start inside a cutscene knows no one yet.
    uint32_t fresh_id = 0, fresh_index = 0;
    control = {0, 0x01000300, 300};
    CHECK(local_player(p, true, player, fresh_id, fresh_index) == 0 && !fresh_id);
    // No handles found in this client: none.
    PlayerPresence none{};
    CHECK(local_player(none, false, player, fresh_id, fresh_index) == 0);
    std::printf("local player: %u checks passed\n", checks);
    return 0;
}
