#pragma once
// The settings panel, drawn by the renderer itself over the game: the same panel under Ashita, under Windower and with
// neither. Its tabs and rows are panel_rows.cpp's; it changes settings through the renderer's own commands
// (xi12_look_command) and reads them back from its values (xi12_look_values), as the add-ons did. The add-ons only pass
// "/xiris" on ("panel ..." commands) and say which character is logged in, so each keeps their own settings.
//
// Drawing: ImGui, through the device's own Direct3D 8 calls at the start of Present (device.cpp draw_panel), so it lands
// where Ashita's and Windower's own overlays do, the headset's menu panel included. Input: the game window's mouse
// messages as FFXI's own message loop takes them (its import of PeekMessageA), where those for the panel are kept from
// the game.
#include <windows.h>
#include <string>

struct ImDrawData;

namespace xi12::panel {
// At CreateDevice: the game's window and the folder beside d3d8.dll (settings in its xiris\settings\).
void init(HWND window, const std::wstring &dll_folder);
void shutdown();
// Once a frame at Present, the interface `width` x `height` pixels (the back buffer): this frame's windows, or nullptr when
// none shows (nothing is drawn or read then).
ImDrawData *frame(unsigned width, unsigned height);
// "panel ..." (xi12_look_command, without "panel"): 1 when understood. Done at the next frame, whatever thread asks.
//   ""  open or close         "hide"  close          "<tab word>"  open on a tab ("sun", "pt", "vr", ...)
//   "on", "off" (or "graphics on|off"), "cel on|off", "pt on|off", "preset off|low|medium|high|ultra": that setting, kept
//   "fps"  the FPS counter    "character <name>"     the character logged in (their saved settings)
//   "import <folder>"  the settings an older add-on saved there (settings.txt, characters\*.txt), where none are here yet
int command(const char *words);
// A character has logged in and what they saved has been sent to the renderer: from then the look in use is a
// player's (before the first login it is XIris's start look).
bool character_applied();
}
