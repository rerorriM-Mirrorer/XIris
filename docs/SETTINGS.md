# Settings

Use the panel: `/xiris` in Ashita or `//xiris` in Windower opens and closes it, `/xiris <tab>` opens it on a tab
(`/xiris dlss`, `/xiris vr`), `/xiris effects` opens it with the Effect Lighting window, `/xiris fps` shows the FPS counter. XIris draws the panel itself, so it is the same under
Ashita and Windower; the small `xiris` add-on only passes the command on and says which character is logged in. The
panel shows what your PC can use; a row that cannot act is greyed with the reason beside it. What you change is
remembered **for each character**, in `xiris\settings\characters\<name>.txt` beside `d3d8.dll`, and applied whenever that
character logs in (before you log in, changes last until you do: not saved). Hover over the `?` after a setting's name to
see what it does. A setting changed from its preset's value shows a reset mark (↺) after it: click it, or right-click the
setting, to put it back. **Reset to Defaults**, at the bottom, puts every setting
back at once (it asks first); the VR tab's headset placement settings are kept. **Copy From**, beside it, gives this
character another character's look. This character keeps its own frame rate, upscaling, DLSS, frame generation and VR
settings, and HDR's switch and its two brightness values, as with a settings code. Path tracing always runs with an
upscaling mode, so copying a path-traced look turns one on (Quality) where none was. While the mouse is over the panel, its clicks and wheel stay with the panel and
never reach the game. Where you drag the panel is kept in `xiris\settings\panel-layout.ini`.

A few settings also switch from the chat, without opening the panel (in Windower, `//xiris`). Each is kept for the
character, as a click in the panel is, and reaches only the game it is typed in:

