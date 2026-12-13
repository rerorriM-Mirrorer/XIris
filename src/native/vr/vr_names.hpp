#pragma once
#include "d3d8.hpp"
#include <vector>

namespace xi12::native {
// The game's own name pass, its draws marked for the owner (names in the eyes, names after the look's copy). No glyph
// cache, copied names, changed targeting, or changed actor membership.
class VrNames {
public:
    // Only the name pass's dispatch slot, so the owner can mark the pass's draws (true again when it is already so). No code
    // bytes change; the game's pass runs once, unchanged, between begin and end.
    using Scope = void (*)(void *, bool begin);
    bool init_scope(void *owner, Scope scope);
    // Flat, after init_scope: each name's place as the game projects it (`world`, its screen place seen or not), from the
    // projection call the pass makes for each name, before its glyphs are drawn (frame generation moves each made frame's
    // names by their own place's motion). The call itself is the game's, unchanged.
    using Anchor = void (*)(void *, const float *world, bool seen);
    bool init_anchors(Anchor anchor);
    void shutdown();
private:
    using NameProject = uint8_t (__stdcall *)(const float *, int *);
    static uint8_t __stdcall name_project_hook(const float *,int *);
    NameProject name_project_ = nullptr;
    uintptr_t name_project_call_ = 0;
    using Pass = uint8_t (__cdecl *)();
    static uint8_t __cdecl scope_hook();
    Scope scope_ = nullptr;
    Anchor anchor_ = nullptr;
    static VrNames *live_;
    Pass pass_ = nullptr;
    std::vector<uintptr_t> slots_;
    void *owner_ = nullptr;
};
}
