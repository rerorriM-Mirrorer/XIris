# Changes

## Unreleased

- Path tracing's surface reflections no longer turn the ground into a patchwork. Scenery with a built-in finish took
  under half the shine of scenery without one, so neighbouring ground pieces went from mirror to matte; stone with a
  finish now shines as unfinished scenery does, sand, soil and snow about two fifths of that, plants none. Mixed
  textures' finishes blend softly from part to part instead of showing as squares of shine.
- Spells that paint a glow onto the ground (Stone, Stonega, Raise, Blizzard IV and V, Gravity, Meteor, Comet and others)
  no longer light rubble, steps and walls away from the spell. The painted ground counted as glowing pieces of the spell,
  so floor pieces near the target became pale lights of their own, some at the top strength: Stone on an enemy in
  Fei'Yin lit a rubble pile 6 units away pure white. The glow on the ground itself is unchanged; the spell's own pieces
  light as before.
- A new settings panel layout. **Lighting**, at the top, picks Off (the game's own lighting), Shadow Maps, Ray Tracing or
  Path Tracing; Quality Preset, under it, sets what that lighting costs. The lighting's settings sit on one tab named after
  it, in Light, Shadows, Brightness, Surfaces and (with path tracing) Quality, and each mode shows only what it can use.
  Each setting keeps one value in every mode: switching changes no value. Finer settings wait in a Fine-tune fold where a
  section has three or more; a changed setting shows a reset mark (↺) that puts it back to its preset's value; on-off
  switches sit two to a line; help is a small `?` after a setting's name.
- Path tracing always has its own upscaling mode, starting at Quality, also when the Upscaling tab is off. A character
  saved with it following the Upscaling tab takes that tab's mode, or Quality if it was off.
- Sharpening starts at 10 % (was 30 %). A saved 30 % becomes 10 %; any other value stays.
- Character Self-Glow is now Avatar & Monster Glow, with help that says what it is: the glow some avatars, trusts and
  monsters have in the game, kept under XIris's light. Players are not affected.
- PS2-Style Gear Shine, Ambient Light Through GI, Minimum Light (Older Mode) and GI in Caves & Indoor Zones are gone from
  the panel: Gear Shine stays off and Ambient Light Through GI on, as they started; the other two only worked with it off.
- Fewer switches. Character Shadows, Per-Pixel Character Lighting, Local Lighting on Characters & Foliage and No Fake
  Sunlight Under Roofs are always on. Character AO now comes with Ambient Occlusion, so Medium shades characters too.
  Lamps & Torches in GI is Lamp GI Intensity at 0 %; a saved "off" becomes 0 %. Enhanced Sun & Moon Lighting is always on
  with Ray Tracing and Path Tracing and stays a switch under Shadow Maps, where Shadow Strength shows only with it off.
  Show Baked Shading leaves Diagnostics (Baked Shading at 0 % does the same).
- More settings stay at their starting values with no switch: Foliage & Fence Shadows and Foliage Self-Shadowing (100 %),
  Sunlight in Covered Areas, Light at the Visible Flame, Add Missing Lamp Lights, One Light per Lamp, Light Dark Lantern
  Copies, GI Response Speed (50 %), and path tracing's Directional Skylight (100 %) and Use the Game's Sky Colors.
- The game's daylight patches at doorways, cave mouths and tunnels are drawn again under Shadow Maps, which has no GI to
  light those places in their place, and stay left out under Ray Tracing and Path Tracing. The Experimental tab, which
  held only that switch, is gone.
- Local Lights is now **Lamps**, with Ray-Traced Lamps, Lamp Intensity, Lamp Range, Lamp Size, Lamp Draw Distance and
  (path tracing) Lamp Sampling. Display is the panel's first tab, so Panel Size is easy to find; the
  lighting's tab comes after it.
- Long notes and status lines in the panel wrap instead of stretching it. Diagnostics says what Surface Normals' colors
  and Material Map Coverage's material colors mean.

- **Cave Brightness** replaces Indoor Ambient Fill, Original Lighting in Indoor Zones and Original Indoor Brightness.
  XIris now reads the game's own marker for a cave's light, so caves the old guess missed (Fei'Yin) are lit as caves.
  With Ray Tracing and Path Tracing every spot in such a zone counts as covered, and Cave Brightness (0 to 200 %,
  starting at 100 %: the game's own light) sets how bright it is; path tracing now runs in caves too. Outdoor zones are
  lit as before, covered places in them too. Al'Taieu, which the game marks as a cave though it lies under an open sky,
  keeps its light as a sun held in place, as before. When the weather turns a zone's light between sunlight and cave
  light (Sealion's Den), XIris follows the game's own blend, so the change glides: the shadows stay where the sun put
  them and fade, and come back over about 2 seconds once the sun returns. Under Shadow Maps a cave keeps the game's light at
  Cave Brightness, characters too. Minimum Brightness stays the floor everywhere. Saved values of the old settings are
  not carried over: everyone starts at 100 %. A line under it says what XIris takes the zone to be.
- In caves under Shadow Maps (Gusgen Mines, for one), XIris's lamps and torches now light characters as they light the
  walls around them, as they already did everywhere else. Before, characters there kept only the game's light.
- Path tracing's Character Brightness now changes the whole character, the sun and moon on them included, and starts at
  100 %, which looks the same as the old 130 %. Before, sunlit arms and faces hardly changed with it. A value you set
  yourself before is converted to the new scale, so your characters look as they did.

## 1.0.13

- With path tracing and Reflections by Surface, scenery shines by what it is made of: stone, wood, metal, sand, soil,
  snow, fabric, paper, vegetation, ice, ceramic and painted water each have their own roughness, for about 22,000 of
  the game's textures and 15,700 of NextHD's. A texture that paints two materials on one piece, such as a rock band above
  grass, gets a finish for each part (184 textures). The game's own bump maps give the relief; a material pack's own
  roughness still wins. Material Map Coverage on the Diagnostics tab shows the material classes in colour.
- Text, icons, buttons and the title logo shrink smoothly, as the game's own renderer draws them, instead of thin and
  notched letters (#79).
- A few settings switch from the chat (`//xiris` in Windower): `/xiris off` and `on` (XIris Graphics),
  `/xiris preset off|low|medium|high|ultra`, `/xiris pt off|on` (Path Tracing) and `/xiris cel off|on` (Cel Shading).
  Each is kept for the character, as the panel keeps it. `/xiris on` and `off` no longer open and close the panel;
  `/xiris` alone still does. Update the add-ons with the renderer: an older Ashita add-on's `/xirisvr hide` would turn
  the graphics off (#80).
- Character ambient occlusion no longer paints a black page on the floating books some NPCs carry (#77).
- After a lost graphics device (a graphics card reset), XIris sends no more work to it. Before, the game's memory grew
  by about 650 KB a frame until it ran out. `xiris.log` says so once, with a line to close the game with `/shutdown`
  and start it again (#87).
- To look for a model that stops the graphics card: with `dred = 1` in `xiris.ini`, `xiris.log` names each model as
  XIris takes it over, and after a lost device lists the ones taken over just before. `native.leave_models` leaves the
  named models to the game's own drawing (#46).
- A spell's light now comes from the spell itself: from the middle of what it draws, on every race and body size.
  Before, it hung about one and a half units over the chest, more than a Tarutaru's whole height over its head, so the
  caster's back stayed dim; some spells (Raise, Stone, Blizzard IV and V among them) put their light about 25 units away.
  The pale second that opens every white-magic spell lights the caster gently all over, not in full white.
- A spell's light grows with the spell: small effects such as Utsusemi light softly, large ones such as Curaga V or
  Meteor more strongly, a median spell as before. Before, nearly every spell lit at the same full strength. Spell &
  Ability Lighting still scales them all.
- Light Dark Lantern Copies now gives the lanterns the game leaves dark their flame as well as their light: the flame
  of the nearest lit copy is drawn again at the same place in each dark copy, with the same picture, animation and
  colours, whichever way the camera turns. Before, they glowed with no flame. Off with the setting.

## 1.0.12

- Sun and moon shadows on graphics cards without ray tracing: XIris draws them from shadow maps, chosen on its own when
  the card cannot ray-trace. Buildings, characters, foliage and fences cast shadows, with soft edges and light shafts.
  Global illumination, ambient occlusion, ray-traced local lights and path tracing still need ray tracing, and the
  panel greys their settings. On a ray-tracing card, Use Shadow Maps on the Sun & Moon tab switches to them. The Low
  preset keeps crisp foliage and fence shadows.
- New setting **Light Dark Lantern Copies** (Ray-Traced Local Lights, on by default; `/look lamps models on|off`,
  `native.rt_lamps_models` in `xiris.ini`): some lanterns, torches and lamp posts are drawn unlit by the game while other
  copies of the same model in the zone are lit, such as five of the sixteen wall lanterns in Upper Jeuno. Each now gets
  the light of its nearest lit copy, from the same place in the lantern, on the same schedule (dark by day where its
  twin is), and with Lanterns Glow From Within its glass glows as theirs does. A model counts as a lamp when three or
  more of its copies hold a lit lamp at the same spot and it is no bigger than a lamp post; a house or wall that carries
  a lamp is left alone.
- The settings panel is translated into Simplified Chinese and Japanese, by zanglikun (#57). Language on the Display
  tab: Auto (at first) follows Windows' display language; `/xiris lang auto|en|zh|ja` sets it too. It is kept for every
  character, in `xiris\settings\language.txt`. The translations are in `xiris\lang\`; a file of the same name in
  `xiris\settings\lang\` overrides single lines.
- The settings panel greys a setting only when it cannot work. Without ray tracing, or with the sun's shadows off, Cel
  Shading and its sliders, Distant Glows, Stabilize Distant Glows, PS2-Style Gear Shine, Light Effect Draw Distance and
  the diagnostics' views and held hour stay usable; before, their whole tabs were greyed. Volumetric Lighting, Ground
  Mist, Weather-Based Fog and God Rays are greyed while Sun & Moon Shadows is off, with a line saying so.

## 1.0.11

- New setting for AMD's frame generation: on a Radeon RX 9000, AMD runs its newer machine-learned frame generation by
  default. The line `native.fsr_framegen = 3.1` in `xiris.ini` (beside `d3d8.dll`) runs the older FSR 3.1 one instead,
  which every card has; without the line, nothing changes. Read when the game starts. For KraturLabs/XIris#56.
- The download comes with its shaders already compiled (`shader-cache.bin`, beside `d3d8.dll`). After installing or
  updating XIris, the first zones no longer freeze for up to a second or more while XIris compiles them. Copy it over
  the one in your game folder: the old one only holds the shaders of earlier versions.
- Crystals Give Light: a crystal's light now has the crystal's own colour instead of one pale blue for all: a glowing
  crystal of the scenery the colour the game draws its glow in, or the colour of the game's own light at the zone's
  other crystals where it has one (a Cloister's arena crystals: its element's), Home Points pale blue, Waypoints the
  blue of their floating essence, Ethereal Ingresses white, Veridical Confluxes pink (violet in the [S] zones).
  Waypoints, Ethereal Ingresses (Reisenjima and the Escha zones) and Veridical Confluxes give light too, as Home Points
  do. Each light now shines from the middle of its crystal and is as wide as the crystal, so the crystal itself never
  shadows it; Home Points' light came from above their tip before. Crystals that looked wrong lit no longer give light:
  Cermet Headstones, and the small crystals of Pso'Xja, the Shrouded Maw, the Chamber of Oracles and Provenance.
- Game's Daylight Layers (Experimental tab) off no longer hides the game's other see-through effects drawn the same
  way, such as rivers and shore waves, ripples and spray, the sand sinking into Eastern Altepa's sinkholes, sandstorm
  twisters, dark clouds and smoke, footprints, torch flames. Only the daylight layers themselves are hidden: the
  see-through copies of the floor and walls at doorways, cave mouths and tunnels, whose see-through is painted on the
  model rather than taken from a texture. No Fake Sunlight Under Roofs (Sun & Moon tab) acts on the effects still drawn,
  so it is no longer greyed out while Game's Daylight Layers is off.
- `xiris.log` stays one file: past 10 MB it drops its oldest lines and keeps its newest 8 MB, instead of becoming
  `xiris.old.log` and starting over. `xiris-helper.log`, which grew from one session to the next without end, does the
  same, checked each time the game starts the helper. An `xiris.old.log` left by 1.0.10 or before is no longer written to
  and can be deleted.
- Fixed: with Game's Daylight Layers off (the default since 1.0.9), a character could be missing, shadow and all: for
  about a second after a zone change while the game faded it in, or for a frame or two now and then while running. The
  game can draw a body right after one of its daylight layers (one fading in after a zone change does), and the hidden
  layer's answer stayed behind for the body's draw. Now each draw gets its own. Reported, with the cause, in
  KraturLabs/XIris#53.
- Fixed: with Sunlight in Covered Areas off (Sun & Moon tab), every character could switch between XIris's sun or moon
  and the game's own light every second or two, all at once, outdoors after sunset. A character takes our light when
  one of the game's lights on it is a copy of the zone's sun or moon; with the setting off a copy also had to be 0.9 to
  1.4 times as bright, and at dusk the game's copy of the moon can sit right at 0.90. Now only a light straight down is
  held to that, as it is what tells a covered area's light from the sun or moon overhead. Reported in
  KraturLabs/XIris#54.

## 1.0.10

- Fixed: a click on the settings panel could also click in the game, and dragging the panel by its title (or any drag
  that started on it) turned the camera. They now stay with the panel, under Ashita and Windower, and so does the wheel;
  a drag on the game itself still turns the camera. FFXI reads its mouse in its own message loop, before the panel's
  filter saw it; the filter now sits there.

## 1.0.9

- One settings panel for Ashita and Windower, drawn by XIris itself: the same tabs, sliders, lists, help and Reset to
  Defaults under both, and Windower's text-box panel is gone. The `xiris` add-ons only open it (`/xiris`, `//xiris`) and
  say which character is logged in, so a new setting no longer needs a new add-on. While the mouse is over the panel, its
  clicks and wheel stay with the panel instead of moving the game's camera or targeting. Settings are kept per character
  in `xiris\settings` beside `d3d8.dll`; what the old panels saved comes over the first time the new add-on loads. The
  panel and the FPS counter are as big as Windows' display scaling makes other programs on that screen; Panel Size on the
  Display tab makes them smaller or bigger (50% to 200%). Built with Dear ImGui (MIT).
- The game's see-through daylight layers are no longer drawn over XIris's own light. The game lays sunlit copies over
  some stone to fake daylight; they missed XIris's shading, so they showed as straight seams across walls, bright
  patches on bridges and walkways, dark stone turning white, and pale decals on archways. A new Experimental tab in the
  panel has the switch, Game's Daylight Layers: off at first start, on to draw them as before. No Fake Sunlight Under
  Roofs (Sun & Moon tab) acts on them only while they are drawn. For KraturLabs/XIris#25.
- A held time of day, for staging a scene or looking at dusk or night without waiting for it: the panel's Diagnostics
  tab, "Hold Sun & Moon at an Hour" and its Hour slider. The sun and moon, the light's color, the fog, the sky and the
  lamps that light at night (Bastok Markets' street lamps, for one; lamps that burn all day stay lit) are as at the
  chosen hour, whatever the game's clock says; the game's own clock is untouched, so NPCs and everything else keep it.
  Beside them, "Speed Up the Day" (for filming): from the Hour slider's hour, a whole day's light in the
  minutes you choose (0.25 to 10, 1 by default), round and round until turned off. Not saved: back on the game's clock
  at every start.
- Every diagnostic view is now in the panel's Diagnostics tab, in groups: the Shadow Check (where the sun and moon land,
  by color), Motion Vectors, Motion Error, Moving Objects, Depth and Generated Frames Only join the lighting views, and a
  line under the list says what the chosen view's colors mean. A check that needs something that is off now turns it on
  while it shows, and puts it back when it is off, instead of showing the normal picture; the tab says what it turned
  on or off. Your own settings are never changed. One view at a time: a Lighting View, a Path Tracing View and AO Only
  replace each other. A new "Turn All Diagnostics Off" button; the Shadows & AO tab's reset no longer touches them.
- A new Lighting View in the panel's Diagnostics tab, "Where No Sky Is Seen": the scenery turns violet where XIris counts
  a place as covered, its light probes seeing little or no open sky. That is where Indoor Ambient Fill adds the game's own
  light, fading out as more sky is seen, so the view shows why a cave mouth or an arch is lit the way it is. Path tracing
  pauses while it shows. For KraturLabs/XIris#25.
- A game with only 2 GB of memory is named: FFXI's `pol.exe` not marked large-address-aware (a PlayOnline update can put
  an unmarked copy back). XIris says so at start in `xiris.log` and at the top of the settings panel; once that memory
  runs out, zone changes fail and every zone stays black, with only characters drawn, until a restart. The README says
  how to fix it. For KraturLabs/XIris#26.
- A zone the game could not load is said on the screen (with the settings addon loaded, the panel shut too) and in the
  panel, after 5 seconds of it: restart the game. `xiris.log` says so too, with how much room the game had left at that
  moment, and its periodic memory line now gives the game's free address space.
- A tidier download: `xiris-helper.exe` and NVIDIA's and AMD's files (`nvngx_*.dll`, `amd_fidelityfx_*.dll`) are in an
  `xiris` folder, so the game's folder gets `d3d8.dll` and that one folder instead of nine files. Updating: copy both, then
  delete the old helper and DLLs beside `d3d8.dll` if you like; XIris uses the `xiris` folder whenever it holds the helper.
  The helper's log, `xiris-helper.log`, is now written beside `xiris.log`. `CREDITS.md` and `LICENSING.md` are folded
  into `THIRD_PARTY_NOTICES.md`.
- Fixed: with path tracing on and "the game's own light made ours" above 0, caves, covered passages and indoor zones
  went almost black, such as the way into Marjami Ravine or the Metalworks. That setting puts the game's light into the
  light meters there, so the least light ("nowhere below") saw enough light and added none. Path tracing, though, met
  that light only after its rays had bounced off the walls, and most of it was lost. Its rays now take the game's own
  light from each wall they reach, and the game's light from above on floors, as the meters do, so these places are lit
  about as they are with path tracing off. Reported in KraturLabs/XIris#25.
- Fixed: on the flat screen, Distant Glows and Stabilize Distant Glows did nothing: the big orange glow cards around
  Lower Jeuno's far houses at night were drawn as the game turns them whatever the panel said. XIris found those cards
  only when `xiris.ini` had a `native.look = on` line, and the look starts on without one. In the headset they were
  already found. For KraturLabs/XIris#25.
- Fixed: turning the camera could put the plainer stand-ins the game keeps for far views over a building's detailed
  walls, covering and shading them, so a wall went from sunlit to dark and back as the camera moved (seen in Lower
  Jeuno). Where the camera's spot has no camera list of the game's (the camera swung over a wall's top, say), XIris
  drew and traced every piece; it now takes the game's own list there, else the last one found. `xiris.log` counts
  these spots.
- Fixed: with `xiris-helper.exe` missing beside `d3d8.dll`, the panel said ray-traced lighting and upscaling would restart
  by themselves within a minute, which never happened. It now says the file is missing and where it belongs (copy it from
  the download, or restore it if an antivirus removed it), and `xiris.log` names the path XIris looked in. With
  `xiris-helper.exe` and `d3d8.dll` from different versions, the panel now says so and no longer offers a restart button
  that cannot work. Copy the panel's addon folder along with `d3d8.dll`. Reported in KraturLabs/XIris#31.
- On Linux (Wine or Proton), the ray-traced sun and moon's light never ran and characters were posed on the processor instead of
  the graphics card. Wine's own shader compiler cannot build two of XIris's programs: the motion picture's (the sun and moon
  need it) and the characters' skinning. Both now come built inside `d3d8.dll`, by Microsoft's compiler when XIris is
  made, so Microsoft's `d3dcompiler_47` no longer has to be installed into Wine for them. On Windows they are the same
  programs as before. Not tested on Linux here. Reported in KraturLabs/XIris#13.
- When the helper cannot take a shape of the scenery for the sun's rays, `xiris-helper.log` now says why: which shared
  buffer, fence or texture could not be opened, or what was wrong with the shape, with the error code (the first 20 of
  a run; `xiris.log` keeps counting them all). Before, `xiris.log` only gave the count. For KraturLabs/XIris#13.

## 1.0.8

- **Cel Shading** (Effects tab, off at start): a drawn look for the world. Inked outlines around characters, buildings and
  scenery, with finer lines on folds of the ground and on far shapes, and light and shade painted in a few flat tones. Menus
  and names are not affected (`native.cel`). It works with the game's own light and with path tracing, with DLSS and FSR,
  and on frame generation's frames, whose lines move with the shapes they outline; flat screen only, not in VR. The lines
  are held steady from frame to frame, so edges don't shimmer under DLSS's camera shift. Written and sent by
  [AssortedGoods](https://github.com/AssortedGoods) ([#4](https://github.com/KraturLabs/XIris/issues/4)).
- Fixed: under Windower, the `//xiris` panel could say "XIris is not running in this game." while XIris was drawing the
  game, with XIris beside `pol.exe` or in any other folder than Windower's. The panel looked for XIris's command files
  only in Windower's folder, and XIris served them there only once it found Windower in the game, which on some setups
  never happened. XIris now tells the panel which folder it is in, and the panel looks there. Copy the Windower addon
  (`windower\xiris`) along with `d3d8.dll`; an older panel still works wherever it did before. Reported in
  KraturLabs/XIris#22.

## 1.0.7

- Fixed: on AMD graphics cards, terrain and buildings showed sharp dark triangles with their texture stretched
  across them, with or without FSR (seen on a Radeon RX 5600 XT). XIris hands each piece of scenery's corners to the
  graphics card as one stream; AMD's cards read such a stream in whole corners and dropped the last one of every piece,
  so one corner of a triangle turned black and lost its place on the texture. NVIDIA's cards read it differently and drew
  it right. The stream now starts at each corner. Trees' outlines in shadows and in FSR's motion had the same corner.
  Not tested on an AMD card here. Reported in KraturLabs/XIris#6.
- Nights are no longer dark under Windower, or wherever the game lights the outdoors with two lights instead of one. It
  then keeps the sun in its first light, under the ground at night, and the moon in a second. XIris read only the first,
  so at night its sun and moon light came from below and the scenery stayed in shadow. It now takes the light that is
  above, as the game itself does when it lights with one.
- Shadows and light no longer jump on and off in La Theine Plateau and other places with swaying scenery: for a frame or a
  few at a time the picture fell back to the game's own lighting, and characters lost their sun shadow. At the end of a
  sway the game moves such a piece a hair past its last pose; XIris took that as a piece it could not draw and showed the
  game's own picture for the whole frame. Such a piece now keeps its last pose, and stays in the shadows and bounce light
  that frame too. Reported in KraturLabs/XIris#15.
- The game no longer freezes for about half a second the first time the world appears after logging in (from the second
  start on). XIris's own shaders (its scenery, its passes for the picture, glows and shadows) are kept in `shader-cache.bin`
  like the game's, so they are built once per install, not at every start.
- Shadows and bounce light arrive sooner after entering a zone or switching the sun on, with less stutter while they do:
  each piece of scenery's shape goes to `xiris-helper.exe` with the frame's own work instead of its own submission (which
  made the game wait for the graphics card), and up to 16 go a frame (was 4), within about 2 ms of the game's time.
- On Linux (Wine or Proton), `xiris-helper.exe` could not start (`the helper could not start (0x80004001)` in `xiris.log`),
  so ray-traced light and shadows stayed off. Wine's Direct3D 12 cannot open the helper's shared pictures by name; the helper
  now opens them through Wine's own calls instead (Wine 10.20 or newer, such as GE-Proton 11). Not tested on Linux here.
  Reported in KraturLabs/XIris#8 and KraturLabs/XIris#13.
- A spell's light on its caster no longer seems to come from inside the body. The light sits in the middle of the spell,
  often inside the character, so only the inner sides (inner arms, under the chin) were lit, and parts flickered between
  lit and dark as it moved. Within about a body's size of a spell's light, a character now takes its light whichever way
  it faces, like a ball of light round them; scenery is lit as before. A pale or grey spell light (the second-long opening
  every white-magic spell shares) lights the body only gently that way, so it no longer washes the caster out in white;
  coloured ones, such as Cure's purple, light it fully.
- Spells made of a few large glowing pieces light what is around them. A spell's light grows with how much of it glows,
  and each glowing piece counted the same whatever its size, so such spells lit almost nothing: Aero and Water about a
  twentieth of Fire, Silence, Stun, Blind and Sleep a sixth to a tenth. Each piece now also counts by how much it covers,
  where that is more, so those light too (Aero about half of Fire, Water a third), and no spell lights less than before.
- Ashita's `/fillmode` works again: the scenery and characters, which XIris draws itself, now turn to wireframe
  with the rest. Exceptions: `/fillmode 1` (points) draws solid, as Direct3D 12 has no points mode; shadows stay solid;
  the headset draws solid. Reported in KraturLabs/XIris#16.

## 1.0.6

- A crash on zone change is fixed (in `FFXiMain.dll`, seen zoning into San d'Oria with Windower): the game can set up a
  character's model before the new zone has loaded, and a check missing from the game's own code then read a bad address.
  XIris adds that check, as the game's twin of that code already has it. Reported in KraturLabs/XIris#1.
- Walls and statues no longer stay in shadow, grey, or black with Ambient Occlusion (seen in Eastern Adoulin: the walls
  under its roofs and the winged statue). Some zones keep plainer stand-ins of buildings and statues that the game draws
  only from far away; XIris's ray-traced light met them where the detailed ones stand, so the sun, the moon and the
  ambient light did not reach those walls. The stand-ins are now left out of the light where you stand. Reported in
  KraturLabs/XIris#1.

## 1.0.5

- Fixed: since XIris starts with the game's own lighting (1.0.1), a game started without the sun in `xiris.ini` never read
  the lamps themselves, so **Light at the Visible Flame**, **Add Missing Lamp Lights** and the lamps' own strength did nothing all
  session, even after a preset switched the sun on (Show Light Sources: dark rims only). The lamps are read at every start now.
- Fixed: Nameplate 0.60 stopped at load with error -4 under XIris, and names fell back to the game's own font. XIris's timing
  wrote a jump over the start of the game's two tick functions, which such tools find by their first bytes; the functions are
  now left as the game has them, and the game's calls into them move instead. Reported in KraturLabs/XIris#7.
- `xiris.log` names the XIris version at its start, and when `xiris-helper.exe` and `d3d8.dll` come from different versions
  (one of them not replaced in an update) the log says so, instead of only "exit code 4", and the helper is no longer started
  again every minute and at every setting that needs it: each try would be refused the same way until the game restarts.
  Reported in KraturLabs/XIris#9.
- Fixed: under Windower the game could crash a few minutes into play, inside Windower's `Hook.dll` (on an AMD Radeon
  RX 9070). Windower answers every key check in the game from the game's keyboard device, and frees it before storing its
  replacement whenever the game rebuilds the device; the graphics driver checks keys from a thread of its own, and one
  check in between read the freed device. The graphics driver's key checks now go straight to Windows. The log names
  each driver file this changed. Reported in KraturLabs/XIris#9.
- A crash's line in `xiris.log` says which thread crashed (the game's, or where another one started, such as a graphics
  driver's) and lists twice as many return addresses, so it reaches past another program's own calls.
- `xiris-helper.log` no longer grows by a line almost every frame while the camera moves among lamps (one long session wrote
  200 000 lines, 25 MB): a change in the lamps' count is written at most once every 600 frames.
- **Path tracing with FSR**, so on AMD and Intel graphics cards too: with FSR as the upscaler, XIris's own grain filter
  removes path tracing's grain (each pixel's light added up over the frames it stays in view, then smoothed among its
  neighbours on the same surface, never across a texture's detail), and FSR upscales the picture as it does the game's.
  With DLSS, NVIDIA Ray Reconstruction does it as before. The Path Tracing tab's mode row is now **Path Tracing Upscaling
  Mode**. Tested so far on an NVIDIA card with FSR chosen; not yet on AMD or Intel cards.
- **AMD Ray Regeneration** (Path Tracing tab, off at first): with FSR, AMD's own machine-learned grain remover in place of
  XIris's, on Radeon RX 9000 cards and newer (Windows 11). Elsewhere XIris's filter runs and the row says why. Not yet tested on
  such a card. The download has one more AMD file, the signed `amd_fidelityfx_denoiser_dx12.dll`.
- Fixed: path tracing in the headset could crash the game at its first frame, reading a character's place that no longer
  held one (seen with FSR; the same code runs with Ray Reconstruction).

## 1.0.4

- **Multiboxing**: several games started from one folder (under Ashita or Windower) no longer mix their settings up. Each
  game keeps its own, and the settings panel saves them **per character**, applied whenever that character logs in. **Copy
  From** gives a character another character's settings (Ashita: a drop-down beside Reset to Defaults; Windower: a row to
  click through and a Copy row). A character without saved settings yet starts from the ones saved before.
- Each game writes its own log: the first `xiris.log`, a second one open at the same time `xiris-2.log` (and
  `xiris-helper-2.log`), and so on; before, they wrote over each other. The shader cache is shared safely.
- Under Windower the panel talks to its own game through `look-command-<game>.txt` (the game's process id), so two
  Windower games no longer take each other's changes. Reported in KraturLabs/XIris#5.

## 1.0.3

- **AMD FSR** beside NVIDIA DLSS, on any graphics card: FSR's **Native AA** smooths edges at full resolution in DLAA's place,
  and its Quality, Balanced and Performance modes upscale as DLSS's do. The settings panel's DLSS tab is now **Upscaling**,
  with an **Upscaler** setting: Automatic (DLSS where it runs, else FSR), NVIDIA DLSS or AMD FSR (`native.upscaler`). Path
  tracing still needs DLSS.
- **AMD FSR Frame Generation** beside NVIDIA's: 2x on any graphics card, shown by XIris with the interface and names laid
  over each frame, as NVIDIA's are. A **Frame Generator** setting picks Automatic (NVIDIA's where it runs, else AMD's),
  NVIDIA's or AMD's (`native.framegen_by`).
- `xiris.log` and `/look status` name the upscaling mode as the panel does: Native AA with FSR, DLAA with DLSS.
- The download has three more files, AMD's signed `amd_fidelityfx_loader_dx12.dll`, `amd_fidelityfx_upscaler_dx12.dll` and
  `amd_fidelityfx_framegeneration_dx12.dll`: they go beside `d3d8.dll` with the others. [LICENSING.md](LICENSING.md) adds a
  permission for AMD's FidelityFX, worded as the one for DLSS.

## 1.0.2

- The settings panel's Clear Saved Settings is now **Reset to Defaults**: every setting goes back to XIris's starting
  values at once (it asks first). Clear Saved Settings only stopped your changes being applied at the next start, and
  left the panel as it was.
- Right-click a setting (Windower: middle-click) to put just that one back to its default.
- `xiris.log` says more when something goes wrong. When the game crashes, the last line names the fault and the program
  it happened in (XIris, the game or an add-on loader); before, the log just stopped. A frame of a quarter second or more
  is named, with how much of it was XIris's own work. When a zone's scenery is left to the game at a zone change, the log
  says why. The log is capped: past 10 MB it becomes `xiris.old.log` and a new one starts.
- Plain coloured boxes that add-ons draw (Windower's Bars: its health, target and experience bars) show their colours
  instead of black.

## 1.0.1

- On a graphics card that can't run DLSS, none is used, whatever DLSS mode is set: an upscaling mode drew the picture
  smaller and only stretched it back.
- In VR, Spacewarp works without VR DLSS, so on any graphics card (XIris VR).

## 1.0.0

The first release.

- A Direct3D 12 renderer for Final Fantasy XI in place of its original Direct3D 8 one, with the game's artwork and
  gameplay unchanged.
- With no setup: high refresh rates at the game's normal speed, smoother movement, fewer stutters, characters no longer
  hidden in plain sight, full-detail scenery and a sharper picture.
- Optional lighting through quality presets (Off at start, the game's own lighting): ray-traced sun and moon shadows,
  global illumination, local lights, spell and ability lighting, ambient occlusion, atmospheric effects and path tracing.
- NVIDIA DLSS, DLAA and Frame Generation.
- A settings panel for Ashita and Windower.

What each of these does is in the [README](README.md); every setting is in [Settings](docs/SETTINGS.md).
