# XIris: licence, credits and third-party notices

XIris's own licence and its additional permissions, whose work XIris builds on, and the notices of the code and libraries
it contains.

## XIris's licence

XIris
Copyright (C) 2026 KraturLabs

This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License
as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version, with
the additional permissions below (GNU GPL section 7).

This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License along with this program ([LICENSE](LICENSE); `licenses\XIris.txt`
in a download). If not, see <https://www.gnu.org/licenses/>.

SPDX-License-Identifier: `GPL-3.0-or-later` (with the additional permissions below)

### Additional permissions under GNU GPL version 3 section 7

They apply to every part of XIris that is under the GPL. Whoever conveys a modified version may remove them from their version,
as section 7 allows.

1. **NVIDIA DLSS.** If you modify this Program, or any covered work, by linking or combining it with the NVIDIA DLSS SDK or
   NVIDIA NGX SDK (or a modified version of either), including NVIDIA's NGX library (such as `nvsdk_ngx_s.lib`) and
   NVIDIA's DLSS runtime libraries (such as `nvngx_dlss.dll`, `nvngx_dlssd.dll` and `nvngx_dlssg.dll`), containing parts
   covered by the terms of NVIDIA's licence for them, the licensors of this Program grant you additional
   permission to convey the resulting work. NVIDIA's software stays under NVIDIA's licence: this permission does not put it
   under the GPL, and its source code is not part of the Corresponding Source of such a combination.

2. **AMD FidelityFX (FSR).** If you modify this Program, or any covered work, by linking or combining it with AMD's
   FidelityFX SDK (or a modified version of it), including AMD's signed runtime libraries such as
   `amd_fidelityfx_loader_dx12.dll`, `amd_fidelityfx_upscaler_dx12.dll` and `amd_fidelityfx_framegeneration_dx12.dll`, containing parts covered by the terms of AMD's
   licence for them, the licensors of this Program grant you additional permission to convey the resulting work. AMD's
   software stays under AMD's licence: this permission does not put it under the GPL, and its source code is not part of
   the Corresponding Source of such a combination.

