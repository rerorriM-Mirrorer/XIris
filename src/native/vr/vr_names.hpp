#pragma once
#include "d3d8.hpp"
#include <vector>

namespace xi12::native {
struct CharacterEyeAnswer;
// The game's own name renderer, run separately for each viewer. No glyph cache,
// copied names, changed targeting, or changed actor membership.
class VrNames {
public:
    using Render = void (*)(void *, VrNames &);
    bool init(void *owner, Render render);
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
    void frame(bool enabled, bool names = true) { enabled_ = enabled; names_enabled_ = names; }
    bool per_eye() const { return render_ != nullptr; }   // (with a scope only: init_scope)
    bool drawing() const { return drawing_; }
    bool cursor_owned() const { return cursor_slot_ != 0; }
    bool cursor_scope() const { return cursor_scope_; }
    bool cursor_sprite() const { return cursor_sprite_; }
    // The game's name pass for eye `eye` (its view and projection; `reference`: the game's camera). Each name is laid out
    // as a card: the game projects it with `card_view` (from the game camera's place, turned toward the name, upright as
    // that camera is) and `card_projection` (the eye's, centred), so its glyphs' pixels are a flat card at the name's place
    // in the world, which Device maps into the eye (its name card). The pass starts from the game's camera; each card
    // camera stays set until the next name's (the game lays a name's glyphs out with the camera after projecting it).
    // In an earlier version the names were laid out in each eye's own pixels: upright in the eye and a fixed size there, so
    // they slid around their character whenever the head tilted, turned or moved.
    void draw_eye(const D3DMATRIX &view, const D3DMATRIX &projection, const D3DMATRIX &reference, unsigned eye);
    uint64_t passes = 0, candidates = 0, glyphs = 0, ticks = 0;
    uint64_t cursor_draws = 0;
    uint64_t labels = 0;
    uint64_t unavailable = 0, hidden = 0, conditional = 0, visible = 0, unsupported_methods = 0;
    float labelscale = 1, cursorscale = 1;
    uint64_t anchor_serial = 0;   // a name projected (its card below)
    float anchor_world[3]{};
    D3DMATRIX eye_view{}, eye_projection{}, card_view{}, card_projection{};
private:
    using NameProject = uint8_t (__stdcall *)(const float *, int *);
    static uint8_t __stdcall name_project_hook(const float *,int *);
    NameProject name_project_ = nullptr;
    uintptr_t name_project_call_ = 0;
    void init_cursor(const struct ClientText &);
    void draw_cursor();
    const CharacterEyeAnswer *eye_answer(uintptr_t actor);
    void condition(const CharacterEyeAnswer *);
    static void __fastcall cursor_hook(uintptr_t, void *);
    static uint32_t __fastcall cursor_color_hook(uintptr_t,void *,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t);
    static void __fastcall cursor_sprite_hook(uintptr_t,void *,int,int,float,float,uint32_t,uint32_t,uint32_t,uint32_t);
    using Pass = uint8_t (__cdecl *)();
    static uint8_t __cdecl pass_hook();
    static uint8_t __cdecl scope_hook();
    Scope scope_ = nullptr;
    Anchor anchor_ = nullptr;
    static void loop_hook();
    static void __cdecl loop_eye();
    static VrNames *live_;
    Pass pass_ = nullptr;
    std::vector<uintptr_t> slots_;
    uintptr_t loop_ = 0;
    uint8_t loop_saved_[6]{};
    uintptr_t head_ = 0;
    uint32_t next_ = 0, hide_ = 0, draw_slot_ = 0;
    uint32_t game_depth_ = 0, name_flags_ = 0;
    float game_depth_limit_ = 0;
    uintptr_t native_name_ = 0;
    unsigned eye_ = 0;
    D3DMATRIX reference_{};   // the game's camera this eye's pass (draw_eye): the names' card cameras start from it
    using Matrix = D3DMATRIX *(__cdecl *)();
    Matrix view_ = nullptr, projection_ = nullptr;
    uintptr_t cdx_ = 0;
    uint32_t cdx_world_ = 0, cdx_view_ = 0, cdx_projection_ = 0;
    void *owner_ = nullptr;
    Render render_ = nullptr;
    bool enabled_ = false, drawing_ = false, timing_ = false;
    bool names_enabled_ = true;
    using CursorDraw = void (__thiscall *)(uintptr_t);
    using CursorColor = uint32_t (__thiscall *)(uintptr_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t);
    using CursorProject = uint8_t (__thiscall *)(uintptr_t,int16_t *,int16_t *,uint8_t);
    using Sprite = void (__thiscall *)(uintptr_t,int,int,float,float,uint32_t,uint32_t,uint32_t,uint32_t);
    CursorDraw cursor_draw_ = nullptr;
    CursorColor cursor_color_ = nullptr;
    CursorProject cursor_project_ = nullptr;
    Sprite sprite_ = nullptr;
    uintptr_t cursor_slot_ = 0, cursor_color_call_ = 0, target_manager_ = 0, cursor_object_ = 0;
    uintptr_t cursor_sprite_calls_[2]{};
    uint32_t cursor_frame_ = 0, cursor_textures_ = 0, cursor_secondary_ = 0, target_actor_ = 0, target_sub_ = 0;
    uint32_t secondary_color_ = 0;
    bool cursor_scope_ = false, cursor_sprite_ = false;
};
}
