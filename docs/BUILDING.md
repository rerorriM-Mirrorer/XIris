# Building

You need Visual Studio 2022 (or its Build Tools) with C++ and CMake, the Windows SDK 10.0.26100 or newer, Git and PowerShell 7.

```powershell
scripts\Get-Dlss.ps1   # once: NVIDIA's DLSS SDK into third_party\dlss (about 200 MB)
scripts\Get-Fsr.ps1    # once: AMD's FidelityFX SDK (FSR) into third_party\fidelityfx (about 100 MB)
scripts\Build.ps1
```

The result is in `build\renderer\RelWithDebInfo`: `d3d8.dll` (32-bit) and `xiris-helper.exe` (64-bit). Without the DLSS SDK
XIris builds without DLSS, and without AMD's SDK without FSR. NVIDIA's `nvngx_dlss.dll` is in
`third_party\dlss\lib\Windows_x86_64\rel`, AMD's DLLs (`amd_fidelityfx_*_dx12.dll`: the loader, the upscaler, frame
generation and Ray Regeneration) in `third_party\fidelityfx\Kits\FidelityFX\signedbin`; Build.ps1 copies them beside the helper.
The renderer starts the helper from an `xiris` folder beside `d3d8.dll` (the download's layout, made by
`scripts\Package.ps1`), or, without one, from beside `d3d8.dll` itself (the build's layout). It reads the material
tables (`material-labels.bin`) the same way: from the `xiris` folder, else from beside `d3d8.dll`.
An SDK copy fetched before Ray Regeneration was added builds without it; `git -C third_party\fidelityfx sparse-checkout add
/Kits/FidelityFX/denoisers/include/ /Kits/FidelityFX/signedbin/amd_fidelityfx_denoiser_dx12.dll` adds it.

Each compile takes under 1 GB of RAM and builds run one per CPU thread, below normal priority. Builds of different folders
may run at the same time; two builds of one folder share its `build` folder and can clash.

## Packaging

```powershell
scripts\Package.ps1 -Version 1.0.15 -ShaderCache <folder>\shader-cache.bin
```

This makes the download in `build\package` from the last build and a clean checkout. It needs the DLSS SDK and AMD's SDK.

`-ShaderCache` is the `shader-cache.bin` the download carries in `xiris\cache`. The renderer writes that file, in
`xiris\cache` beside `d3d8.dll`, as it compiles each shader for the first time, which holds the game for a moment, and
reads it at every later start. Fill it with this build: copy the build into a game folder with no `shader-cache.bin`
(none in `xiris\cache`, and none beside `d3d8.dll` from 1.0.14 or before, which would be brought over), and play a town, open
fields, a harbour and a zone with open water (Bibiki Bay). Do it with the Lighting at Off, at Ray Tracing with each
Quality Preset, and at Path Tracing, then close the game. The more of this the fill meets, the fewer shaders a player's
first start compiles inside frames: a fill at Off and High alone left a start with Path Tracing in Bibiki Bay compiling
6 of them (160 ms of held frames), the fuller one 2 (8 ms). Shaders it did not meet still compile once on a player's
PC, as before.

## Tests

```powershell
scripts\Test.ps1
```

This builds and runs the offline tests. `-NoHelper` leaves out the only one that uses the graphics card. The tests that
search the game's code need unpacked images of `FFXiMain.dll`, which are not distributed: pass yours with `-ClientImages`,
or name them in the environment variable `XIRIS_CLIENT_IMAGES` (separated by `;`) to have every run use them. The shader
translator's test (`tests\sm1test`) runs where the old DirectX runtime's `d3dx9_43.dll` is installed, and the Windower
add-on's test (`tests\xiris-windower-addon-test.lua`) where `luajit` is on the path.

GitHub runs `scripts\Test.ps1 -NoHelper` on every pull request (`.github\workflows\tests.yml`). Its machine has no
graphics card and no game, so the helper's test and the tests that search the game's code run on a developer's PC only.
The workflow installs the old DirectX runtime and LuaJIT first, and there a test left out for want of either counts as
failed, so the shader translator's and the Windower add-on's tests run on every pull request.

## Layout

| Path | What |
|---|---|
| `src/d3d8` | The DLL's entry points and `IDirect3D8`, from d3d8to9 |
| `src/front` | Settings file, log, where XIris keeps its files (`file_layout.hpp`), and patching the game's code |
| `src/native` | The renderer: Direct3D 8 on Direct3D 12 |
| `src/native/vr` | Drawing for a headset, used by XIris VR. Off unless XIris VR turns it on |
| `src/rtworker` | The 64-bit helper: ray-traced lighting, DLSS and FSR |
| `src/scene` | Model and animation formats |
| `src/vr` | What the renderer and a headset program share |
| `src/native/panel` | The settings panel, drawn by the renderer with Dear ImGui: its tabs and rows (`panel_rows.cpp`), saving and input (`panel.cpp`), and localization (`panel_i18n.cpp`) |
| `lang` | Panel translation files (`zh-CN.txt`, `ja.txt`), packaged into `xiris\lang` |
| `addons/xiris` | The Ashita add-on: passes `/xiris` to the panel and says which character is logged in |
| `addons/windower/xiris` | The same under Windower 4, through the command file |
| `tests` | Offline tests |