3. **The game, and the programs it runs with.** If you modify this Program, or any covered work, by linking or combining it
   with (a) the FINAL FANTASY XI or PlayOnline client software, (b) a program that starts the game or loads into it, such as
   a bootloader, Ashita or Windower, together with the plugins and addons they load, (c) Microsoft's Direct3D shader
   compiler libraries (`d3dcompiler_47.dll`, `dxcompiler.dll`, `dxil.dll`), or (d) a graphics card's driver and the
   libraries it installs (such as NVIDIA's `nvapi.dll`), where none of these is itself based on the Program
   (each an "Independent Module"), the licensors of this Program grant you additional permission to convey the resulting
   work, with each Independent Module under its own terms, provided that you convey the Program's part under this License.

### What is under which licence

| Path | Licence |
|---|---|
| Everything not listed below | GPL-3.0-or-later with the permissions above, Copyright (C) 2026 KraturLabs |
| `src/d3d8/source/` (the DLL's entry points and `IDirect3D8`) | From d3d8to9 by Patrick Mours, BSD 2-Clause; XIris's changes GPL-3.0-or-later |
| `src/scene/cloth.cpp`, `cloth.hpp`, their cases in `tests/scene-registry-test.cpp`, the bounds test in `src/native/scenery_assets.cpp`, the material pack's reader in `src/native/material_pack.cpp` and `material_maps.cpp` | Ported from Vana Client, MIT, Copyright (c) 2026 Lenon Kitchens; XIris's changes GPL-3.0-or-later |
| `src/native/game_smooth.cpp` | Rebuilt from TrueFPS's smooth mode, MIT, Copyright (c) 2026 SQLCommit; XIris's changes GPL-3.0-or-later |
| `src/native/game_waits.cpp`, and `PacedCountdown` in `game_clock.hpp` | Rebuilt from TrueFPS's waits and caret pacing, MIT, Copyright (c) 2026 SQLCommit; XIris's changes GPL-3.0-or-later |
| `GameStep` in `src/native/game_clock.hpp`, `src/native/game_time.cpp`, and the cutscene patterns in `client_discovery.cpp` | Rebuilt from TrueFPS's frame step and cutscene speed-up, MIT, Copyright (c) 2026 SQLCommit; XIris's changes GPL-3.0-or-later |
| `sharpened` in `src/native/look_passes.cpp` | Follows AMD's FidelityFX CAS, MIT, Copyright (c) 2017-2019 Advanced Micro Devices, Inc.; XIris's changes GPL-3.0-or-later |
| `src/native/screen_vrr.cpp` (NVAPI's function IDs and structure layouts) | From NVAPI's headers, MIT, Copyright (c) 2019-2026 NVIDIA CORPORATION & AFFILIATES; the rest GPL-3.0-or-later |
| `third_party/imgui/` | Dear ImGui by Omar Cornut, MIT, Copyright (c) 2014-2025 Omar Cornut |
| `third_party/dlss/` | NVIDIA's licence. Not in the repository: `scripts/Get-Dlss.ps1` downloads it |
| `third_party/fidelityfx/` | AMD's licence. Not in the repository: `scripts/Get-Fsr.ps1` downloads it |

The texts of those licences are under [Third-party notices](#third-party-notices) and in `licenses/`; whose work XIris
builds on is under [Credits](#credits).

### Source code

XIris's source code, the Corresponding Source of every download, is at <https://github.com/KraturLabs/XIris>.

## Credits

XIris is by KraturLabs, developed together with Claude, Anthropic's AI model, in Claude Code. It builds on the work of the
people and projects below. "Ported" means XIris contains their code,
or code rebuilt from it: their licences and full notices are under [Third-party notices](#third-party-notices), and the
files are listed under [What is under which licence](#what-is-under-which-licence). "Referenced" means XIris took ideas, findings or values from them and
wrote its own code.

### Ported

| Project | By | What XIris takes | Licence |
|---|---|---|---|
| [d3d8to9](https://github.com/crosire/d3d8to9) | Patrick Mours (crosire) | The DLL's entry points and the `IDirect3D8` object | BSD 2-Clause |
| [Vana Client](https://github.com/lenonk/vana-client) | Lenon Kitchens | Portions of the cloth simulation and its tests, scenery visibility testing, material pack loading and texture matching | MIT |
| [TrueFPS](https://github.com/SQLCommit/TrueFPS) | SQLCommit | Smooth motion at any frame rate, the frame's step, the game's waits and the chat caret kept to the clock, and the cutscene speed-up's detection | MIT |
| [FidelityFX CAS](https://github.com/GPUOpen-Effects/FidelityFX-CAS) | AMD | The sharpening's arithmetic | MIT |
| [NVAPI](https://github.com/NVIDIA/nvapi) | NVIDIA | The function IDs and structure layouts for the screen's variable refresh and frame pacing checks | MIT |

Two of the findings XIris uses through TrueFPS are ones TrueFPS credits to others: the signature of the game's frame-limit
setter from atom0s's fps add-on for Ashita (GPL-3.0-or-later), and the cutscene detection from Spiken's and atom0s's fastcs.

### Contributed

| Who | What |
|---|---|
| [AssortedGoods](https://github.com/AssortedGoods) | Cel Shading: the outlines and flat tones, sent as a patch in [issue #4](https://github.com/KraturLabs/XIris/issues/4) |
| [benjaminrclayton](https://github.com/benjaminrclayton) | [Outlines for plugins](docs/PLUGINS.md): the interface (its record, and a list handed over each frame), from [pull request #137](https://github.com/KraturLabs/XIris/pull/137) for HeadsUp |

### Libraries

- **NVIDIA DLSS SDK** (NVIDIA): DLSS Super Resolution and DLAA, DLSS Ray Reconstruction and DLSS Frame Generation, called
  through NVIDIA's NGX. NVIDIA's libraries are in the download under the NVIDIA RTX SDKs License.
- **DirectXMath** (Microsoft, MIT), from the Windows SDK.
- **Dear ImGui** (Omar Cornut, MIT): the settings panel's windows and widgets.

### Runs with

[Ashita v4](https://www.ashitaxi.com/) and [Windower 4](https://www.windower.net/): XIris's small add-ons for them open the
settings panel and say which character is logged in. None of their code is in XIris.

### Referenced

| Project | By | What XIris referenced | Licence |
|---|---|---|---|
| [VanaCore](https://github.com/CatsAndBoats/VanaCore) | Vekien | Its findings that frame generation's frames shown from the game's own queue reach the screen late and in pairs, and that the game must stay at 60 frames a second outside the world; the darker nights' ratios; the floors' shine rules; the screen streaks | GPL-3.0-or-later |
| [XI on Anything](https://github.com/rubymatrix/xi-on-anything) | Joshua Tyree | The screen streaks, and the lamp halos worked out without rays | MIT |
| [RTX Remix](https://github.com/NVIDIAGameWorks/dxvk-remix) | NVIDIA | Its shadow terminator softening and its values, on the sun-lit scenery | MIT and zlib |

### Published methods

- Randima Fernando, "Percentage-Closer Soft Shadows", 2005: the soft shadow edges.
- Zander Majercik, Jean-Philippe Guertin, Derek Nowrouzezahrai and Morgan McGuire, "Dynamic Diffuse Global Illumination
  with Ray-Traced Irradiance Fields", 2019: reading the bounce light's meters.
- Matt Jen-Yuan Chiang, Yining Karl Li and Brent Burley, "Taming the Shadow Terminator", 2019: the softening RTX Remix
  builds on.

## Third-party notices

XIris contains code from, or follows the code of, the projects below. Their licences apply to that code. The download also
contains NVIDIA's and AMD's libraries, under their own licences (the last two sections). Whose work XIris builds on, and
how, is under [Credits](#credits).

### d3d8to9

The DLL's entry points and the `IDirect3D8` object in `src/d3d8` are what is left of d3d8to9
(https://github.com/crosire/d3d8to9, commit `6cdb8a8`).

Copyright (C) 2015 Patrick Mours. All rights reserved.

Redistribution and use in source and binary forms, with or without modification, are permitted provided that the following conditions are met:

  * Redistributions of source code must retain the above copyright notice, this list of conditions and the following disclaimer.
  * Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following disclaimer in the documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

### Vana Client

https://github.com/lenonk/vana-client, commit `685eb120ad093be1136c36c04806c074d946c431`. The cloth simulation
(`src/scene/cloth.cpp`) and its test cases (`tests/scene-registry-test.cpp`) are ported from its `client/cloth.rs`. The scenery bounds test
(`src/native/scenery_assets.cpp`) follows its `render/cull.rs` and `render/zone.wgsl`. The material maps
(`src/native/material_pack.cpp`, `material_maps.cpp`, and `bend` in `scenery_renderer.cpp`) follow its `material.rs`, `dat/zone.rs`
(`Texture::content_key`), `dat/texmip.rs` and `render/zone.wgsl` (commit `2c7fd37c`), so XIris can read Vana Client's material pack;
the pack itself is not part of XIris.

MIT License

Copyright (c) 2026 Lenon Kitchens

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

### TrueFPS

https://github.com/SQLCommit/TrueFPS, version 1.3 (commit `ef24055`). Smooth motion (`src/native/game_smooth.cpp`) rebuilds its
smooth mode for XIris: which of the game's routines read its tick, where they are (its patterns, offsets and constants), how
each is re-timed, and the arithmetic of each (the per-frame values, the stubs' work, the entity, trail, cutscene, counter and
gust clocks). The frame's step (`GameStep` in `src/native/game_clock.hpp`: the last four frames' mean, each at most 20 60ths),
the game's waits counted in frames (`src/native/game_waits.cpp` and `PacedCountdown` in `game_clock.hpp`: the connection
timeout, the logout's wait, the camera's collision refresh, the chat caret and four menu cursors) and the cutscene speed-up's
reading of the game's local event flag and paused menus (`src/native/game_time.cpp` and its patterns in
`src/native/client_discovery.cpp`, which TrueFPS credits to Spiken and atom0s's fastcs) come from it too.

MIT License

Copyright (c) 2026 SQLCommit

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

### AMD FidelityFX CAS

https://github.com/GPUOpen-Effects/FidelityFX-CAS, version 1.20190610. The window pass's sharpening (`sharpened` in
`src/native/look_passes.cpp`) follows CAS's arithmetic: the neighbourhood's headroom, its square root, and the peak between
-1/8 and -1/5.

Copyright (c) 2017-2019 Advanced Micro Devices, Inc. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation
files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy,
modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

### NVAPI

https://github.com/NVIDIA/nvapi, release R620. The screen's variable refresh and frame pacing checks
(`src/native/screen_vrr.cpp`) carry NVAPI's function IDs and the layouts of its structures from `nvapi.h` and
`nvapi_interface.h`, and call the NVIDIA driver's own `nvapi.dll`, which is not in the download.

SPDX-FileCopyrightText: Copyright (c) 2019-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
SPDX-License-Identifier: MIT

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.

### DirectXMath

https://github.com/microsoft/DirectXMath, as the Windows SDK has it (not in this repository). Its inline functions are
compiled into `d3d8.dll`.

The MIT License (MIT)

Copyright (c) Microsoft Corporation.

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

### Dear ImGui

The settings panel's windows and widgets in `third_party/imgui` are Dear ImGui (https://github.com/ocornut/imgui, docking
branch, commit `a28cb615`, version 1.92.3 WIP), compiled into `d3d8.dll` unchanged.

The MIT License (MIT)

Copyright (c) 2014-2025 Omar Cornut

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

### NVIDIA DLSS

XIris uses the NVIDIA DLSS SDK (https://github.com/NVIDIA/DLSS, version 310.9.16), which is not part of this repository:
`scripts/Get-Dlss.ps1` fetches it. The download's `xiris` folder contains three of NVIDIA's libraries from it, unmodified
and with NVIDIA's signature: `nvngx_dlss.dll` (DLSS Super Resolution and DLAA), `nvngx_dlssd.dll` (DLSS Ray
Reconstruction) and `nvngx_dlssg.dll` (DLSS Frame Generation). `xiris-helper.exe` contains NVIDIA's NGX library and NGX's
helper functions, through which it calls all three.

Those parts are Copyright (c) NVIDIA Corporation and are licensed to you by NVIDIA under the NVIDIA RTX SDKs License
(`licenses/NVIDIA-RTX-SDKs-License.txt` in the download), not under XIris's licence. Among its terms: they are only for
systems with NVIDIA graphics cards (its supplement, section 1); you may not reverse engineer, decompile or disassemble them,
or remove their notices (section 4a); you may not modify them, or distribute them on their own, apart from XIris (section
4b); you may not get around their technical limits or security (section 4d), or use them in a way that would put them
under an open-source licence (section 4e); NVIDIA gives no warranty for them (sections 10 and 11); and U.S. export law
applies to them (section 15). Whoever passes the download on passes these files on under that licence too.

The notices for third-party software in NVIDIA's DLSS libraries are in `licenses/DLSS-third-party.txt`.

NVIDIA, DLSS, GeForce and RTX are trademarks and/or registered trademarks of NVIDIA Corporation in the U.S. and other
countries. NVIDIA does not sponsor or endorse XIris.

### AMD FidelityFX (FSR)

XIris uses AMD's FidelityFX SDK (https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK, v2.4.0), which is not part of this
repository. The download's `xiris` folder contains AMD's signed `amd_fidelityfx_loader_dx12.dll`,
`amd_fidelityfx_upscaler_dx12.dll`, `amd_fidelityfx_framegeneration_dx12.dll` and `amd_fidelityfx_denoiser_dx12.dll` (FSR
Ray Regeneration), and `xiris-helper.exe` is built with the SDK's API headers. Those parts are Copyright (C) Advanced Micro Devices, Inc. and under AMD's
licence for the SDK (`licenses/AMD-FidelityFX-License.md` in the download), not XIris's licence. AMD and FidelityFX are
trademarks of Advanced Micro Devices, Inc. AMD does not sponsor or endorse XIris.
