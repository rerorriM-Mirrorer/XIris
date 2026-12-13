# For plugin authors: outlines around characters

XIris draws characters itself, so a plugin that outlines characters by hooking the game's own drawing finds nothing to
hook. Instead it can hand XIris a list each frame, and XIris draws the outlines.

`d3d8.dll` exports one function. The header is [`src/native/xiris_outline_api.h`](../src/native/xiris_outline_api.h):

```cpp
struct XIrisActorOutline {
    uint32_t actor;      // the character's actor pointer, as a number (XIris never reads through it)
    uint32_t serverId;   // its server id; both must match
    uint32_t argb;       // the outline's colour; alpha is its opacity
    float pixels;        // how far out it reaches, in pixels of the game's window (0 to 16)
    uint32_t samples;    // how many copies round the circle (1 to 16): more is rounder
};
void __cdecl XIrisSetActorOutlinesV1(const char *source, const XIrisActorOutline *entries, uint32_t count);
```

- Find it with `GetProcAddress(GetModuleHandleW(L"d3d8.dll"), "XIrisSetActorOutlinesV1")`. Without XIris it is not there.
- Each frame, call it with your name as `source` and every character you want outlined. XIris copies the list.
- Each caller's list is kept apart, so several plugins can use it at once. A count of 0 clears your list. A list that is
  not sent again goes away after two frames.
- XIris draws the outline as a plugin would on the game's own renderer: the body copied `pixels` away in `samples`
  directions, never over the body itself or over anything in front of it. It goes under names and the game's interface.

Limits:
- Only characters XIris draws itself, only on the screen (not in the headset), and only with XIris Graphics on.
- Every outline in a frame uses the largest `pixels` and `samples` any entry asks for. Colours and opacity are per
  character.
- If two plugins outline the same character, the one that sent its list first is used.
- Up to 8 callers, and up to 4096 entries in a list.

An Ashita add-on can call it too, through LuaJIT's `ffi` (`ffi.load('d3d8')` returns the loaded `d3d8.dll`).

The interface comes from benjaminrclayton's [pull request #137](https://github.com/KraturLabs/XIris/pull/137), written
for HeadsUp.