| Command | Setting |
| --- | --- |
| `/xiris off`, `/xiris on` (or `/xiris graphics off`, `on`) | XIris Graphics. Off shows the game's own picture: everything XIris adds waits, except V-Sync, HDR, Max FPS, Background FPS, Cutscene Speed and Maximum LOD |
| `/xiris preset off`, `low`, `medium`, `high`, `ultra` | Quality Preset. `off` sets Lighting to Off (the game's own lighting); the preset picked before stays under it |
| `/xiris pt off`, `/xiris pt on` | Lighting: `on` picks Path Tracing, `off` goes back to Ray Tracing. Where path tracing cannot run, the panel's top says what it needs |
| `/xiris cel off`, `/xiris cel on` | Cel Shading |
| `/xiris hdr off`, `/xiris hdr on` | HDR, while Windows' HDR is on for the screen |

Several games at once (multiboxing) each keep their own settings: a change in one game never reaches another, even when
they all start from the same folder. A character who has no saved settings yet starts from the look saved before XIris
saved per character (`settings.txt`, in the same folder), without its frame rate, upscaling, DLSS and frame generation.
Only the first game started from a folder starts XIris's lighting and DLSS ahead of login, when the last game there
used them; the others start them once their own character's settings ask for them.

Updating from 1.0.x, where the add-ons drew the panel: the settings they saved (Ashita's `config\addons\xiris`,
Windower's `addons\xiris\data`) come over by themselves the first time the new add-on loads; nothing already in
`xiris\settings` is replaced. With neither add-on, `panel` lines in `xiris\commands\look-command.txt` reach the panel too (`panel`,
`panel sun`, `panel character <name>`).

## Lighting and quality presets

**Lighting**, at the top of the panel, picks the lighting XIris draws: **Off (Game's Lighting)**, **Shadow Maps** (sun and
moon shadows, on any graphics card), **Ray Tracing** (traced shadows, global illumination, lamps, and AO) or **Path
Tracing** (every light traced at every pixel, the most demanding). XIris starts at Off: the game's own lighting, with
XIris's sharper picture and frame rates. Each setting keeps one value in every mode, so switching changes no value (but Path Tracing turns Upscaling Off into Quality); a
setting the chosen mode cannot use is hidden while it runs. On a graphics card without ray tracing, Ray Tracing and Path
Tracing are greyed and Shadow Maps run in their place; the choice is kept for a card that can.

**Quality Preset**, under it, sets what the chosen lighting costs, in one step: Low, Medium (at first start), High or
Ultra. It never changes the lighting mode, DLSS, Frame Generation, Max FPS or the look's own sliders (intensities, colors,
darkness). Change any of its settings afterwards and the row says Custom; that change is kept at the next start. It is
greyed with Lighting Off, and keeps its level under it.

| | Low | Medium | High | Ultra |
|---|---|---|---|---|
| Sun & moon shadows | hard edges, foliage and fence shadows | soft edges, foliage and fence shadows | as Medium | as Medium |
| Global Illumination (GI) | off | on | on | on |
| Ray-traced lamps | off | the nearest 32, hard shadows | all lamps in view, soft shadows | farthest draw distance |
| Ambient Occlusion (AO) | off | on, characters too | on, characters too | on, characters too |
| Volumetric lighting | off | off | on | on |
| Maximum Level of Detail (LOD) | off | on | on | on |
| Path tracing | 1 bounce | 1 bounce | 2 bounces | 3 bounces, 2 lights sampled per pixel |
| VR lens edge optimization | 25 degrees | 35 degrees | 45 degrees | off (every pixel in full) |

## The tabs

| Tab | What is there |
|---|---|
| (top of the panel) | XIris Graphics (off: the game's original look, to compare), Lighting, Quality Preset |
| Display | V-Sync, FPS Counter (`/xiris fps`), Max FPS (Match Display at start; the game keeps its normal speed at any rate), Background FPS, Render Scale, Sharpening (10% at first start), Maximum Level of Detail (LOD), Anisotropic Filtering, Cutscene Speed; Panel Size (100%: as big as Windows' display scaling makes other programs), Language (PC-wide in `xiris\settings\language.txt`, kept across characters and Reset to Defaults; Auto follows Windows' display language; ships with English, Simplified Chinese and Japanese in `xiris\lang\`, with optional user overrides in `xiris\settings\lang\<code>.txt` and `/xiris lang auto\|en\|zh\|ja`) |
| Shadow Maps, Ray Tracing or Path Tracing (named after the lighting chosen; not there with Lighting Off) | Five tabs of its own. **Light**: Sun & Moon (Enhanced Sun & Moon Lighting and Shadow Strength under Shadow Maps, path tilt, sunrise and sunset, terrain shading), Global Illumination (its intensity, skylight, secondary bounces, color bleeding, Lamp GI Intensity: 0 % leaves lamps out of GI), Lamps (every light the game places in the scenery; which ones give light: crystals, windows, plants, every lamp in view; intensity, range, size, draw distance, light halos), Effect Lighting (a switch, and a button to its own window: the strength of spells, job abilities, weapon skills, monster moves, pets, summons and trusts, items, crafting and weapon glows, 0 to 300 % each, 0 % that kind's light off; whose effects give light: yours, other players', monsters' and NPCs'; range; most lights at once). **Shadows**: Sun & Moon Shadows (soft shadows), Shadow Darkness (with character shadow darkness and baked shading), Ambient Occlusion (AO, on characters too). **Brightness**: Night & Dark Places (night darkness, Minimum Brightness, Cave Brightness: how bright caves, rooms and covered places are, 0 to 200 %; a zone the game itself marks as a cave counts as covered throughout, and when the weather turns a zone between sunlight and cave light, XIris follows the game's blend; a line under it says what XIris takes the zone to be), Characters (path tracing's Character Brightness, Avatar & Monster Glow). **Surfaces**: Material Maps; Reflections and water reflections (path tracing). **Quality**, with Path Tracing only: light bounces, lamp sampling, Ray Reconstruction Model, AMD Ray Regeneration. Every setting is in view, under section headings; a tab with more settings than fit scrolls inside the panel, which stays under 85 % of the screen's height. Every dropdown is one width, just wider than the longest choice in any of them |
| Upscaling | Upscaler: Automatic (DLSS where it runs, else FSR), NVIDIA DLSS or AMD FSR; its modes: Off (at first start), DLAA (FSR: Native AA), Quality, Balanced, Performance; Reduce Particle Ghosting; Frame Generation and its Frame Generator: NVIDIA's (2x on RTX 40 and newer, 3x and 4x on RTX 50, with NVIDIA Reflex on while it runs) or AMD's FSR (2x, on any card). Without G-Sync the frames shown follow the screen's refresh, so frame generation holds the game at the refresh divided by 2, 3 or 4 (82.5 FPS at 2x on a 165 Hz screen), whatever Max FPS says |
| Effects | Volumetric lighting, ground mist, weather-based fog, god rays; the game's distant glows and lamp glow cards; Cel Shading (off at start): inked outlines with their strength, width, detail lines and distance, and flat shading with its number of tones |
| Diagnostics | Every diagnostic view (the light's parts, GI's probes, where no sky is seen, the shadow check, motion and depth, generated frames), light sources, material map coverage, and switches for comparing. Each turns on what it needs while it shows and puts it back after; they reset at every start |
| Experimental | Trials, off at first: HDR (while Windows' HDR is on for the screen: menus, chat and names at Brightness (Paper White), 200 nits at first start or Windows' own SDR content brightness; Peak Brightness; Sunlight and Sky Brightness), Flame-First Lamps, Water and DLSS 5 |
| VR | XIris VR's headset: VR DLSS, lens edge optimization, Spacewarp, VR render scale, the menu panel, names and the camera. Greyed when you play flat |

With XIris Graphics on, the lighting chosen determines which settings can run. Ray Tracing and Path Tracing always run
with Enhanced Sun & Moon Lighting, and Path Tracing also turns on Global Illumination and Ray-Traced Lamps: their
switches are hidden then and keep their values for the other modes. In every mode characters take the sun's and the
lamps' shadows and cast their own, lit at every pixel, and the game's sunlit see-through layers are lit only where the
sun really reaches them. Trees, plants and fences cast shadows and shade themselves, and sunlight reaches covered places
through their openings. Lamps give their light from the flame you see, lamps the game leaves without a light get one
(one a lamp), and lanterns the game leaves dark are lit like their lit copies. GI follows a change at half speed, and
path tracing's sky lights by direction in the game's own sky colors. The see-through daylight patches the game paints at
doorways, cave mouths and tunnels are drawn under Shadow Maps, which has no GI to light those places, and left out under
Ray Tracing and Path Tracing, where GI lights them. None of these has a switch.

| Feature | Lighting Off | Shadow Maps | Ray Tracing and Path Tracing |
|---|---|---|---|
| Scenery, foliage, fence and on-screen character shadows | Off | Available | Available |
| Soft edges and shadow darkness | Off | With Enhanced Sun & Moon Lighting | Available |
| Volumetric lighting, ground mist, weather-based fog and god rays | Off | Available (volumetric lighting in sunlit zones) | Available (volumetric lighting in sunlit zones) |
| GI with Avatar & Monster Glow, ambient occlusion, ray-traced lamps with Lamp Glow Cards, and path tracing | Off | Unavailable | Available with their usual prerequisites |
| Cel shading in flat mode, distant glows, lamp draw distance, the motion and depth views, and the held time of day | Available | Available | Available |
| DLSS and FSR upscaling | On supported hardware | On supported hardware | On supported hardware |

`/xiris light`, `shadows`, `brightness`, `surfaces` and `quality` open the lighting tab's own tabs, and the older words
still find theirs: `sun`, `bounce`, `gi`, `lamps` and `lights` open Light, `shade` and `ao` Shadows, `traced` and `pt`
Quality. `upscaling` (or `dlss`) and `diagnostics` (or `checks`) open those tabs.

Path Tracing uses the Upscaling tab's mode, as every lighting does. It cannot run without an upscaler, so while it is on
the Upscaling tab offers no Off, and choosing Path Tracing with upscaling off sets Quality. A character saved while path
tracing had a mode of its own keeps that mode as its upscaling mode, where path tracing was chosen. With DLSS as the upscaler, NVIDIA Ray Reconstruction removes the grain; with FSR, XIris's own
grain filter does it before FSR upscales the picture, on any graphics card with ray tracing. The Ray Reconstruction Model
row is greyed with FSR. **AMD Ray Regeneration** (off at first, `native.rt_traced_regen`) lets AMD's own grain remover do it
instead with FSR, on Radeon RX 9000 cards and newer under Windows 11; elsewhere XIris's filter runs, and the row says so. It has
not yet been tested on such a card.
If it is switched on but cannot run, the row under it names what is missing.

If ray-traced lighting and upscaling stop, the panel says so. They start again by themselves within a minute (three times at most), or at once with
the button.

## The settings file

XIris needs no settings file. For problem solving, a text file `xiris.ini` beside `d3d8.dll` can change how it starts, one
`key = value` per line:

| Key | Values | |
|---|---|---|
| `backend` | `d3d12` (default), `native` | `native` hands the game Windows' own Direct3D 8, to compare. |
| `native.vsync` | `0` (default), `1` | Vertical sync from the first frame. |
| `native.hdr` | `0` (default), `1` | HDR output from the first frame, while Windows' HDR is on for the screen. |
| `native.hdr_white` | `200` (default), `0` for Windows' own, or 80 to 480 | HDR's Brightness (Paper White) in nits: where the game's white goes. |
| `native.hdr_peak` | `0` (default: the screen's own), or 200 to 10000 | HDR's Peak Brightness in nits: the most XIris lighting's highlights reach. |
| `native.hdr_sun` | `1` to `3` (default `1.5`) | HDR's Sunlight Brightness: sunlit and moonlit surfaces at this many times the game's light, shadows as they are (`1`: as the game draws it). With XIris lighting. |
| `native.hdr_sky` | `1` to `3` (default `1.5`) | HDR's Sky Brightness: the open sky at this many times the game's (`1`: as the game draws it). With XIris lighting. |
| `native.fps_limit` | `screen` (default), `off`, or 20 to 1000 | The frame limit from the first frame. |
| `native.nvidia_dir` | a folder | Where `nvngx_dlss.dll` (and `nvngx_dlssd.dll`, `nvngx_dlssg.dll`) is, when it is not beside `xiris-helper.exe`. |
| `native.upscaler` | `auto` (default), `dlss`, `fsr` | Which upscaler runs the upscaling modes. AMD's files are always beside `xiris-helper.exe`. |
| `native.framegen_by` | `auto` (default), `dlss`, `fsr` | Who makes frame generation's frames: NVIDIA's, or AMD's FSR (2x, on any card). |
| `native.fsr_framegen` | `auto` (default), or a version such as `3.1` | Which version of AMD's frame generation runs. `auto`: AMD picks, on a Radeon RX 9000 its newer machine-learned one; `3.1`: the older one every card has. `xiris-helper.log` lists the versions for your card. |
| `native.helper_with_game` | `1` (default), `0` | Where the last game used XIris's lighting, DLSS or FSR, the program that makes them (`xiris-helper.exe`) starts with the game, so the lighting is on right after login and not seconds later. XIris keeps what the last game used in `xiris\settings\helper-start.txt`. Only a game started while no other runs from the same folder does this (and writes that file): with several (multiboxing), the others wait for their own character's settings. `0`: it starts when a character's settings ask for it, as in XIris 1.0.14 and before. |
| `d3d12_debug` | `0` (default), `1` | Direct3D's own checks, written to `xiris.log`. Slow. |
| `dred` | `0` (default), `1` | When the graphics card is lost, what it was doing, written to `xiris.log`; and each model's name as XIris takes it over. |
| `native.distortion_replay` | `1` (default), `0` | Spells' heat haze (Fire IV, Comet, songs) drawn in runs, and a particle's call skipped where it repeats the one before. `0`: the game's draws one by one, to compare. Off in the headset. |
| `native.leave_models` | model names, separated by commas | Models XIris leaves to the game's own drawing. When the graphics card is lost, `xiris.log` prints this line with the models XIris took over just before. |
