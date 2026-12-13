#pragma once
// The look's choices, switched live from an Ashita add-on (or look-command.txt in xiris\commands in
// scripted tests). The master switch `look off` gives today's path whatever the other choices are.
#include <cstdint>
#include <functional>
#include <string>

namespace xi12::native {
struct LookOptions {
    // Defaults: the master off (the game's picture), the choices at the recommended look, so the master key is a
    // one-key comparison.
    uint32_t look = 0;          // master: 1 the choices below, 0 today's path
    uint32_t world = 100;       // the world picture's real size: 0 the game's own, else percent of the window (100 = screen)
    uint32_t resize = 1;        // the copy onto the window: 0 the game's filter, 1 ours (sharp)
    uint32_t names_after = 1;   // names and markers: 0 inside the world picture, 1 after the copy, at the window's size
    uint32_t motion = 1;        // the motion picture (each pixel's movement since the last frame) is made
    uint32_t jitter = 0;        // the camera shift DLSS needs (LookJitter); off until DLSS uses it
    uint32_t mip_bias = 0;      // DLSS's texture sharpness for the world picture's size; off until DLSS uses it
    // 16x anisotropic filtering of the world's solid textures (our scenery, and the world draws that write depth): ground
    // and walls seen at a slant stay sharp. The sky, effects and the interface keep the game's filter.
    uint32_t aniso = 0;
    // Contrast-adaptive sharpening of the finished world (after DLSS), before the names and the interface go on: 0 off,
    // to 1. A pixel is pushed away from its neighbours by less where they are already near black or white.
    float sharpen = 0.f;
    // Cel Shading: a drawn look on the finished world, after DLSS and before the names and the interface. `cel` is the
    // switch for all of it; off, nothing is drawn whatever the values below, which are kept for when it is on again.
    // Outlines: inked lines where the depth breaks (a character against what is behind it, a roof against the sky), always
    // black. cel_outline: 0 none, to 1 (a bold line; lower is a finer, lighter one). cel_width: in pixels of a 1080-line
    // window, growing with the window. cel_detail: lines where a surface folds (ledges, armour plates), 0 to 1.
    // cel_fade: the distance from which lines thin out (200: never; 0: from a unit away, the most).
    // Flat tones: each surface's brightness smoothed (its texture's grain left out) and stepped into `cel_tones` tones;
    // the texture's own detail, the sky, the darkest darks and the brightest lights are kept. cel_shade: 0 none, to 1.
    uint32_t cel = 0;
    float cel_outline = 0.8f, cel_width = 2.5f, cel_detail = 0.7f, cel_fade = 40.f, cel_shade = 0.5f, cel_tones = 3.f;
    uint32_t jitter_frames = 0; // the big test shift's length ("jitter big N"); it then switches itself off
    uint32_t helper = 0;        // the 64-bit look helper's round trip (LookHelper); off until DLSS needs it
    // DLSS in the helper (LookDlss: 0 off, 1 DLAA); `dlss_last` is what "dlss toggle" switches on.
    uint32_t dlss = 0, dlss_last = 1;
    // Which upscaler runs those modes (LookUpscaler): automatic (DLSS where it runs, else AMD's FSR), DLSS or FSR. At DLAA
    // FSR is its native anti-aliasing. The frame's choice (look_frame.inl) is never automatic: it names the one in use.
    uint32_t upscaler = 0;
    // DLSS told where the game's effects changed the picture this frame (its bias-current-colour mask), so spells, glows
    // and particles follow the frame instead of smearing; flat only. Off: no mask (as before).
    uint32_t dlss_effects = 0;
    // VR (the headset's eyes, look_eyes.inl): DLSS's mode there, its own choice (the eyes are about 2.5 times the pixels
    // of the flat window): Quality at start; "dlss vr <mode>". Flat's `dlss` is not used in the eyes.
    uint32_t vr_dlss = 2;
    // VR: lens-edge lighting:
    // beyond this many degrees from each lens's centre the light's rays trace one pixel in four and light shafts walk
    // half their stops; 0: every pixel. "vr edge <degrees>" (0 to 60), native.vr_edge.
    float vr_edge = 35.f;
    // VR: spacewarp. Each eye's depth and motion go to the headset program with the eyes, and it moves every picture it
    // shows to the head pose and the moment it is shown at, the world's motion carried on between the game's frames
    // (XIris VR's warp). Needs the look in the eyes (the helper's step makes the eyes' depth and motion; spacewarp keeps it
    // on, with or without DLSS). "spacewarp on|off", native.vr_spacewarp.
    uint32_t vr_spacewarp = 1;
    // VR: the CPU may make the next frame while the card still draws this one, one frame ahead at most (Renderer::
    // headset_ahead): about 10 % more frames in the synthetic headset, the picture one frame older. Off: as flat play's
    // rule, which in the headset let the CPU start a frame only as the card ended the last. "vr ahead on|off", native.vr_ahead.
    uint32_t vr_ahead = 1;
    // the sun's and moon's shadows, ray-traced in the helper on our scenery before DLSS
    uint32_t sun = 0;
    float sun_strength = 1.f;   // how much of the sun's share a shadow takes off: 1 all of it, 0.5 half (a lighter shadow)
    // Not a setting: with the sun on, trees, bushes, grass, fences and grilles always cast, so it equals `sun`
    // (look_effective). Kept only for the headset's look_eyes.inl.
    uint32_t sun_cutouts = 1;
    // Our own sun and moon light, while the sun is on: our scenery that is
    // not a cut-out is lit by the sun or moon from its true face (none from behind it), and the helper's ray from its
    // exact point decides where the light reaches; ambient, the zone's other light, lamps and fog stay the game's. The
    // turned faces' rule has nothing to act on meanwhile. Off is exactly the picture before it. `sun_rock` (LookRock):
    // round keeps the game's own rounded sunlight, gone where the true face turns from the light; flat lights each face by
    // its own facing.
    uint32_t sun_own = 0, sun_rock = 0;
    // Round rock's cut softened, 0 to 1: 0 cuts the rounded light by
    // the triangle's true face (a step along the triangle's edge); toward 1 by the piece's own smooth normal (a fade that
    // runs across the triangles). Faces turned from the light then keep a share, traced from their far side.
    float rock_soft = 0.f;
    // Soft shadow edges, with our own light: a shadow's edge is crisp where the
    // thing that casts it is close and wider the farther it is, by the light's size `sun_size` in degrees (0.1 to 2; the
    // real sun and moon are 0.53). Off is exactly the hard shadow.
    uint32_t sun_soft = 0;
    float sun_size = 0.53f;
    // Shadow maps: the sun's and moon's shadows drawn from the light into maps round the camera in place of ray tracing,
    // with the same light, strength, soft edges and light shafts. The passes that need rays are off (look_effective).
    uint32_t sun_maps = 0;
    // Dawn and dusk, with our own light: the sun's and the moon's light fades
    // out as it nears the horizon and in as it rises, over `sun_horizon_height` degrees (2 to 30), so the hand-over at
    // 06:00 and 18:00 has no step. Off is the game's light at full strength down to the horizon.
    uint32_t sun_horizon = 0;
    float sun_horizon_height = 8.f;
    // With our own light: the sun's and moon's path turned this many degrees toward the south (the world's -z) about the
    // east-west axis, as a sun's path is away from the equator. The game runs them exactly east, overhead, west, so walls
    // facing north or south stand edge-on to the light all day; tilted, south walls are lit and north ones in shade, and
    // shadows lean. -45 to 45, typed or in xiris.ini (below 0 toward the north, the same tilt mirrored; the panel's slider
    // offers 0 to 45); 0: the game's path.
    float sun_tilt = 0.f;
    // Darker nights, with our own light, outdoors (a zone lit by the sun and moon): from 17:00 to 20:00 the ambient light and
    // the moon's fade toward 1 - 0.75 x night and 1 - 0.35 x night, held to 04:00 and back by 07:00 (look_night_share);
    // lamps and torches keep theirs, so they stand out. 0: the game's nights; 0 to 1. (VanaCore's night and its ratios.)
    float night = 0.f;
    // Ground mist, with the sun and moon shadows (in the light shafts' walk, so it lies in shadow under trees and roofs,
    // in the headset too): height fog in the zone's fog colour, brighter toward the sun or moon where their light reaches
    // it, densest below the eye and thinning upward; 0 none (the start: a matter of taste), to 1.
    float mist = 0.f;
    // Bounce light, with our own light: light meters in the world, kept by the
    // helper, gather the sun's or moon's light off the scenery and the light of the open sky, and our scenery is lit by
    // them in place of the game's flat ambient light. Only where the zone's light is the sun or moon. Off is exactly the
    // picture before it. The dials: `bounce_strength` scales the meters' light in the picture (0 to 3); `bounce_sky` the
    // open sky's light, the game's ambient colour times it (0 to 3); `bounce_back` how much of the further bounces is
    // kept (0: one bounce; 1: all; under path tracing, after its last traced bounce); `bounce_colour` 0 grey to 1 the full colour of what the light bounced off;
    // `bounce_floor` the least light anywhere, as a share of the game's flat ambient, so dark places stay readable (0 to
    // 1; never added on top: a place the meters light better keeps their light alone).
    uint32_t sun_bounce = 0;
    float bounce_strength = 1.f, bounce_sky = 1.f, bounce_back = 1.f, bounce_colour = 1.f, bounce_floor = 0.4f;
    // Lamps and torches in the light meters: with bounce light, the game's
    // lamps near the eye light the spots the meters see, so their light bounces too; `bounce_lamp_strength` scales it
    // (0 to 3; 0: none, bounce light from the sun, the moon and the sky alone).
    float bounce_lamp_strength = 1.f;
    // A try-out (how dark a cave may be): bounce light also where the zone's light is not the sun or
    // moon (caves, indoor zones). There the meters have no sun and no sky: lamps and torches alone light them, over
    // the least light. Off: such zones are as before.
    uint32_t bounce_caves = 0;
    // The game's own light made ours, with bounce light: the game's light is read, never drawn. Where the light meters see no open sky, the game's
    // ambient on each piece lights the surfaces they see, and its directional lights reach the meters from their own
    // way, as the game lights a surface by them (`cave_light`, how much of both); the game's fill, areas' lights
    // and lamps are off on the scenery, the least light is none, the closed-in rule is off, and the meters run in every
    // zone. Characters and the game's lit layers take the meters' light in their fill's place, as before.
    uint32_t bounce_ours = 1;
    // Cave Brightness (0 to 2; 1: as the game gives it): how bright caves are. With GI, the share of the game's own light
    // that closed-in surfaces take (above) in a zone the game marks as a cave, where every spot counts as closed in (none
    // in outdoor zones). Without GI, in such a zone, the share of the game's fixed light kept on the ground, walls and
    // characters.
    float cave_light = 1.f;
    // The least light in our own light ("Minimum brightness", the players' choice), with the game's
    // light made ours: no place, scenery or character, gets less of the light from all around, before AO, than this many times (0 to 3)
    // the zone's own ambient colour (the colour the sky light uses), the meters' light or not. 0: as before. (Up to 3: at 1
    // it barely lifts a closed-in dungeon, whose meters' light is above the zone's flat colour nearly everywhere.)
    float min_light = 0.f;
    // Light of their own for bodies that carry a glow (avatars, some trusts and monsters), with bounce light: this share (0 to 1)
    // of the flat light the game gives such a body stays, in place of as much of the light that comes from all around, so it
    // is bright at night and in shade as it is there. 0: lit as every other body is.
    float glow_light = 0.f;
    // Lamps and torches as our own lights, with our own sun light: on our
    // scenery the game's lamp light (at the corners of triangles, through walls, cut off at its reach) is left out and
    // the helper puts each lamp's light back per pixel where a ray reaches; `lamp_strength` scales it (0 to 3), and
    // `lamp_reach` how far it carries (1: the game's reach; to 4: the same light near the lamp, fading out that many
    // times farther; the meters then take the same reach). Off is the game's lamp light as before.
    uint32_t lamps_own = 0;
    float lamp_strength = 1.f, lamp_reach = 1.f;
    // `lamp_size`: a lamp's width in units (0 to 1; 0: a point, hard shadow edges): the edge of a lamp's shadow softens
    // with the distance of what casts it, by soft edges' filter.
    float lamp_size = 0.3f;
    // With lamps as our own lights. `lamps_balls`: a check: every lamp the picture is
    // lit by is shown as a ball of its colour. `lamps_all`: every lamp whose light comes within 300 units of the
    // character is lit (up to 512), in the picture and the light meters alike; off, the 32 nearest (as before).
    uint32_t lamps_balls = 0, lamps_all = 0;
    // Flame-first lamps, a trial beside the rules above (with lamps as our own lights): every flame and lamp of the whole
    // game's list (flame_table.hpp) gives a light from its own picture once the game has drawn it in this zone: at the
    // flame's place, its colour and its share of full strength as the game draws it, its reach and power by its drawn
    // size (lamp_of_size). A light the game hangs within 4 units of it gives way to it. One not drawn yet stays as above.
    uint32_t lamps_flames = 0;
    // The game's water, a trial (with our own light): where the game marks water (the zone's water map, water_map.hpp:
    // what characters wade and splash by), the colours the game paints under the water's level stay whatever Baked
    // Shading says (they are the game's water in Windurst and 79 other zones), and path tracing's water mirror lies on
    // all such water, the sea the game draws as a moving sheet included. Off: the water mirror on the game's water
    // planes only, as before.
    uint32_t water = 0;
    // With lamps as our own lights: a lantern's glass (its own surface, SceneRegistry::lamp_glass) takes its lamp's light
    // evenly whichever way it faces, as lit by the flame inside it (the game lit it from outside, its light hung below).
    // The hood or housing beside it keeps ordinary light.
    uint32_t lamps_body = 0;
    // How many times farther away the zone's lamps stay in sight (a lamp's flame, glow and crystal: the effects the zone's
    // data file places, and the scenery piece they hang in), 1 to 5; 1: the game's (25 to 55 units for most lamps).
    float lamps_far = 3.f;
    // Which glowing things are lamps (with lamps as our own lights): a kind of placed picture painted as a
    // glowing plant or mushroom, a crystal or a window (LampGlow, by its textures' names) takes the game's light near it
    // and gives lamps of its kind a light only while its switch is on. Off, it looks as the game draws it and a light the
    // game hung by it stays where the game has it.
    uint32_t lamps_plants = 0, lamps_crystals = 1, lamps_windows = 1;
    // Where the light meters see no open sky (a closed-in room, hall or cave in a zone lit by the sun or moon: the
    // Metalworks' lifts, the Eldieme Necropolis), with bounce light: the game's light kept as it gives it, its ambient and
    // the zone's light at cave_light, nothing traced, no meters' light, our lamps on top
    // Off: the zone's light is traced there as everywhere.
    uint32_t lamps_enclosed = 1;
    // The tuning tab, with our own light: `sun_darkness` (-1 to 1) moves that share of
    // the ambient light into the sun or moon (above 0: darker shade, a surface facing the light keeps its brightness) or of
    // the sun or moon into the ambient light (below 0: lighter shade); `sun_characters_shade` (0 to 1) does the same for
    // characters, darker only. `sun_tuning` off shows the start (0, 0) for comparing, without losing the picks.
    float sun_darkness = 0.f, sun_characters_shade = 0.f;
    uint32_t sun_tuning = 1;
    // Checks of whose light is whose, with our own light (not remembered by the add-on): off, our scenery gets no light
    // of the game's own (its ambient, its other directional lights, its lamps: our sun or moon, the light meters and our
    // lamps light it; the game's light made ours turns it off);
    // `scenery_paint` off, the shade in our scenery's painted vertex colours is taken out whole (paint_shade 0);
    // `characters_ambient` off, characters get no ambient light.
    uint32_t game_light = 1, scenery_paint = 1, characters_ambient = 1;
    // The painted colours' dial, with our own light: how much of the shade painted into our scenery's corners is kept, 1
    // all of it (as the game has it) to 0 none; the paint's hue stays, and paint brighter than the game's neutral grey (a
    // glowing piece) is left as it is. Trees and fences keep theirs. Our own light shades corners itself (contact
    // shading, bounce light), so the game's painted shade under it darkens them twice. `scenery_paint` off is this at 0.
    // (ffxi-linux's idea: brightness and hue apart.)
    float paint_shade = 1.f;
    // Reflective gear's shine as the PS2 drew it (portfix's finding, read in the PC client: the matrix it gives a
    // reflective body takes the normal straight as its place in the reflection picture, so a face turned to the camera
    // reads the picture's dark corner, and its strength byte is the PS2's, whose whole is 0x80, so the PC adds half): on,
    // the picture is read from its middle (a half plus half the normal) and added at full strength. Off: the PC game's own.
    uint32_t gear_shine = 0;
    // With FSR: path tracing's grain removed by AMD's FSR Ray Regeneration (Radeon RX 9000 and newer) instead of our own
    // grain remover, where it runs (else ours: the panel says why). Off: ours everywhere.
    uint32_t traced_regen = 0;
    // Screen streaks from the sun, with the sun and moon shadows (in the headset each eye its own): the bright sky near the sun gathered
    // along lines toward its place on the screen, so its light seems to spill past roof edges and through branches (the
    // classic "god rays", as VanaCore and XI on Anything draw them). Painted on the picture: only with the sun in front of
    // you, and not tied to the traced shadows. 0 none (the start), to 1.
    float streaks = 0.f;
    // Halos round lamps and torches, with lamps and torches as our own lights: a soft glow in the air round each, a
    // few units wide, more in ground mist. Worked out without rays, so a wall beside a lamp does not shade its halo.
    // 0 none (the start), to 1.
    float halos = 0.f;
    // The air, with light shafts or ground mist: `air_fog` (0 to 1) lets the air's thickness follow the game's fog range
    // (thick on a foggy day, thin on a clear one); 0: the same air everywhere, as before.
    float air_fog = 0.f;
    // Contact shading (ambient occlusion), with our own sun light:
    // corners, creases and the ground at a character's feet lose `ao_strength` (0 to 1) of their light other than the
    // sun's and the lamps', by how closed-in they are within `ao_radius` units (0.25 to 4). `ao_view`: the shading
    // alone on white (a check, not remembered). Characters take it too, from their own point (while lamps and torches
    // light characters: the normal they write for them is the one it needs).
    uint32_t ao = 0;
    float ao_strength = 0.6f, ao_radius = 1.5f;
    uint32_t ao_view = 0;
    // Path tracing, with our own light, bounce light and lamps as our own lights (in the headset for each eye): every pixel
    // of our scenery, characters, trees and fences sends random rays each frame (the sun or moon, lamps and torches, one
    // bounce that ends in the light meters, the open sky), and NVIDIA's Ray Reconstruction removes the grain in DLSS's
    // place (with FSR, our own grain remover before it: look_clean.hlsl). Off:
    // today's light (the sun, lamp, contact shading and soft edges' passes). `traced_bounces` 1 to 3: how many bounces are
    // traced before the meters' light is read (1 the least grain).
    uint32_t traced = 0, traced_bounces = 1;
    // ... `traced_characters` (0.5 to 3): the dial on characters' light under path tracing, the sun's or moon's share on
    // them included; 1 keeps them as bright as today's picture has them (look_bounce.hlsl's truth_pixel). `traced_view`: a
    // check view of its light (look_protocol.hpp's TracedView...; not remembered by the add-on).
    float traced_characters = 1.f;
    uint32_t traced_view = 0;
    // ... `traced_lamps`: how many lamps and torches a pixel picks at random each frame, by how much each would give (0:
    // a ray to every lamp in reach, as today's lamp pass; 1 or 2: the cost no longer grows with the lamps). `traced_preset`:
    // Ray Reconstruction's model (0 NVIDIA's default, 1 D, 2 E, 3 F).
    uint32_t traced_lamps = 1, traced_preset = 0;
    // ... surface shine: our scenery mirrors what is around it, by `traced_shine` (0: matte, as the game draws it; to 1:
    // a quarter looking straight at a surface, all of it at a grazing look), spread by `traced_rough` (0.05 a mirror to 1).
    // One dial for all scenery: the game's files say nothing of which surfaces shine.
    float traced_shine = 0.f, traced_rough = 0.35f;
    // ... which surfaces take it: on, by each surface's material (the material labels: how much and how sharp by its
    // kind, metal in its own colour, none where its material is not known) and a floor whole, a wall a quarter; never by
    // its colour. Off: every surface alike.
    uint32_t traced_surfaces = 1;
    // ... and what a mirror shows of the things in the picture: on, as the game drew them (a character with its textures
    // and gear, a lantern's flare, a spell's light, wherever the mirrored spot is also in view); off, a character as a
    // figure in one colour and no effects, as before.
    uint32_t traced_screen = 1;
    // Water that mirrors, with path tracing or ray tracing (there with bounce light and lamps as our own lights): the sky,
    // the shore and the buildings, more the flatter you look across it.
    // The water itself stays the game's. Without Water (Trial), only where a zone's scenery holds the game's own water planes (models named
    // "water...": Bastok Markets); where the water is the game's effect alone (Windurst Waters) there is no mirror yet.
    // 0 none (the start), to 1.
    float traced_water = 0.f;
    // Material maps (material_maps.hpp, Vana Client-compatible material pack read from `native.material_pack`): with our own light,
    // our scenery's textures take the pack's relief in the sun and moon, and its bent normal goes to path tracing's lamps,
    // bounces, mirrors and grain remover; with surface shine, each texel's roughness makes its mirror sharper or blurrier,
    // stronger or weaker. Their tilt: 0 none (the start), 1 as the pack made it, to 1.25 (3 before December 2026: more
    // only overdid the look; a saved value above comes in at 1.25).
    float material_maps = 0.f;
    // ... and their check (not remembered by the add-on): green over our scenery where its texture has maps, red where the
    // pack has none for it; the textures are looked up with the dial at 0 too.
    uint32_t material_check = 0;
    // Effect Lighting: light from the game's effects, with lamps as our own lights (effect_lights.inl): a spell, an
    // ability, a weapon skill, a monster's or a pet's move, an item, a synthesis, a glowing weapon lights what is around it,
    // with shadows, in the frame it shows. `effect_light` the switch; each group's strength (0: none; to 3; effect_kinds.hpp):
    // `spell_light` spells (with casting circles), `ability_light` job abilities (Dancer's and Rune
    // Fencer's too), `skill_light` weapon skills, `monster_light` monsters' moves, `pet_light` pets', avatars' and trusts',
    // `item_light` items, `craft_light` synthesis, `weapon_light` the glow a level-119 Relic, Mythic or Empyrean weapon puts
    // round its wielder (each character's its own light; issue 135), `emote_light` a job emote's aura (the same, issue 221). Whose light: `effect_mine` yours, `effect_players`
    // other players', `effect_others` monsters' and NPCs'. `spell_reach` how far it carries, in units (3 to 15; values
    // kept from an earlier RTX Remix setup: strength 1, reach 7). `spell_most`: the most of those lights at once (64 to
    // 512), the farthest from the camera left out past it.
    float spell_light = 1.f, spell_reach = 7.f, weapon_light = 1.f, emote_light = 1.f, spell_most = 512.f;
    float ability_light = 1.f, skill_light = 1.f, monster_light = 1.f, pet_light = 1.f, item_light = 1.f, craft_light = 1.f;
    uint32_t effect_light = 1, effect_mine = 1, effect_players = 1, effect_others = 1;
    // A's fork: a light of your own (effect_lights.inl's personal_light_slot), with lamps as our own lights: a small lamp
    // that follows the player character and lights what is around it, with shadows, as a lantern carried along.
    // `personal` on or off (off at start, so the look is unchanged until it is switched on); `personal_strength` 0 to 3
    // (1: about a spell's light up close); `personal_reach` how far it carries, in units (2 to 15); `personal_height` how
    // far above the character's feet it hangs, in units (0.5 to 4; about 3 is over the head); `personal_colour` an
    // entry of kPersonalColours (0 lantern, 1 candle, 2 soft white, 3 moonlight, 4 crystal, 5 rose); `personal_when` 0
    // always, 1 at night and in zones with no sun or moon, 2 at night only. The start values are A's own from live testing
    // (2026-12-04): strength 1, reach 6, 3.15 units up, Candle, at night and in dark zones.
    uint32_t personal = 0, personal_colour = 1, personal_when = 1;
    float personal_strength = 1.f, personal_reach = 6.f, personal_height = 3.15f;
    float personal_flicker = 0.f;   // A's fork: 0 to 1, how much it wavers as a flame does (0: steady)
    // A's fork: a light at your target's feet (effect_lights.inl's target_light_slot), with lamps as our own lights: where
    // the game's own character light points (it follows the target you select, and comes back to you when there is none),
    // while that is more than a unit from your character. `target` on or off (off at start); `target_strength` 0 to 3;
    // `target_reach` 2 to 15 units; `target_height` units over the target's feet (0 to 3); `target_colour` an entry of
    // kPersonalColours; `target_glide` how it moves to a new target: 0 fades out and in again there, 1 glides across.
    uint32_t target = 0, target_colour = 4, target_glide = 1;   // (glide: A's pick, 2026-12-04)
    float target_strength = 0.75f, target_reach = 4.f, target_height = 0.4f;
    // A's fork: spells' and abilities' light fades out over `spell_fade` seconds once its effect is gone (0 to 5; 0: it
    // stops with the effect, as before). While the effect shows, its light flickers with it as before.
    // A's fork: lights on named things (named_lights.inl): portals, avatars, monsters named in xiris\named-lights.txt.
    // On at start (the list decides what is lit).
    uint32_t named = 1;
    // A's fork: the Target Light's glide, the share of the way it goes each frame (0.04 to 0.4; 0.2).
    float target_glide_speed = 0.2f;
    // A's fork: seasons by the Vana'diel calendar (look_seasons in look_helper.inl): with our own light, the sun's path
    // tilts toward the south from 0 at midsummer (6/21) to `season_tilt` degrees at midwinter (12/21) and the moon's the
    // other way, in place of Sun & Moon Path Tilt. Off at start. `moon_phase` 0 to 1: how much dimmer the moonlight is at
    // the new moon than at the full (the Windower add-on says the moon), 0 off.
    uint32_t seasons = 0;
    float season_tilt = 45.f, moon_phase = 0.5f;
    // A's fork: small shadows' softness, with soft edges: the shadows of characters (players, NPCs, monsters) and of grass
    // and plants spread their edges up to `small_soft` units wide (0 to 0.5; 0 off: as the light's size alone makes them,
    // near-sharp so close to the ground), whatever the sun's size; the sun's and moon's shadows only, not lamps'.
    // look_role.cpp turns it into a blocker distance; look_sun.hlsl's nearest().
    float small_soft = 0.f;
    // A's fork: each light moved along the ground toward the camera (below 0: away), at its height, in units (-4 to 4;
    // 0: where it was): the personal light, the target light, the casting glows (named_lights.inl's toward_eye).
    float personal_toward = 0.f, target_toward = 0.f, cast_toward = 0.f;
    // A's fork: what each offset above is measured from: 0 the camera (toward it), 1 the character's facing (in front;
    // below 0 behind), as the Windower add-on says it (effect_lights.inl's facing_forward).
    uint32_t personal_place = 0, target_place = 0;
    // A's fork: a second light at your target, apart from the one at its feet: to light the body (Target Body Light).
    uint32_t target2 = 0, target2_place = 1;
    float target2_strength = 0.6f, target2_reach = 4.f, target2_height = 1.4f, target2_toward = 1.f;
    // A's fork: a glow while someone casts (casting_lights_slot in named_lights.inl), from the Windower add-on's word on
    // each cast: coloured by the magic's type, at the caster. `cast_light` its strength (0 to 3; 0.4), `cast_reach` units
    // (2 to 10; 4); whose: you, your party and alliance, other players, monsters yours (claimed by your party or your
    // target), other monsters.
    float cast_light = 0.4f, cast_reach = 4.f;
    uint32_t cast_self = 1, cast_party = 1, cast_others = 0, cast_mobs_ours = 1, cast_mobs_others = 0;
    float spell_fade = 0.5f;
    // Light shafts, with the sun and moon shadows: the air glows where the
    // sun or moon reaches it and stays dark behind what blocks it, strongest looking toward the light;
    // `shaft_strength` 0 to 2.
    uint32_t shafts = 0;
    float shaft_strength = 0.5f;
    // Far glow cards: the game draws its glows as cards kept flat to the
    // screen, and a big one standing in the scenery swings through it as the camera tips. `glows_still`: a big card
    // that stands still in the world is turned toward the character (else the eye) instead, at the lean it has from the usual camera
    // height, so it holds still;
    // `glows` off: such cards are not drawn. Both need only the look; small glows (flames, sparks, spells) are the game's.
    uint32_t glows = 1, glows_still = 1;
    // `lamp_halos` off: the game's flat glow cards at lamps (a lamp kind's placed flat picture, turned to the screen) are
    // not drawn; the lamp's own light and its flame stay. Needs lamps as our own lights (the kinds come from their pairing).
    uint32_t lamp_halos = 1;
    // the sun and moon move smoothly. The game's clock feeds its arc routine in 2.4-second steps; on, that one call
    // gets the same time without the steps, so the game's light (its own lighting of everything, and our shadows with it)
    // creeps instead of jumping. Independent of `sun`; the game's time itself is unchanged. A switch takes effect at the
    // start of the next game minute.
    uint32_t sun_smooth = 1;
    // A held time of day, for staging a scene or testing without waiting for the hour: the sun and moon, and the zone's
    // light colours, fog, sky and weather look, as at `sun_hour` (0 to 24, Vana'diel hours) while `sun_stage` is on. The
    // lamps that go by the hour follow it too (zone_environment.hpp); the game's own clock is unchanged (NPCs and everything
    // else keep it). A check: not remembered, kept with the look off.
    uint32_t sun_stage = 0;
    float sun_hour = 12.f;
    // ... or the day sped up from `sun_hour`, a whole day each `sun_day_minutes` real minutes, round and round until turned
    // off (for filming): `sun_run`, a check the same way; it holds the time of day by itself, `sun_stage` or not.
    uint32_t sun_run = 0;
    float sun_day_minutes = 1.f;
    // Player settings outside the look (the master switch leaves them alone): vertical sync, the game's own
    // character shadows (its simple shadows under characters, which the ray-traced sun does not replace yet), and full
    // detail: every scenery piece drawn with its most detailed model at every distance, ours and the game's (no swap to
    // plainer stand-ins farther away; the lodfix add-on built in).
    uint32_t vsync = 0, game_shadows = 0, detail = 0;
    // HDR output (screen_hdr.hpp; outside the master switch as vsync): on, while Windows shows HDR on the window's screen
    // the picture goes out as HDR10, the game's white at `hdr_white` nits (0: Windows' own SDR content brightness, else
    // 80 to 480); off, the 8-bit picture as before. With the helper's light (an HDR world), its light above white goes up to
    // `hdr_peak` nits (0: the screen's own, as Windows has it; else 200 to 10000), the sun's or moon's share on lit surfaces
    // at `hdr_sun` times and the open sky at `hdr_sky` times (1 to 3; 1: as the game draws them).
    uint32_t hdr = 0;
    float hdr_white = 200.f, hdr_peak = 0.f, hdr_sun = 1.5f, hdr_sky = 1.5f;
    // The frame limit, XIris's own (game_time.cpp; outside the master switch as vsync): 0 off, 1 the screen (with vsync the
    // screen holds it; else a little under its refresh), or 20 to 1000 frames a second; and behind other windows (0 as in
    // front, else 5 to 1000). Out of the world the game is never run faster than 60.
    uint32_t fps_limit = 1, fps_background = 0;
    uint32_t cutscene_speed = 1;   // cutscenes played this many times as fast (1 normal, to 6; game_time.cpp)
    // Frame generation (the helper; flat only): the frames made between each two the game draws, 0 off, 1 2x, 2 3x, 3 4x (no
    // more than the maker allows: fewer then), shown evenly between them, the interface laid over each; the frame limit holds
    // the game at the rate shown over this plus one (frame_presenter.cpp). `framegen_by` (LookUpscaler's values): who makes
    // them, automatically (NVIDIA's DLSS Frame Generation where it runs, else AMD's FSR), NVIDIA or AMD (2x at most); the
    // frame's choice (look_frame.inl) is never automatic.
    uint32_t framegen = 0, framegen_by = 0;
    // DLSS 5 (NVIDIA's neural rendering in the helper, a trial; flat only): the finished world picture, after the upscaler
    // and before frame generation and the interface, redone by NVIDIA's model. NVIDIA's file for it (nvngx_dlssnr.dll) is
    // in none of its SDKs and XIris does not ship it: a player who has it puts it where nvngx_dlss.dll is.
    // Its own dials run as far as NVIDIA's file takes them, not as far as looks sensible (tried on nvngx_dlssnr.dll
    // 310.9.16, December 2026): `dlss5_amount`: how far from our picture toward its own, 0 (ours, and nothing runs) to 8
    // (NVIDIA's own amount stops at 1, so past 1 the helper lays its change on again: past its own picture);
    // `dlss5_tone`, `dlss5_detail`: how far it may change brightness and colour, and fine shading and surface detail;
    // `dlss5_skin`: its detail on skin alone, where its own mask finds skin (`dlss5_automask`; without it this does
    // nothing, in NVIDIA's file itself). Each 0 to its top (look_dlss5_top and the three after it): NVIDIA's own renderer
    // stops at 1 and its file refuses no number; at 8 the picture is discoloured but whole, at 16 it is noise; tone,
    // detail and skin stop sooner (3, 1.5, 4), where it starts to break up in play. Tone and detail start at 1, the model's
    // whole change, where the community's DLSS 5 tools start them (NVIDIA's own renderer, RTX Remix, starts them at 0.3
    // and 0.7: on this game's picture that is a change hard to see). Skin starts at 0, not Remix's 0.5: on this game's
    // small painted faces its skin detail darkens the eyes and roughens the skin up close, and leaving faces be is what
    // DLSS 5 tools and games were found to do with old painted games (December 2026).
    // `dlss5_look`: its look, 0 default, 1 natural, 2 cinematic (its file has these three);
    // `dlss5_model`: which of its models, 0 NVIDIA's default (with a newer file, its newer model), 1 A (the first),
    // 2 B (October 2026's), 3 C, 4 D (NVIDIA's own numbers; a model the file does not hold gives its default).
    // `dlss5_passes`: how many times its model runs, each on the picture the one before made, 1 to 4 (each costs the
    // whole time and video memory again; one is the start, and what the tools that offer more advise).
    uint32_t dlss5 = 0, dlss5_look = 0, dlss5_automask = 1, dlss5_model = 0, dlss5_passes = 1;
    float dlss5_amount = 1.f, dlss5_tone = 1.f, dlss5_detail = 1.f, dlss5_skin = 0.f;
    // ... and our own mixing of its change onto our picture, by the helper's own pass: tools, off at first (`dlss5_mix`
    // 0: its picture as NVIDIA made it, and none of the dials below does anything). `dlss5_keep`: our own broad light kept, 0 to
    // 1 (its change of brightness over wide areas is taken back out: our shadows and lamp light stay as we lit them, its
    // fine detail stays too); `dlss5_colors`: its colours, 0 (ours kept, at its brightness) to 1; `dlss5_brighten` and
    // `dlss5_darken`: how far any spot may get brighter or darker, 0 (not at all) to 1 (no limit; look_dlss5_limit);
    // `dlss5_lights`: near-white lights (flames, glows, spells' cores) stay ours; `dlss5_characters`, `dlss5_effects`,
    // `dlss5_sky`: the share of its change that characters (told only where our own lighting draws), the game's effects
    // (DLSS's effects mask) and the sky take, 0 to 1; `dlss5_size`: the size its model works at, 0 the picture's, 1 three
    // quarters of it each way, 2 two thirds, 3 a half (faster; its detail softer); `dlss5_compare`: a check, the left half
    // of the picture without it. Its presets (look_dlss5_preset) set the mixing, tone, detail and keep together.
    uint32_t dlss5_mix = 0, dlss5_lights = 1, dlss5_size = 0, dlss5_compare = 0;
    float dlss5_keep = 0.5f, dlss5_colors = 1.f, dlss5_brighten = 1.f, dlss5_darken = 1.f;
    float dlss5_characters = 1.f, dlss5_effects = 0.5f, dlss5_sky = 0.5f;
    uint32_t view = 0;          // what the window shows: 0 the picture, else a check view (LookView)
    uint32_t stats_frames = 0, stats_serial = 0;   // "stats N": the motion error per kind over the next N frames, logged
    uint32_t helper_serial = 0; // +1 on every "helper on|mark" (a new try after a failure, even with no change of value)
    uint32_t revision = 0;
    // What is on screen (a check view included); a statistics request or a new try of the helper is not a change.
    bool operator==(const LookOptions &o) const;
};
// The tops of DLSS 5's own four dials (LookOptions::dlss5_amount and the three after it): Amount 8; Light and Color 3,
// Detail 1.5, Faces and Skin 4, past which the picture breaks up in play. A value above its top (a look saved while they
// reached 8) comes in at the top, wherever it arrives (look_apply_command, look_read_ini).
constexpr float look_dlss5_top = 8.f, look_dlss5_tone_top = 3.f, look_dlss5_detail_top = 1.5f, look_dlss5_skin_top = 4.f;
// The settings, a line each, in the order the values give them (look_values): each one's key in the values, the panels'
// saved files and settings codes, its typed command's words before the value ("sun soft on"), its xiris.ini key, and what
// it takes: a switch its two words (the command's and the ini's: off and on unless it says; `whole`, the ini's is a whole
// number, 0 off and anything else on), a number its range (typed and in the ini) and its digits in the values. The values,
// operator==, look_read_ini, look_apply_command and the panels' commands walk it. A setting with code of its own says so:
// `own`, its typed command is look_apply_command's own (a choice of words, a top of its own, a side effect), the panels
// still send it as the line says; `capped`, a number above its top comes in at the top, never refused (a top lowered
// after looks were saved with more); no command or ini key, its own code reads it there (or it has none); a key alone,
// worked out for the values. Not here: the order the panels send them in and the rows they show (panel_rows.cpp), the
// start values (look_start), the presets, and the words in the log (look_describe).
struct LookSetting {
    const char *key, *command, *ini;   // (key nullptr: not in the values)
    uint32_t LookOptions::*u = nullptr;   // a switch or a whole number
    float LookOptions::*f = nullptr;      // or a number
    const char *off = nullptr, *on = nullptr;
    float lo = 0, hi = 0;
    int digits = 3;
    bool whole_ini = false, own_command = false, cap_above = false;
    constexpr LookSetting whole() const { LookSetting s = *this; s.whole_ini = true; return s; }
    constexpr LookSetting capped() const { LookSetting s = *this; s.cap_above = true; return s; }
    constexpr LookSetting own() const { LookSetting s = *this; s.own_command = true; return s; }
};
constexpr LookSetting look_switch(const char *key, const char *command, const char *ini, uint32_t LookOptions::*u,
                                  const char *off = "off", const char *on = "on") {
    LookSetting s{key, command, ini};
    s.u = u, s.off = off, s.on = on;
    return s;
}
constexpr LookSetting look_number(const char *key, const char *command, const char *ini, float LookOptions::*f, float lo, float hi,
                                  int digits = 3) {
    LookSetting s{key, command, ini};
    s.f = f, s.lo = lo, s.hi = hi, s.digits = digits;
    return s;
}
// A whole number typed as a number in its range (look_apply_command rounds it: its own code).
constexpr LookSetting look_count(const char *key, const char *command, uint32_t LookOptions::*u, float lo, float hi) {
    LookSetting s{key, command, nullptr};
    s.u = u, s.lo = lo, s.hi = hi;
    return s.own();
}
// A choice of words, its own code in the command, the ini and the panels' commands.
constexpr LookSetting look_choice(const char *key, uint32_t LookOptions::*u) {
    LookSetting s{key, nullptr, nullptr};
    s.u = u;
    return s;
}
constexpr LookSetting look_worked_out(const char *key) { return LookSetting{key, nullptr, nullptr}; }
inline constexpr LookSetting kLookSettings[] = {
    look_switch("look", "look", "native.look", &LookOptions::look),
    look_switch(nullptr, "motion", "native.motion", &LookOptions::motion),
    look_switch(nullptr, "jitter", "native.jitter", &LookOptions::jitter).own(),   // (and "jitter big N")
    look_switch(nullptr, "mipbias", "native.mip_bias", &LookOptions::mip_bias),
    look_choice("world", &LookOptions::world),   // game, screen or 25 to 200; "next" (native.world_size)
    look_switch("resize", "resize", "native.scene_resize", &LookOptions::resize, "game", "sharp"),
    look_switch("names", nullptr, "native.names_after", &LookOptions::names_after),   // typed: "names before|after"
    look_choice("dlss", &LookOptions::dlss),
    look_switch("sun", "sun", "native.rt_sun", &LookOptions::sun),
    look_number("sun_strength", "sun strength", "native.rt_sun_strength", &LookOptions::sun_strength, 0, 1),
    look_switch("sun_smooth", "sun smooth", "native.rt_sun_smooth", &LookOptions::sun_smooth),
    look_switch("sun_own", "sun own", "native.rt_sun_own", &LookOptions::sun_own),
    look_switch("sun_rock", "sun rock", "native.rt_sun_rock", &LookOptions::sun_rock, "round", "flat"),
    look_switch("sun_soft", "sun soft", "native.rt_sun_soft", &LookOptions::sun_soft),
    look_number("sun_size", "sun size", "native.rt_sun_size", &LookOptions::sun_size, 0.1f, 2),
    look_switch("sun_bounce", "sun bounce", "native.rt_bounce", &LookOptions::sun_bounce),
    look_number("bounce_strength", "bounce strength", "native.rt_bounce_strength", &LookOptions::bounce_strength, 0, 3),
    look_number("bounce_sky", "bounce sky", "native.rt_bounce_sky", &LookOptions::bounce_sky, 0, 3),
    look_number("bounce_back", "bounce back", "native.rt_bounce_back", &LookOptions::bounce_back, 0, 1),
    look_number("bounce_colour", "bounce colour", "native.rt_bounce_colour", &LookOptions::bounce_colour, 0, 1),
    look_number("bounce_floor", "bounce floor", "native.rt_bounce_floor", &LookOptions::bounce_floor, 0, 1),
    look_number("sun_darkness", "sun darkness", "native.rt_sun_darkness", &LookOptions::sun_darkness, -1, 1).own(),   // (a slider's 0 is 0)
    look_number("sun_characters_shade", "sun characters shade", "native.rt_sun_characters_shade", &LookOptions::sun_characters_shade, 0, 1).own(),   // (the same)
    look_switch("sun_tuning", "sun tuning", nullptr, &LookOptions::sun_tuning),
    look_choice("view", &LookOptions::view),
    look_switch("game_light", "sun gamelight", nullptr, &LookOptions::game_light),
    look_switch("scenery_paint", "sun paint", nullptr, &LookOptions::scenery_paint),
    look_switch("characters_ambient", "sun charambient", nullptr, &LookOptions::characters_ambient),
    look_switch("vsync", "vsync", "native.vsync", &LookOptions::vsync).whole(),
    look_switch("gameshadows", "gameshadows", "native.legacy_shadows", &LookOptions::game_shadows).whole(),
    look_switch("detail", "detail", "native.full_detail", &LookOptions::detail).whole(),
    look_switch("aniso", "aniso", "native.aniso", &LookOptions::aniso),
    look_number("sharpen", "sharpen", "native.sharpen", &LookOptions::sharpen, 0, 1),
    look_switch("sun_horizon", "sun horizon", "native.rt_sun_horizon", &LookOptions::sun_horizon),
    look_number("sun_horizon_height", "sun fadeheight", "native.rt_sun_horizon_height", &LookOptions::sun_horizon_height, 2, 30),
    look_number("sun_tilt", "sun tilt", "native.rt_sun_tilt", &LookOptions::sun_tilt, -45, 45),   // (the slider: 0 to 45)
    look_number("night", "night", "native.night", &LookOptions::night, 0, 1),
    look_number("mist", "mist", "native.mist", &LookOptions::mist, 0, 1),
    look_number("bounce_lamp_strength", "bounce lampstrength", "native.rt_bounce_lamp_strength", &LookOptions::bounce_lamp_strength, 0, 3),
    look_switch("lamps_own", "lamps", "native.rt_lamps", &LookOptions::lamps_own),
    look_number("lamp_strength", "lamps strength", "native.rt_lamps_strength", &LookOptions::lamp_strength, 0, 3),
    look_number("lamp_reach", "lamps reach", "native.rt_lamps_reach", &LookOptions::lamp_reach, 1, 4),
    look_switch("bounce_caves", "bounce caves", "native.rt_bounce_caves", &LookOptions::bounce_caves),
    look_number("lamp_size", "lamps size", "native.rt_lamps_size", &LookOptions::lamp_size, 0, 1),
    look_switch("ao", "ao", "native.rt_ao", &LookOptions::ao),
    look_number("ao_strength", "ao strength", "native.rt_ao_strength", &LookOptions::ao_strength, 0, 1),
    look_number("ao_radius", "ao radius", "native.rt_ao_radius", &LookOptions::ao_radius, 0.25f, 4),
    look_switch("ao_view", "ao view", nullptr, &LookOptions::ao_view).own(),   // (one view at a time)
    look_switch("dlss_effects", "dlss effects", "native.dlss_effects", &LookOptions::dlss_effects),
    look_switch("shafts", "shafts", "native.rt_shafts", &LookOptions::shafts),
    look_number("shaft_strength", "shafts strength", "native.rt_shafts_strength", &LookOptions::shaft_strength, 0, 2),
    look_switch("glows", "glows", "native.glows", &LookOptions::glows),
    look_switch("glows_still", "glows still", "native.glows_still", &LookOptions::glows_still),
    look_switch("lamp_halos", "glows lamps", "native.lamp_halos", &LookOptions::lamp_halos),
    look_number("rock_soft", "sun rocksoft", "native.rt_sun_rocksoft", &LookOptions::rock_soft, 0, 1).own(),   // (a slider's 0 is 0)
    look_switch("lamps_balls", "lamps balls", "native.rt_lamps_balls", &LookOptions::lamps_balls),
    look_switch("lamps_all", "lamps all", "native.rt_lamps_all", &LookOptions::lamps_all),
    look_switch("lamps_plants", "lamps plants", "native.rt_lamps_plants", &LookOptions::lamps_plants),
    look_switch("lamps_crystals", "lamps crystals", "native.rt_lamps_crystals", &LookOptions::lamps_crystals),
    look_switch("lamps_windows", "lamps windows", "native.rt_lamps_windows", &LookOptions::lamps_windows),
    look_switch("lamps_body", "lamps body", "native.rt_lamps_body", &LookOptions::lamps_body),
    look_switch("lamps_enclosed", "lamps enclosed", "native.rt_lamps_enclosed", &LookOptions::lamps_enclosed),
    look_switch("bounce_ours", "bounce ours", "native.rt_bounce_ours", &LookOptions::bounce_ours),
    look_number("cave_light", "cave light", "native.rt_cave_light", &LookOptions::cave_light, 0, 2),
    look_choice("vr_dlss", &LookOptions::vr_dlss),   // "dlss vr <mode>" (native.vr_dlss)
    look_number("vr_edge", "vr edge", "native.vr_edge", &LookOptions::vr_edge, 0, 60),
    look_number("min_light", "bounce minimum", "native.rt_min_light", &LookOptions::min_light, 0, 3),
    look_number("glow_light", "bounce glowing", "native.rt_glow_light", &LookOptions::glow_light, 0, 1),
    look_switch("traced", "traced", "native.rt_traced", &LookOptions::traced),
    look_count("traced_bounces", "traced bounces", &LookOptions::traced_bounces, 1, 3),
    look_number("traced_bodies", "traced characters", "native.rt_traced_bodies", &LookOptions::traced_characters, 0.5f, 3),   // (and its older ini key)
    look_choice("traced_view", &LookOptions::traced_view),
    look_count("traced_lamps", "traced lamps", &LookOptions::traced_lamps, 0, 2),
    look_choice("traced_preset", &LookOptions::traced_preset),
    look_number("spell_light", "lamps spells", "native.rt_spell_light", &LookOptions::spell_light, 0, 3),
    look_number("spell_reach", "lamps spellreach", "native.rt_spell_reach", &LookOptions::spell_reach, 3, 15),
    look_number("weapon_light", "lamps weapons", "native.rt_weapon_light", &LookOptions::weapon_light, 0, 3),
    look_number("emote_light", "lamps emotes", "native.rt_emote_light", &LookOptions::emote_light, 0, 3),
    look_number("spell_most", "lamps spellmost", "native.rt_spell_most", &LookOptions::spell_most, 64, 512),
    look_number("traced_shine", "traced shine", "native.rt_traced_shine", &LookOptions::traced_shine, 0, 1),
    look_number("traced_rough", "traced rough", "native.rt_traced_rough", &LookOptions::traced_rough, 0.05f, 1),
    look_number("paint_shade", "sun paintshade", "native.rt_paint_shade", &LookOptions::paint_shade, 0, 1),
    look_number("air_fog", "shafts fog", "native.air_fog", &LookOptions::air_fog, 0, 1),
    look_switch("gear_shine", "sun gearshine", "native.gear_shine", &LookOptions::gear_shine),
    look_switch("traced_surfaces", "traced surfaces", "native.rt_traced_surfaces", &LookOptions::traced_surfaces),
    look_number("streaks", "shafts streaks", "native.rt_streaks", &LookOptions::streaks, 0, 1),
    look_switch("traced_screen", "traced screen", "native.rt_traced_screen", &LookOptions::traced_screen),
    look_number("halos", "lamps halos", "native.rt_halos", &LookOptions::halos, 0, 1),
    look_number("traced_water", "traced water", "native.rt_traced_water", &LookOptions::traced_water, 0, 1),
    look_number("lamps_far", "lamps far", "native.rt_lamps_far", &LookOptions::lamps_far, 1, 5),
    look_switch("cel", "cel", "native.cel", &LookOptions::cel),
    look_number("cel_outline", "cel outline", "native.cel_outline", &LookOptions::cel_outline, 0, 1),
    look_number("cel_width", "cel width", "native.cel_width", &LookOptions::cel_width, 0.5f, 4),
    look_number("cel_detail", "cel detail", "native.cel_detail", &LookOptions::cel_detail, 0, 1),
    look_number("cel_fade", "cel fade", "native.cel_fade", &LookOptions::cel_fade, 0, 200),
    look_number("cel_shade", "cel shade", "native.cel_shade", &LookOptions::cel_shade, 0, 1),
    look_number("cel_tones", "cel tones", "native.cel_tones", &LookOptions::cel_tones, 2, 8),
    look_switch("effect_light", "lamps effects", "native.rt_effect_light", &LookOptions::effect_light),
    look_switch("effect_mine", "lamps frommine", "native.rt_effect_mine", &LookOptions::effect_mine),
    look_switch("effect_players", "lamps fromplayers", "native.rt_effect_players", &LookOptions::effect_players),
    look_switch("effect_others", "lamps fromothers", "native.rt_effect_others", &LookOptions::effect_others),
    look_number("ability_light", "lamps abilities", "native.rt_ability_light", &LookOptions::ability_light, 0, 3),
    look_number("skill_light", "lamps skills", "native.rt_skill_light", &LookOptions::skill_light, 0, 3),
    look_number("monster_light", "lamps monsters", "native.rt_monster_light", &LookOptions::monster_light, 0, 3),
    look_number("pet_light", "lamps pets", "native.rt_pet_light", &LookOptions::pet_light, 0, 3),
    look_number("item_light", "lamps items", "native.rt_item_light", &LookOptions::item_light, 0, 3),
    look_number("craft_light", "lamps crafting", "native.rt_craft_light", &LookOptions::craft_light, 0, 3),
    look_number("material_maps", "traced maps", "native.material_maps", &LookOptions::material_maps, 0, 1.25f).capped(),
    look_switch("material_check", "traced mapscheck", nullptr, &LookOptions::material_check),
    look_choice("fps_limit", &LookOptions::fps_limit),   // off, screen or 20 to 1000 (and native.max_fps)
    look_choice("fps_background", &LookOptions::fps_background),   // "fps background off|5 to 1000"
    look_choice("cutscene_speed", &LookOptions::cutscene_speed),   // "cutscene off|2 to 6"
    look_choice("framegen", &LookOptions::framegen),   // off, 2x, 3x, 4x (a new try of the helper)
    look_switch("vr_spacewarp", "spacewarp", "native.vr_spacewarp", &LookOptions::vr_spacewarp).whole(),
    look_switch("vr_ahead", "vr ahead", "native.vr_ahead", &LookOptions::vr_ahead).whole(),
    look_switch("hdr", "hdr", "native.hdr", &LookOptions::hdr).whole(),
    look_number("hdr_white", "hdr white", "native.hdr_white", &LookOptions::hdr_white, 0, 480, 0).own(),   // typed: 0 or 80 and up
    look_number("hdr_peak", "hdr peak", "native.hdr_peak", &LookOptions::hdr_peak, 0, 10000, 0).own(),   // typed: 0 or 200 and up
    look_number("hdr_sun", "hdr sun", "native.hdr_sun", &LookOptions::hdr_sun, 1, 3, 2),
    look_number("hdr_sky", "hdr sky", "native.hdr_sky", &LookOptions::hdr_sky, 1, 3, 2),
    look_worked_out("preset"), look_worked_out("preset_keys"),   // (look_preset_of, look_preset_keys)
    look_choice("upscaler", &LookOptions::upscaler),   // auto, dlss or fsr (a new try of the helper)
    look_choice("framegen_by", &LookOptions::framegen_by),   // "framegen by auto|dlss|fsr" (the same)
    look_switch("traced_regen", "traced regen", "native.rt_traced_regen", &LookOptions::traced_regen),
    look_switch("sun_stage", "sun stage", nullptr, &LookOptions::sun_stage),
    look_number("sun_hour", "sun hour", nullptr, &LookOptions::sun_hour, 0, 24).own(),   // (also as 18:30)
    look_switch("sun_run", "sun run", nullptr, &LookOptions::sun_run),
    look_number("sun_day_minutes", "sun daylength", nullptr, &LookOptions::sun_day_minutes, 0.25f, 10),
    look_switch("sun_maps", "sun maps", "native.rt_sun_maps", &LookOptions::sun_maps).own(),   // (a new try of the helper)
    look_switch("lamps_flames", "lamps flames", "native.rt_lamps_flames", &LookOptions::lamps_flames),
    look_switch("water", "water", "native.rt_water", &LookOptions::water),
    look_switch("dlss5", "dlss5", "native.dlss5", &LookOptions::dlss5).own(),   // (a new try of the helper)
    // DLSS 5's own four dials: above its top a value comes in as the top, typed or in the ini (kDlss5Dials).
    look_number("dlss5_amount", "dlss5 amount", nullptr, &LookOptions::dlss5_amount, 0, look_dlss5_top).own(),
    look_number("dlss5_tone", "dlss5 tone", nullptr, &LookOptions::dlss5_tone, 0, look_dlss5_tone_top).own(),
    look_number("dlss5_detail", "dlss5 detail", nullptr, &LookOptions::dlss5_detail, 0, look_dlss5_detail_top).own(),
    look_number("dlss5_skin", "dlss5 skin", nullptr, &LookOptions::dlss5_skin, 0, look_dlss5_skin_top).own(),
    look_choice("dlss5_look", &LookOptions::dlss5_look),   // default, natural or cinematic
    look_worked_out("dlss5_preset"),   // (look_dlss5_preset_of; "dlss5 preset <name>" sets it)
    look_choice("dlss5_size", &LookOptions::dlss5_size),   // full, high, balanced or performance
    look_number("dlss5_keep", "dlss5 keep", "native.dlss5_keep", &LookOptions::dlss5_keep, 0, 1),
    look_number("dlss5_colors", "dlss5 colors", "native.dlss5_colors", &LookOptions::dlss5_colors, 0, 1),
    look_switch("dlss5_lights", "dlss5 lights", "native.dlss5_lights", &LookOptions::dlss5_lights),
    look_number("dlss5_brighten", "dlss5 brighten", "native.dlss5_brighten", &LookOptions::dlss5_brighten, 0, 1),
    look_number("dlss5_darken", "dlss5 darken", "native.dlss5_darken", &LookOptions::dlss5_darken, 0, 1),
    look_number("dlss5_characters", "dlss5 characters", "native.dlss5_characters", &LookOptions::dlss5_characters, 0, 1),
    look_number("dlss5_effects", "dlss5 effects", "native.dlss5_effects", &LookOptions::dlss5_effects, 0, 1),
    look_number("dlss5_sky", "dlss5 sky", "native.dlss5_sky", &LookOptions::dlss5_sky, 0, 1),
    look_switch("dlss5_compare", "dlss5 compare", nullptr, &LookOptions::dlss5_compare),
    look_switch("dlss5_mix", "dlss5 mix", "native.dlss5_mix", &LookOptions::dlss5_mix),
    look_switch("dlss5_automask", "dlss5 automask", "native.dlss5_automask", &LookOptions::dlss5_automask),
    look_choice("dlss5_model", &LookOptions::dlss5_model),   // default, a, b, c or d
    look_count("dlss5_passes", "dlss5 passes", &LookOptions::dlss5_passes, 1, 4),
    // A's fork (My Lights): in the values, the saved look and xiris.ini here; their typed words in look_settings.cpp's
    // fork_option (lamps personal..., sun seasons..., kept as they were so saved commands still work).
    look_switch("personal", nullptr, "native.rt_personal", &LookOptions::personal).whole(),
    look_number("personal_strength", nullptr, "native.rt_personal_strength", &LookOptions::personal_strength, 0, 3),
    look_number("personal_reach", nullptr, "native.rt_personal_reach", &LookOptions::personal_reach, 2, 15),
    look_number("personal_height", nullptr, "native.rt_personal_height", &LookOptions::personal_height, 0.5f, 4),
    look_choice("personal_colour", &LookOptions::personal_colour),
    look_choice("personal_when", &LookOptions::personal_when),
    look_switch("target", nullptr, nullptr, &LookOptions::target),
    look_number("target_strength", nullptr, "native.rt_target_strength", &LookOptions::target_strength, 0, 3),
    look_number("target_reach", nullptr, "native.rt_target_reach", &LookOptions::target_reach, 2, 15),
    look_number("target_height", nullptr, "native.rt_target_height", &LookOptions::target_height, 0, 3),
    look_choice("target_colour", &LookOptions::target_colour),
    look_choice("target_glide", &LookOptions::target_glide),
    look_number("spell_fade", nullptr, "native.rt_spell_fade", &LookOptions::spell_fade, 0, 5),
    look_number("personal_flicker", nullptr, "native.rt_personal_flicker", &LookOptions::personal_flicker, 0, 1),
    look_switch("named", nullptr, "native.rt_named", &LookOptions::named).whole(),
    look_number("target_glide_speed", nullptr, nullptr, &LookOptions::target_glide_speed, 0.04f, 0.4f),
    look_switch("seasons", nullptr, nullptr, &LookOptions::seasons),
    look_number("season_tilt", nullptr, nullptr, &LookOptions::season_tilt, 0, 45),
    look_number("moon_phase", nullptr, nullptr, &LookOptions::moon_phase, 0, 1),
    look_number("cast_light", nullptr, nullptr, &LookOptions::cast_light, 0, 3),
    look_number("cast_reach", nullptr, nullptr, &LookOptions::cast_reach, 2, 10),
    look_switch("cast_self", nullptr, nullptr, &LookOptions::cast_self),
    look_switch("cast_party", nullptr, nullptr, &LookOptions::cast_party),
    look_switch("cast_others", nullptr, nullptr, &LookOptions::cast_others),
    look_switch("cast_mobs_ours", nullptr, nullptr, &LookOptions::cast_mobs_ours),
    look_switch("cast_mobs_others", nullptr, nullptr, &LookOptions::cast_mobs_others),
    look_number("small_soft", nullptr, nullptr, &LookOptions::small_soft, 0, 0.5f),
    look_number("personal_toward", nullptr, nullptr, &LookOptions::personal_toward, -4, 4),
    look_number("target_toward", nullptr, nullptr, &LookOptions::target_toward, -4, 4),
    look_number("cast_toward", nullptr, nullptr, &LookOptions::cast_toward, -4, 4),
    look_choice("personal_place", &LookOptions::personal_place),
    look_choice("target_place", &LookOptions::target_place),
    look_switch("target2", nullptr, nullptr, &LookOptions::target2),
    look_choice("target2_place", &LookOptions::target2_place),
    look_number("target2_strength", nullptr, nullptr, &LookOptions::target2_strength, 0, 3),
    look_number("target2_reach", nullptr, nullptr, &LookOptions::target2_reach, 2, 15),
    look_number("target2_height", nullptr, nullptr, &LookOptions::target2_height, 0, 4),
    look_number("target2_toward", nullptr, nullptr, &LookOptions::target2_toward, -4, 4),
};
// The same picture drawn: everything but the check view (a view change neither restarts motion nor splits a phase) and
// the sun (its toggle splits a phase in the log but keeps the motion and DLSS's history, so on and off compare cleanly),
// its strength, its cut-outs, characters, turned faces and our own light (the same way), the smooth sun and moon (the
// same way), vsync, the game's own character shadows and full detail.
inline bool look_same_picture(const LookOptions &a, const LookOptions &b) {
    return a.look == b.look && a.world == b.world && a.resize == b.resize && a.names_after == b.names_after && a.motion == b.motion
        && a.jitter == b.jitter && a.mip_bias == b.mip_bias && a.helper == b.helper && a.dlss == b.dlss && a.upscaler == b.upscaler;
}
inline bool LookOptions::operator==(const LookOptions &o) const {
    // (Not the revision, a statistics request, a new try of the helper, or sun_cutouts: not a setting.)
    if (!look_same_picture(*this, o) || jitter_frames != o.jitter_frames || dlss_last != o.dlss_last) return false;
    for (const LookSetting &s : kLookSettings)
        if (s.u ? this->*s.u != o.*s.u : s.f && this->*s.f != o.*s.f) return false;
    return true;
}
// Darker nights' share of the night by the Vana'diel minute of the day (0 to 1440): none from 07:00 to 17:00, rising to all
// of it by 20:00, held to 04:00 and falling to none by 07:00, eased at both ends.
inline float look_night_share(float minute) {
    const auto ease = [](float t) { t = t < 0.f ? 0.f : t > 1.f ? 1.f : t; return t * t * (3.f - 2.f * t); };
    if (minute >= 17 * 60) return ease((minute - 17 * 60) / 180.f);
    if (minute < 4 * 60) return 1.f;
    return 1.f - ease((minute - 4 * 60) / 180.f);
}
// The check views: Stage 2's, drawn by the motion pass in the picture's place (the helper is skipped meanwhile), and the
// sun's: the helper's sun pass colours each pixel by what it did there, shown at the picture's size with no
// DLSS (its history starts afresh after it); with the sun off, or a frame without the pass, the picture.
// With our own sun light, two more of the helper's: sun only (our sun or moon light alone, where it reaches: shadows,
// caves and covered places black) and no sun (everything but the sun or moon); without our own light, the picture.
// With bounce light, three more: the meters' light alone on our scenery (drawn by our scenery itself, so DLSS stays on),
// and the helper's two: the meters as dots in their own light, and the world as a meter's ray sees it; without bounce
// light, the picture. Last, with bounce light, the helper's true picture: a still reference traced with random rays from
// every pixel (the sun or moon, lamps and torches, the sky and three bounces) and added up while the camera holds still.
// Then frame generation's check (flat): only NVIDIA's made frames on screen, each the frame halfway between the
// helper's last two results, shown at the real rate in the result's place (the interface over it as usual).
enum LookView : uint32_t {
    ViewPicture = 0, ViewMotion, ViewError, ViewDepth, ViewKind, ViewSun, ViewSunOnly, ViewNoSun, ViewBounce, ViewBounceMeters,
    ViewBounceRays, ViewClosed, ViewTruth, ViewBetween, ViewCount
};
// The views the helper draws (in the picture's place, after the sun pass); the others are the motion pass's.
inline bool look_helper_view(uint32_t view) { return view >= ViewSun && view < ViewCount; }
// Our own light's rounded-rock modes: round, the game's own rounded sunlight cut where the true face turns away; flat,
// each face's own facing.
enum LookRock : uint32_t { RockRound = 0, RockFlat, RockModes };
// The camera shift: off; on, NVIDIA's Halton (2, 3) pattern within half a pixel; big, a test mode in whole pixels that
// alternates (+8, +4) and (-8, -4), so a world draw that does not move with the rest stands out. The big shift is a
// command only, for at most 600 frames ("jitter big N"), never a start-up setting.
enum LookJitter : uint32_t { JitterOff = 0, JitterOn, JitterBig };
// The helper: off; on, the world picture out to the 64-bit helper and its plain copy back each frame; mark, the same
// with a magenta square in the top-left corner of the copy, so the round trip can be seen.
enum LookHelper : uint32_t { HelperOff = 0, HelperOn, HelperMark };
// DLSS: off, DLAA (full size), or Quality, Balanced and Performance (Stage 6: the world drawn smaller and
// rebuilt at the window's size). The same numbers as the helper's modes (look_protocol.hpp).
enum LookDlss : uint32_t { DlssOff = 0, DlssDlaa, DlssQuality, DlssBalanced, DlssPerformance, DlssModes };
// The upscaler for those modes: chosen automatically, NVIDIA's DLSS or AMD's FSR.
enum LookUpscaler : uint32_t { UpscalerAuto = 0, UpscalerDlss, UpscalerFsr, Upscalers };
inline bool look_dlss_upscales(uint32_t mode) { return mode >= DlssQuality && mode < DlssModes; }
// A diagnostics check shows what it is for: while one is chosen, what it needs is held on (or off) in what the frame
// uses. The choices themselves are kept, so the check off, or another chosen, gives them back as they were. (Not the
// master switch: XIris Graphics off still shows the game's own picture, for comparing.)
inline void look_hold_for_check(LookOptions &e) {
    const uint32_t v = e.view < ViewCount ? e.view : uint32_t(ViewPicture);
    const bool part = e.traced_view != 0;                                    // one part of path tracing's light
    const bool gi = (v >= ViewBounce && v <= ViewTruth) || part;             // GI's views, where no sky is seen, the reference
    const bool own = (v >= ViewSunOnly && v <= ViewTruth) || part || e.ao_view || e.lamps_balls || e.material_check ||
                     !e.sun_tuning || !e.scenery_paint || !e.characters_ambient;   // (those three are checks while off)
    if (v >= ViewMotion && v <= ViewKind) e.motion = 1;
    if (own || v == ViewSun) e.sun = 1;
    if (own) e.sun_own = 1;
    if (gi) e.sun_bounce = 1;
    if (v == ViewClosed && !e.lamps_enclosed) e.bounce_ours = 1;   // (either says where no sky is seen)
    if (e.lamps_balls) e.lamps_own = 1;
    if (part) {   // path tracing and what it starts from (look_effective's gate)
        e.traced = e.bounce_ours = e.lamps_own = 1;
        if (!e.dlss) e.dlss = DlssDlaa;
    }
    if (e.ao_view) e.ao = 1, e.traced = 0;   // (AO is not drawn under path tracing)
}
// With ray or path tracing, our own sun and moon light (a choice under shadow maps alone, kept for them); the frame
// applies it to the choices, after shadow maps are settled for the card. What the lighting always has besides, with no
// setting of its own (the settings that once switched them are gone): characters in the sun's shadows and casting their
// own, lit at every pixel and by our lamps as the ground is; the game's sunlit layers only where the sun reaches them
// (drawn only under shadow maps: no GI there to light doorways and tunnels in their place); lamps in GI by their strength
// (0: none, no lamp work); AO on characters with AO; trees, plants and fences casting and shading themselves fully,
// sunlight into covered places through their openings; our lamps at their flames, added where the game has none (one a
// lamp) and on dark lantern copies; GI following a change at half speed; path tracing's sky by direction in the game's
// sky colours.
inline void look_always_on(LookOptions &o) {
    if (o.sun && !o.sun_maps) o.sun_own = 1;
}
// What the frame uses: the choices when the master switch is on, today's path when it is off.
inline LookOptions look_effective(const LookOptions &o) {
    LookOptions e = o;
    look_hold_for_check(e);
    // Path tracing chosen with the lighting on: what it starts from is on with it (the panel hides their switches
    // meanwhile), so nothing chosen elsewhere turns it off. The sun's switch (Lighting Off), shadow maps and the master
    // switch still do.
    if (e.traced && e.sun && !e.sun_maps) e.sun_own = e.sun_bounce = e.bounce_ours = e.lamps_own = 1;
    // Shadow maps: as on a card without ray tracing (the frame sets them on such a card: look_frame.inl). What needs rays
    // is off, also where a check would hold it on; the views of it fall back to the picture below.
    if (e.sun_maps) e.sun_bounce = e.lamps_own = e.ao = e.ao_view = e.traced = e.traced_view = 0;
    // The master off: the game's picture, the game's stepped sun and moon included (sun_smooth does not need `sun`).
    if (!o.look) e.world = e.resize = e.names_after = e.motion = e.jitter = e.mip_bias = e.aniso = e.helper = e.view = e.dlss = e.sun = e.sun_smooth = e.framegen = e.dlss5 = 0;
    if (!o.look) { e.glows = 1; e.glows_still = 0; e.lamp_halos = 1; e.sharpen = 0.f; e.cel = 0; e.mist = 0.f; e.gear_shine = 0; }   // the game's own glow cards, as it turns them
    if (!e.sun) {   // only with the sun: switching them meanwhile changes nothing on screen
        e.sun_cutouts = e.sun_own = 0;
        if (e.view == ViewSun) e.view = ViewPicture;   // the sun view shows what the sun pass did: nothing without it
    }
    // Our own light's views show its share: nothing without it; its rock mode nothing either. (The turned faces' rule is
    // kept: a frame whose own light cannot run falls back to today's sun, rule included; the helper skips the rule in a
    // frame our own light draws.)
    if (!e.sun_own) {
        e.sun_rock = RockRound;
        e.rock_soft = 0.f;
        e.sun_darkness = e.sun_characters_shade = 0.f;   // the tuning tab's sliders work on our own light
        e.game_light = e.scenery_paint = e.characters_ambient = 1;   // and its checks
        e.paint_shade = 1.f;   // (the dial takes the shade out from under our own light)
        e.sun_bounce = 0;   // bounce light stands on our own light
        e.sun_soft = 0;     // and so do soft edges (the exact point and face the filter needs)
        e.sun_horizon = 0;  // the horizon fade shapes our own light
        e.lamps_own = 0;    // lamps of our own are lit from our own light's surface
        e.ao = e.ao_view = 0;   // contact shading starts from our own light's exact surface
        e.sun_tilt = 0.f; e.night = 0.f;
        if (e.view == ViewSunOnly || e.view == ViewNoSun) e.view = ViewPicture;
    } else e.sun_strength = 1.f;   // with our own light, Shadow darkness sets the shade (strength would split it in two)
    if (e.sun_rock == RockFlat) e.rock_soft = 0.f;   // flat lights each face by its own facing: no cut to soften
    if (!e.lamps_own) e.lamps_balls = e.lamps_flames = 0;   // they shape and show our own lamp light
    if (!e.lamps_own) e.lamps_body = 0;
    if (!e.sun_bounce && ((e.view >= ViewBounce && e.view <= ViewBounceRays) || e.view == ViewTruth)) e.view = ViewPicture;   // nothing to show
    if (!e.sun || !e.sun_own || !e.sun_bounce) e.lamps_enclosed = e.bounce_ours = 0;   // (the meters tell where no sky is seen)
    // Path tracing starts from our own light's surfaces, the lamps' and the meters (the game's light made ours), with an
    // upscaling mode on (Ray Reconstruction takes DLSS's place; before FSR, our own grain remover and then FSR).
    if (!e.sun || !e.sun_own || !e.sun_bounce || !e.bounce_ours || !e.lamps_own || !e.dlss) e.traced = 0;
    if (!e.traced) e.traced_view = 0;
    if (!e.bounce_ours) e.min_light = 0.f;   // (the old path keeps its own least light, bounce_floor)
    if (e.bounce_ours) {   // the game's own light read, not drawn: the meters carry it (cave_light)
        e.game_light = 0;                          // no game fill or area light on the scenery
        e.bounce_floor = 0.f;                      // no share of the game's fill as the least light
        e.lamps_enclosed = 0;                      // no closed-in rule (the meters' fill does it smoothly)
        e.bounce_caves = 1;                        // and the meters in every zone, caves too
    }
    if (!e.lamps_enclosed && !e.bounce_ours && e.view == ViewClosed) e.view = ViewPicture;   // (either says where no sky is seen)
    if (!e.scenery_paint) e.paint_shade = 0.f;   // (the check: all of the painted shade out)
    if (!e.sun || !e.sun_tuning) e.sun_characters_shade = 0.f;
    if (!e.sun_tuning) e.sun_darkness = 0.f;
    if (e.dlss || e.sun || e.framegen || e.dlss5 || e.view == ViewBetween) {   // DLSS, the sun, frame generation and DLSS 5 run in the helper, on the motion picture (its camera)
        if (!e.helper) e.helper = HelperOn;
        e.motion = 1;
    }
    if (e.jitter == JitterBig) e.dlss = DlssOff;   // the big test shift checks the raw picture: DLSS pauses meanwhile
    if (e.dlss) {   // DLSS also takes Stage 3's shift and texture sharpness (while it runs), and the names drawn after it
        e.jitter = JitterOn;
        e.mip_bias = 1;
        e.names_after = 1;
    }
    if (!e.cel || e.view || e.traced_view) e.cel_outline = e.cel_shade = 0.f;   // (a diagnostics view shows its own picture)
    return e;
}
// The lamps' strength as the helper is told it: 0 there means "no lamps of ours" (the game's lamp light comes back on
// characters), so Lamp Intensity at 0 % goes as a hair above it: our lamps stay, dark.
inline float look_lamp_direct(float strength) { return strength > 0.f ? strength : 1e-4f; }
// The upscaling mode path tracing runs at (flat) where it will run: the Upscaling tab's, Quality with that off (an ini,
// or Off chosen on a card with shadow maps alone; on a card that can ray trace commands never leave it off with path
// tracing chosen, look_apply_command); else 0.
inline uint32_t look_traced_dlss(const LookOptions &o) {
    LookOptions t = o;
    look_hold_for_check(t);   // (a check that holds path tracing on: a mode too)
    if (!t.look || !t.traced) return 0;
    if (!t.dlss) t.dlss = DlssQuality;
    return look_effective(t).traced ? t.dlss : 0;
}
// What path tracing asked for still lacks (look_effective's gate), by the panel's names: "needs A, B", or empty.
inline std::string look_traced_needs(const LookOptions &o, bool headset) {
    std::string s;
    const auto need = [&s](bool lacking, const char *name) { if (lacking) s += (s.empty() ? "needs " : ", ") + std::string(name); };
    need(o.sun_maps, "ray tracing (Shadow Maps is on)");   // (the rest it turns on itself, its own upscaling mode too)
    need(!o.sun, "Sun & Moon Shadows");
    if (headset) need(!o.vr_dlss, "a VR upscaling mode (the VR tab)");
    return s;
}
// What the chosen check holds (look_hold_for_check), by the panel's names, for its Diagnostics tab: `on` the switches it
// turns on (what they in turn wake is your own choice), `off` what the frame loses against the same choices with no check
// (path tracing also stops under every view but GI Only: the helper's other views stand in its picture's place). Both
// empty with no check, or XIris Graphics off.
inline void look_check_holds(const LookOptions &o, std::string &on, std::string &off) {
    on.clear(), off.clear();
    if (!o.look) return;
    LookOptions plain = o, held = o;
    plain.view = ViewPicture, plain.traced_view = plain.ao_view = plain.lamps_balls = plain.material_check = 0;
    plain.sun_tuning = plain.scenery_paint = plain.characters_ambient = 1;
    look_hold_for_check(held);
    const LookOptions a = look_effective(plain), b = look_effective(o);
    const auto add = [](std::string &s, bool changed, const char *name) { if (changed) s += (s.empty() ? "" : ", ") + std::string(name); };
    static const struct { uint32_t LookOptions::*field; const char *name; } parts[] = {
        {&LookOptions::motion, "Motion Vectors"}, {&LookOptions::sun, "Sun & Moon Shadows"},
        {&LookOptions::sun_own, "Enhanced Sun & Moon Lighting"}, {&LookOptions::sun_bounce, "Global Illumination (GI)"},
        {&LookOptions::bounce_ours, "Ambient Light Through GI"}, {&LookOptions::lamps_own, "Ray-Traced Lamps"},
        {&LookOptions::ao, "Ambient Occlusion (AO)"}, {&LookOptions::dlss, "Upscaling (DLAA / Native AA)"},
        {&LookOptions::traced, "Path Tracing"}};
    for (const auto &p : parts) {
        add(on, !(o.*p.field) && held.*p.field, p.name);
        add(off, a.*p.field && !(b.*p.field), p.name);
    }
    add(off, a.traced && b.traced && b.view != ViewPicture && b.view != ViewBounce, "Path Tracing");
}

// The tuning tab's balance, on the light constants: `darkness` above 0 moves that
// share of the ambient light into the zone's sun or moon, below 0 that share of the sun or moon into the ambient light, so
// a surface facing the light straight on keeps its brightness while the shade gets darker or lighter. It never moves more
// than the dimmer of the two (a dim or black light around dawn and dusk moves little or nothing). `ambient_weight` and
// `sun_weight`: what each light is multiplied by where it is lit (a character's material colours; 1 for scenery); a sun
// weight of 0 (a weight the CPU cannot know) scales the ambient alone. Red, green and blue only.
inline void look_move_light(float *ambient, float *sun, float darkness, const float *ambient_weight = nullptr,
                            const float *sun_weight = nullptr) {
    for (int i = 0; i < 3; ++i) {
        const float wa = ambient_weight ? ambient_weight[i] : 1.f, ws = sun_weight ? sun_weight[i] : 1.f;
        if (!(wa > 0) || !(ws > 0)) {
            if (darkness > 0) ambient[i] *= 1.f - darkness;
            continue;
        }
        const float a = ambient[i] * wa, s = sun[i] * ws, m = (darkness < 0 ? -darkness : darkness) * (a < s ? a : s);
        if (darkness > 0) { ambient[i] -= m / wa; sun[i] += m / ws; }
        else if (darkness < 0) { ambient[i] += m / wa; sun[i] -= m / ws; }
    }
}

// Pure helpers (also used by tests/look-settings-test.cpp).
// the world picture's size for a mode that upscales: the window's times NVIDIA's ratio per axis (2/3, 0.58,
// 1/2), rounded, at least 64. (5 120 x 2 160: Quality 3 413 x 1 440, Balanced 2 970 x 1 253, Performance 2 560 x 1 080.)
void look_dlss_render_size(uint32_t mode, uint32_t window_w, uint32_t window_h, uint32_t &w, uint32_t &h);
bool look_parse_fps(const char *text, uint32_t lowest, uint32_t &fps);   // "off", "screen" (the limit: lowest 20) or lowest..1000
bool look_parse_world(const char *text, uint32_t &world);     // "game", "screen" or a percentage 25..200
// The start values: the settings the look was tuned to, the world at the screen's size and the lamp balls (a check) off, so a player with no settings
// file and no add-on gets that look. LookOptions{} stays each switch's own value with the look off (the
// picture before it), which the tests start from.
LookOptions look_start();
// Quality presets 1 to 4 (Low, Medium, High, Ultra; `preset low` and so on): what costs the graphics card most, nothing of
// DLSS, path tracing's switch or the look's dials; and 5, Off (`preset off`, the start): the game's own lighting.
// DLSS 5's limits as the helper takes them: the most a spot's brightness may be multiplied (or divided) by, from the
// setting's 0 (not at all: 1) to 1 (no limit).
inline float look_dlss5_limit(float setting) { return setting >= 1.f ? 1e6f : 1.f + 3.f * setting * setting; }
// DLSS 5's presets. Three with our own mixing on: 1 faithful (our own light and colours kept: tone 0, our broad light
// kept whole), 2 balanced (NVIDIA's own starts, half of our broad light kept), 3 strong (tone and detail 0.7, its own
// light). Two with it off, its picture as NVIDIA made it: 4 NVIDIA's own (tone and detail where NVIDIA's own renderer
// starts them), 5 full (both at 1, where the community's tools start them: the start). look_dlss5_preset sets one
// (false: no such preset); look_dlss5_preset_of: the one the options match, 0 when none (custom).
constexpr unsigned LookDlss5Presets = 5, LookDlss5PresetsMixed = 3;
bool look_dlss5_preset(LookOptions &o, unsigned preset);
unsigned look_dlss5_preset_of(const LookOptions &o);
// look_preset_of: the preset the options match, also while the sun is off (what it comes back with), 0 when none (custom).
constexpr unsigned LookPresets = 4, LookPresetOff = 5;
// A's fork: the colours a light of your own can take (LookOptions::personal_colour), red, green and blue, the brightest 1:
// lantern, candle, soft white, moonlight, crystal, rose. Tunables for A to try.
// A's fork: your server id and entity index and your target's (0: none), as the Windower add-on last said ("who" lines
// through the command file); false until it has said.
// A's fork: the moon as the Windower add-on last said ("sky <moon percent> <weekday 0-7>"); false until it has.
bool look_sky(float &moon_percent, uint32_t &weekday);
// A's fork: someone casting, as the Windower add-on says ("cast <id> <index> <type 0-7> <whose 0-4> <seconds>",
// "castend <id>"). `type`: white, black, summoning, ninjutsu, song, blue, geomancy, trust; `whose`: you, party, other
// player, monster yours, other monster. `until`: GetTickCount64() when it ends at the latest.
struct LookCast { uint32_t id = 0, index = 0, type = 0, whose = 0; unsigned long long until = 0; };
std::vector<LookCast> look_casts();
// A's fork: the Windower add-on said this entity (your pet) was released or is gone, in the last 10 seconds ("gone <id>").
bool look_gone(uint32_t id);
bool look_who(uint32_t &self, uint32_t &self_index, uint32_t &target, uint32_t &target_index);
// A's fork: your facing and your target's, in radians as Windower has them (mob.facing), from the same "who" line: false
// until a line has carried them (an add-on from before sends none).
bool look_facing(float &self, float &target);
constexpr unsigned PersonalColours = 6;
constexpr float kPersonalColours[PersonalColours][3] = {
    {1.00f, 0.72f, 0.42f}, {1.00f, 0.55f, 0.25f}, {1.00f, 0.95f, 0.86f}, {0.62f, 0.75f, 1.00f}, {0.45f, 0.90f, 1.00f}, {1.00f, 0.55f, 0.75f},
};
bool look_preset(LookOptions &o, unsigned preset);
unsigned look_preset_of(const LookOptions &o);
const char *look_preset_keys();   // the values' keys a preset sets, comma-separated
// xiris.ini's look keys (native.look, native.rt_sun,...: docs/HOW-IT-WORKS.md) over `o`, each read only when it is in the
// file: `get(key)` gives its text ("" when absent); a text not understood keeps the value and is told to `complain`.
void look_read_ini(LookOptions &o, const std::function<std::string(const char *key)> &get,
                   const std::function<void(const std::string &line)> &complain);
// False leaves `o` unchanged. `rays`: this card can ray trace (false: shadow maps alone, so path tracing cannot run there
// and its upscaling rule waits).
bool look_apply_command(LookOptions &o, const char *line, bool rays = true);
std::string look_describe(const LookOptions &o);
// The camera shift for frame `counter` (it counts frames with the shift on; never time), in real pixels of the world
// picture, x right and y down. `phases`: the length of the Halton cycle, look_jitter_phases.
void look_jitter_offset(uint32_t mode, uint64_t counter, uint32_t phases, float &x, float &y);
float look_halton(uint32_t index, uint32_t base);
// 8 x (window / world picture) phases by area, and at least `least`: NVIDIA's rule with 32, AMD's (FSR) with 8.
uint32_t look_jitter_phases(uint64_t window_pixels, uint64_t world_pixels, uint32_t least = 32);
// NVIDIA's mip bias, log2(world / window) - 1 per axis, from the same area measure as the phase count, so a world
// picture of another shape than the window (the game's own 4096 x 4096) is not over-sharpened: DLAA -1, 50 % -2.
float look_mip_bias(uint64_t world_pixels, uint64_t window_pixels);

void look_settings_init(const LookOptions &defaults, const std::wstring &command_path);
bool look_settings_poll(LookOptions &cached);       // render thread, once per frame: true when the choices changed
// What took effect, as key=value lines for the add-on's options window (render thread, when it changes).
void look_settings_state(const std::string &values);
std::string look_values(const LookOptions &o);       // the choices as key=value lines (also used by the tests)
// "panel ..." commands go to the settings panel (panel.cpp), which sets this at start; without it they are refused.
void look_settings_panel(int (*handler)(const char *words));
}

extern "C" __declspec(dllexport) int __cdecl xi12_look_command(const char *line);
// The choices and what took effect, as "key=value" lines (format 1), for the add-on's options window. Returns the full
// length; `out` gets as much as fits.
extern "C" __declspec(dllexport) unsigned __cdecl xi12_look_values(char *out, unsigned size);
