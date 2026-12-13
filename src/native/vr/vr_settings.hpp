#pragma once
#include <cstdint>
#include <string>
namespace xi12::native {
// Stable x86 LuaJIT FFI interface; get requires the exact byte size.
struct VrOptions {
    float ui_dist=1.5f,ui_size=70,ui_down=10,labelscale=1,cursorscale=1;
    float level=0,follow=0,scale=1,menu_width=3440,menu_height=1440;
    float zoom=1;   // Page Up/Page Down move the eyes toward the character (vr_zoom_forward)
    uint32_t revision=0,recenter=0,restart=0;
};
static_assert(sizeof(VrOptions)==56);
void vr_settings_init(const std::wstring &path,const VrOptions &defaults={},const std::wstring &command_path={});
bool vr_settings_poll(VrOptions &cached);
// The game windows the headset's own HUD replaces (UiWindows::Part bits): "hud_hide N", set by the HUD add-on while it
// runs, never saved.
uint32_t vr_hud_hidden();
// Measurement only, never saved: bits switch off one part of a VR frame so its cost can be read from frame timing.
// 1 flat draw of anything also drawn to the eyes, 2 eye draws, 4 menu panel draws, 8 copy to the presenter, 16 name labels,
// 32 (with 1) also leave the flat target unbound for those draws, so the eye target stays bound between them.
uint32_t vr_debug_skip();
// Second measurement mask: skip eye draws of a kind. 1 blended, 2 shader-driven, 4 no depth writes, 8 name labels,
// 16 owned characters, 32 sky cards and sky dome. Returned in the high 16 bits of vr_debug_skip().
}
extern "C" __declspec(dllexport) int __cdecl xi12_vr_command(const char *);
extern "C" __declspec(dllexport) int __cdecl xi12_vr_settings(xi12::native::VrOptions *,unsigned bytes);
