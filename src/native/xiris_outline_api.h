#pragma once
// XIris's interface for outlines around characters, for other programs in the game (Ashita plugins and add-ons). Its record
// and the idea of handing XIris a list each frame come from benjaminrclayton's pull request 137 (for HeadsUp).
//
// d3d8.dll exports XIrisSetActorOutlinesV1. Each frame a program hands it every character it wants outlined; XIris draws
// a ring around each, in the last pass of the frame, as the program's own drawing would on the game's renderer: the
// body copied `pixels` away in `samples` directions, never over the body itself or over anything in front of it.
//  - source: the caller's name ("headsup"): each caller's list is kept apart and replaces only its own last one.
//  - entries, count: the whole list (up to 4096). Count 0 clears the caller's list. XIris copies it; nothing is kept.
//  - A list not sent again by the second Present after it is dropped.
// Only characters XIris draws itself, on the screen (not the headset), with XIris Graphics on. One thickness and
// smoothness for every ring in a frame: the largest any entry asks for. Where two callers outline the same character,
// the caller that sent its first list earlier wins.
#include <cstdint>

struct XIrisActorOutline {
    uint32_t actor;      // the character's actor (its entity's actor pointer, as a number; never read through)
    uint32_t serverId;   // its server id: both must match, so a reused actor is not outlined by mistake
    uint32_t argb;       // the ring's colour; alpha is its opacity (0: not drawn)
    float pixels;        // how far out the copies go, in pixels of the game's window (0 to 16)
    uint32_t samples;    // how many copies, evenly round the circle (1 to 16)
};
static_assert(sizeof(XIrisActorOutline) == 20, "the record's layout is part of the interface");
using XIrisSetActorOutlines = void(__cdecl *)(const char *source, const XIrisActorOutline *entries, uint32_t count);
