# XIris

**A modern graphics engine for Final Fantasy XI.**

XIris replaces FFXI's original Direct3D 8 renderer with a custom Direct3D 12 engine. It improves performance, movement, image quality and visibility while preserving the game's original artwork and gameplay.

XIris works directly with Ashita and Windower, with no separate launcher or custom game client. If you've used dgVoodoo, installation is familiar: drop in the files and launch FFXI as usual.

**By default, XIris keeps FFXI's original lighting.** Modern lighting, ray tracing, path tracing, DLSS and FSR are optional, and can be enabled through the in-game settings addon.

https://github.com/user-attachments/assets/87198953-4ee7-4923-b700-89a013d892e6

**[Download XIris](https://github.com/KraturLabs/XIris/releases)** (`XIris-<version>.zip`)

For virtual reality, download [XIris VR](https://github.com/KraturLabs/XIris-VR) instead. It includes XIris.

## What you get right away

These improvements work without enabling enhanced lighting or installing the settings addon.

- **High refresh rate support:** Play above 60 FPS without speeding up the game. XIris also corrects the slowdown that normally occurs between 30 and 60 FPS. By default, the frame rate limit matches your display, with G-Sync-friendly frame pacing. Actual FPS depends on your hardware.
- **Smoother movement and animations:** Camera movement, characters, mounts, animations, weapon trails and spell effects update more smoothly at higher frame rates. Map transitions and sliding menus also retain their intended speed.
- **Reduced CPU bottlenecks:** XIris reduces the CPU overhead and unnecessary GPU synchronization present in FFXI's original renderer, improving frame rates and frame times, particularly in crowded areas. These improvements work without DLSS or Frame Generation. XIris also prevents the periodic stutter caused by FFXI repeatedly searching for a controller when none is connected, while still detecting changes to connected devices.
- **High-resolution visibility fixes:** FFXI can incorrectly hide characters and NPCs that are standing in plain sight at higher resolutions. Their names disappear, and you may be unable to target or interact with them. XIris fixes the underlying visibility check.
- **Full-detail scenery:** A tree uses the same detailed model whether you're standing beside it or looking at it from across a field. Buildings, trees and other scenery no longer switch to simpler models as you move away, within the game's existing draw distance.
- **Sharper image quality:** The world is rendered at your window's full resolution, with 16x anisotropic filtering and adjustable sharpening (10% by default). Ground, roads and walls stay clearer at a distance, and names and menus are drawn separately to keep them crisp.
- **Improved visual effects:** Heat haze, water shimmer, spell distortion, magic circles and avatar glows are adapted for modern resolutions and widescreen displays, reducing blocky or incorrectly scaled effects.

The game's original circular shadows beneath characters are disabled by default. With XIris's lighting enabled, characters can cast real shadows instead. Title screens, character selection and zoning remain capped at 60 FPS.

## Optional lighting and graphics

Open the settings panel with `/xiris` in Ashita or `//xiris` in Windower. Under **Lighting**, choose Shadow Maps, Ray Tracing or Path Tracing to enable enhanced lighting, or Off to keep the original lighting. **Quality Preset** (Low, Medium, High or Ultra) sets how much the chosen lighting costs. You can also customize individual features: the lighting's own tab, named after it, holds them.

- **Sun and moon shadows.** Buildings, foliage, fences and on-screen characters cast shadows that follow the time of day. Choose crisp or soft edges. Graphics cards without ray tracing use shadow maps automatically.
- **Global illumination (GI):** Light bounces off walls and ground, brightens shaded areas and carries the colors of nearby surfaces. Skylight adds natural ambient lighting.
- **Ray-traced lamps:** Lamps, lanterns and torches illuminate their surroundings and cast shadows instead of shining through walls. Missing lamp lights are restored, and glowing crystals, including Home Points, Waypoints, Ethereal Ingresses and Veridical Confluxes, can give off light in their own colour. Existing window lights are supported too.
- **Effect Lighting:** Spells, job abilities, weapon skills, monster attacks, pets, items, crafting and glowing weapons cast colored light and shadows on nearby surfaces. A window of its own sets each kind's strength and whose effects give light (yours, other players', monsters' and NPCs'). This feature works, but is still being refined to look more natural.
- **Ambient occlusion (AO):** Adds subtle shading where surfaces meet, such as corners, underneath objects and around character equipment.
- **Day and night lighting:** Smooth sunrises and sunsets, moving shadows and adjustable nighttime darkness, while lamps retain their light.
- **Atmospheric effects:** Volumetric lighting (light shafts), god rays, optional ground mist, weather-based fog and light halos.
- **Extended light-effect draw distance:** Keeps lantern flames, glows and their fixtures visible farther away, rather than disappearing partway across a room or street.
- **Scenery surface finishes.** With path-traced surface reflections enabled and shine set by the surface, XIris uses a built-in material table for identified opaque scenery. The game’s original bump maps still provide surface detail. A contributing material pack supplies its own roughness. On reviewed mixed textures, a built-in 32 × 32 grid gives each part its own finish. XIris matches the grid to the loaded artwork, including supported NextHD repaints. Cells without an assignment, and scenery the table does not name, stay matte. The standard table targets stock textures. For NextHD, copy the supplied `material-labels-NextHD.bin` over `material-labels.bin` in the `xiris` folder before starting the game, and again after each update. Restore the standard table from the download when switching back to stock.
- **Shiny gear.** With path-traced surface reflections enabled, armour and helmets that the game makes shiny mirror their surroundings, tinted by the metal's own colour. Reflection Strength sets how much. Other clothing stays matte.
- **Material map support:** Normal and roughness maps give surfaces such as stone, sand and wood more detail in how they respond to light and reflections. Material maps work with enhanced lighting, with or without path tracing. XIris doesn't include material maps yet: for now, you provide your own.

Caves have their own brightness setting, Cave Brightness. XIris reads the game's own marker for which zones are caves, and path tracing runs in them too.

### Ray tracing, shadow maps and path tracing

XIris's ray-traced lighting checks whether light from the sun, moon and lamps reaches a surface, producing accurate shadows. Indirect light bouncing between surfaces is estimated.

**Shadow maps** give graphics cards without ray tracing sun and moon shadows. XIris draws the scenery, foliage, fences and on-screen characters from the sun's or moon's side into four maps that follow the camera, and checks each point against them instead of tracing a ray. Soft edges and light shafts work with them. Global illumination, ambient occlusion, ray-traced lamps and path tracing still need ray tracing, and the settings panel greys them. XIris picks shadow maps on its own when the card cannot ray-trace; on a card that can, choose **Shadow Maps** under **Lighting**.

**Path tracing** goes further by tracing light bounce by bounce, producing more detailed indirect lighting and reflections. It is the most demanding lighting mode, and it works with either upscaler: with DLSS, NVIDIA Ray Reconstruction removes its grain; with FSR, XIris's own grain filter does, so path tracing is not limited to NVIDIA. On Radeon RX 9000 cards and newer, AMD's FSR Ray Regeneration can remove the grain instead (an option, off by default). Path tracing uses the Upscaling tab's mode like every lighting; it needs one, so choosing it with upscaling off sets Quality. Surface reflections and water reflections (in supported areas) are optional.

### Why XIris uses its own renderer

A tree behind the camera can still cast a shadow in front of you. A lantern outside your view can still light the street. XIris renders scenery and characters from the game's own scene data and can account for scenery beyond the camera's view, rather than relying only on what's visible on screen. FFXI still controls the world, movement and gameplay.

## Upscaling and Frame Generation: NVIDIA DLSS and AMD FSR

XIris supports both NVIDIA DLSS and AMD FSR. By default it uses DLSS where your graphics card supports it and FSR otherwise, and you can choose either one in the settings.

- **Anti-aliasing at full resolution:** DLAA (DLSS) or Native AA (FSR) smooths edges without lowering the resolution.
- **Upscaling:** Quality, Balanced and Performance modes render the world at a lower resolution and reconstruct it at full size to improve performance. FSR works on any Direct3D 12 graphics card, including NVIDIA, AMD and Intel.
- **Frame Generation:** Creates additional frames between rendered frames. NVIDIA's supports 2x on the 40-series and newer, and 3x and 4x on the 50-series, with NVIDIA Reflex enabled to reduce latency. AMD's FSR Frame Generation supports 2x on any graphics card, so older NVIDIA cards and AMD and Intel cards can use frame generation too. The upscaler and the frame generator are chosen separately.
- **Reduced particle ghosting:** Helps prevent moving spells, glows and particles from leaving trails. Not used while Ray Reconstruction is removing path tracing's grain.
- **DLSS 5 (Trial):** On the Experimental tab, off by default. NVIDIA's DLSS 5 redoes the light and surfaces of the finished picture, after upscaling and before Frame Generation. XIris does not include NVIDIA's file for it, `nvngx_dlssnr.dll`, because NVIDIA has not released DLSS 5 to developers outside its partners. If you have that file, put it in the `xiris` folder beside `nvngx_dlss.dll` and restart the game. It needs an RTX 50 card. Without the file the switch is greyed and says why. It starts as NVIDIA's model makes it, with Light and Color and Detail at 100 % (the preset Full, where most DLSS 5 tools start), and the rest is yours to tune. The preset NVIDIA's Own sets them to 30 % and 70 %, as NVIDIA's own renderer does, for a subtler change. Amount goes to 800 %, Light and Color to 300 %, Detail to 150 % and Faces and Skin to 400 %, past NVIDIA's own 0 to 100 %: the picture comes apart the further you go (past those tops it breaks up), and above 100 % Amount is XIris laying DLSS 5's change on again. DLSS 5 Model picks NVIDIA's model: its default (so a newer file brings its newer model) or A, B, C or D. DLSS 5 Passes runs the model up to four times, each on the picture it just made; one is the usual advice, and each pass costs the whole time and about 1 GB of video memory again. There are NVIDIA's three looks and its own skin mask, which Faces and Skin needs. Faces and Skin starts at 0 %, because on the game's small painted faces that skin detail looks rough up close; raise it as you like. XIris's Mixing, off at first, is a set of tools for holding DLSS 5 back: the presets Faithful, Balanced and Strong, Keep XIris's Lighting (shadows and lamp light stay as XIris lit them), its colors, limits on brightening and darkening, how much characters, spells and the sky take, and Keep Bright Lights. DLSS 5 Quality lets it work on a smaller picture, which is faster. Compare shows the left half of the picture without it. Not in VR.

Names and menus remain crisp because they are drawn separately from the reconstructed world. Upscaling and Frame Generation are off by default.

## In-game settings

Alongside the graphics and lighting options, the settings addon includes adjustable render scale, sharpening, V-Sync, maximum FPS, a separate background FPS limit, an optional FPS counter and cutscene playback at 2x to 6x speed. Dialogue choices remain at normal speed while open.

Settings are saved between sessions. Hover over a setting for an explanation; unavailable options are greyed out with the reason. **XIris Graphics: Off** lets you compare against the original game's appearance.

See [Settings](docs/SETTINGS.md) for more details.

## Requirements

- Windows 10 or 11 and a Direct3D 12-compatible graphics card. Windows 10 should work but has not been tested.
- Or Linux with Proton: see [XIris on Linux](docs/LINUX.md).
- [Ashita v4](https://www.ashitaxi.com/) or [Windower 4](https://www.windower.net/). Windower support is newer and less extensively tested.
- DirectX Raytracing Tier 1.1 support for the full enhanced lighting. Without it, sun and moon shadows come from shadow maps; GI, AO, ray-traced lamps and path tracing need ray tracing. Not required for playing with the original lighting.
- A compatible NVIDIA graphics card for DLSS and NVIDIA Frame Generation. AMD FSR and FSR Frame Generation run on any Direct3D 12 graphics card, and path tracing runs with either.

**Tested so far:** NVIDIA RTX 5090 with Ashita v4, including FSR, FSR Frame Generation and path tracing with FSR. Shadow maps were also tested on integrated AMD Radeon graphics, with ray tracing switched off as on a card without it. Other AMD and Intel graphics cards have not yet been tested.

## Installation

**Renderer compatibility:** XIris replaces dgVoodoo rather than running alongside it. It is not compatible with other graphics wrappers or renderers that replace FFXI's Direct3D 8 renderer. Back up and remove any existing renderer before installing XIris.

1. Close FFXI and extract the [release archive](https://github.com/KraturLabs/XIris/releases).
2. Copy `d3d8.dll` and the `xiris` folder into the folder containing `pol.exe` or your usual game loader, such as `xiloader.exe`. The `xiris` folder holds XIris's helper, NVIDIA's and AMD's upscaling and frame generation files, the scenery material tables and XIris's shaders already compiled (`xiris\cache\shader-cache.bin`), so the first zones do not freeze while they compile. When updating, copy both over the old ones: your settings, in `xiris\settings`, are kept.
3. Launch the game as usual.

Everything XIris keeps for itself is in that `xiris` folder. Beside `d3d8.dll` it only writes its logs, `xiris.log` and `xiris-helper.log`.

Updating from 1.0.14 or before: XIris used to keep its shader cache (`shader-cache.bin`), the lamps it has learned (`lamp-places.txt`) and the headset's settings (`vr-settings.ini`) beside `d3d8.dll`. The first time the new version starts, it moves them into the `xiris` folder by itself. The old `material-labels.bin` and `material-labels-NextHD.bin` beside `d3d8.dll` are no longer used and can be deleted: the ones in the `xiris` folder are.

Updating from 1.0.8 or before: the helper and NVIDIA's and AMD's files used to sit beside `d3d8.dll`. Once the `xiris` folder is there, you can delete the old `xiris-helper.exe`, `nvngx_*.dll` and `amd_fidelityfx_*.dll` beside `d3d8.dll`.

### Optional settings addon

| | Ashita | Windower |
| --- | --- | --- |
| Copy from the archive | `addons\xiris` | `windower\xiris` |
| Copy into | Ashita's `addons` folder | Windower's `addons` folder |
| Load in-game | `/addon load xiris` | `//lua load xiris` |
| Open settings | `/xiris` | `//xiris` |
| Switch XIris's graphics off or on | `/xiris off`, `/xiris on` | `//xiris off`, `//xiris on` |
| Load automatically | Add `/addon load xiris` to your startup script | Add `lua load xiris` to `scripts\init.txt` |

XIris draws the settings panel itself, the same under Ashita and Windower; the add-on opens it and says which character is
logged in, so each character keeps their own settings (in the `xiris\settings` folder beside `d3d8.dll`). Updating from
1.0.x: copy the new `xiris.lua` over the old one and keep the folder (under Windower, the settings the old panel saved
are in its `data` folder); `xiris_rows.lua` is no longer used and can go. The old panel's settings come over by themselves
the first time the new add-on loads.

If something goes wrong, check `xiris.log` beside `d3d8.dll` (with several games open from one folder, the second writes
`xiris-2.log`, the third `xiris-3.log`, and so on). XIris locates the game code it needs at startup rather than relying on a specific client version. If a required part cannot be found, the affected feature may be unavailable.

**Zones that stay black, or crashes on zone change:** FFXI is a 32-bit program. With XIris and HD texture packs it needs the
4 GB of memory Windows gives a program marked *large-address-aware*; unmarked, it has 2 GB, and once that runs out the game
cannot load the next zone (only characters are drawn until a restart). Ashita's own `pol.exe` (in its `bootloader` folder) is
marked; Square Enix's `pol.exe`, which Windower starts, is not, and a PlayOnline update can put an unmarked copy back over a
patched one. XIris says so at start, in `xiris.log` and in the settings panel, and says on the screen when a zone could not be
loaded. To fix it, close the game, back up `pol.exe` and set its large-address-aware flag with a 4 GB patch tool (Visual
Studio's `editbin /LARGEADDRESSAWARE pol.exe` does it too). Do it again if the warning comes back after a PlayOnline update.

**If Microsoft Defender or another antivirus flags XIris:** XIris is a new, unsigned `d3d8.dll` that a game loader puts
inside FFXI, and every release is a file the antivirus has never seen. Some then block the download or remove the DLL on
a guess rather than on a match with known malware; Microsoft Defender's names for such a guess end in `!ml`. To check
that your download is the file published here, run `Get-FileHash XIris-<version>.zip` in PowerShell and compare the
result with the SHA-256 in that version's release notes. If it matches and the files are still removed, restore them
from your antivirus's quarantine and allow them there. The whole source is in this repository, and
[docs/BUILDING.md](docs/BUILDING.md) says how to build it yourself.

To remove XIris, close the game and delete `d3d8.dll`, the `xiris` folder and the logs (`xiris.log` and `xiris-helper.log`; with several games open from one folder also `xiris-2.log`, `xiris-helper-2.log` and so on). Delete `xiris.ini` too if you made one, and the optional addon, and restore your previous renderer if needed.

## Documentation

- [Settings](docs/SETTINGS.md)
- [How it works](docs/HOW-IT-WORKS.md)
- [XIris on Linux](docs/LINUX.md)
- [Building from source](docs/BUILDING.md)
- [For plugin authors: outlines around characters](docs/PLUGINS.md)
- [Changelog](CHANGELOG.md)
- [Report an issue](https://github.com/KraturLabs/XIris/issues)

## License and credits

XIris is developed by KraturLabs, together with Claude (Anthropic's AI model) in Claude Code, and is free and open-source software under the [GNU General Public License, version 3 or later](LICENSE), with the additional permissions described in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md#xiriss-licence).

**If you use XIris in your own project, please credit XIris by KraturLabs and link back to this repository.**

See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for the projects and contributors whose work helped make XIris possible, and for third-party licenses and notices.

XIris contains no game files and is not affiliated with Square Enix, NVIDIA or AMD. Check your server's rules before using it.
