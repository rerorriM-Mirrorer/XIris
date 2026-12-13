#pragma once
// HDR output (HDR10). While Windows shows HDR on the screen the window is on and the setting asks for it, the swap chain
// takes 10-bit pictures in the HDR10 encoding (BT.2020 colours, the PQ brightness curve) and every finished frame goes in
// through one pass (Renderer::to_screen): the game's picture read as a gamma 2.2 screen shows it, its white at paper
// white (the setting, else Windows' own SDR content brightness), so the interface and chat look as on an SDR screen.
// Otherwise the plain copy as before.
#include <windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

namespace xi12::native {
struct ScreenHdr {
    bool found = false;   // the window's screen was found among the graphics cards' outputs
    bool on = false;      // Windows shows HDR there
    float peak = 0;       // its brightest, in nits, as it reports it
    float white = 0;      // Windows' SDR content brightness there, in nits (0: not known)
};

class ScreenWatch {
public:
    // True when the window is on another screen than at the last call, or Windows' displays changed since (HDR switched on
    // or off, a screen added: DXGI's factory no longer current); the first call too. Cheap enough for every frame.
    bool changed(HWND window);
    // The window's screen as Windows has it now.
    ScreenHdr now(HWND window);
private:
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory_;
    HMONITOR monitor_ = nullptr;
};
}
