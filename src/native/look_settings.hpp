#pragma once
// The look's choices, switched live from an Ashita add-on (or look-command.txt beside the renderer in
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
    // DLSS in the helper (LookDlss: 0 off, 1 DLAA); `dlss_last` is what "dlss toggle" switches on;
    // `dlss_flip` (a test aid) negates the shift handed to DLSS (bit 0 x, bit 1 y).
    uint32_t dlss = 0, dlss_last = 1, dlss_flip = 0;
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
    // the sun's and moon's shadows, ray-traced in the helper on our scenery before DLSS
    uint32_t sun = 0;
    float sun_strength = 1.f;   // how much of the sun's share a shadow takes off: 1 all of it, 0.5 half (a lighter shadow)
    // trees, bushes, grass, fences and grilles cast too, while the sun is
    // on; off is exactly L1's picture.
    uint32_t sun_cutouts = 1;
    // characters (players, NPCs, monsters) take the
    // shadows too, while the sun is on: their draws write their own sun share; off is exactly L3's picture.
    uint32_t sun_characters = 1;
    // faces turned from the sun that still carry the
    // game's sun share take other objects' shadows, while the sun is on: a ray toward the light from just off the face
    // passes over blockers nearer than `sun_turned_gate` units (the face's own rock around its edge, where the game's
    // smooth shading stays, where that rock is thinner than the gate) and takes the share off at full weight on one at
    // the gate or beyond; faces turned to the light by under 0.1 fade in only over their facing's own uncertainty (full
    // weight near the camera). Off is exactly L5's picture.
    uint32_t sun_turned = 1;
    float sun_turned_gate = 2.f;   // 0.25 to 20 units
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
    // With our own light and trees casting: how strongly a plant (a tree, a bush, grass, a fence: every cut-out) shades
    // its OWN cards, 1 as a real shadow (the start, and the picture as it was) to 0 not at all. It still casts on
    // everything else and takes every other thing's shadow. Thin sprays shading each other under a low light make a
    // hard black-and-lit pattern that shimmers as the camera moves.
    float plant_self = 1.f;
    // With our own light: the game's sun-lit copies of stone, laid over
    // covered floors and walls after our scenery, take our light's ray too; off, they keep the game's sunlight as before
    // (the rest of our own light unchanged).
    uint32_t sun_layers = 1;
    // With our own light, those layers drawn at all (look_always_on: under shadow maps only). Off: not drawn, so our own light alone
    // lights the stone under them. Drawn, they skip the Painted Shade dial: seams, bright patches and pale decals.
    uint32_t sun_layers_drawn = 0;
    // With our own light, on everything: scenery and characters the game
    // lights with another light than the zone's (a covered area's fixed light) keep that light and add our sun or moon
    // wherever the ray reaches them; off, they stay as the game lit them. Only where the zone's light is the sun or moon.
    uint32_t sun_all = 1;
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
    // The shadow crawl's try-outs, with our own light.
    // `sun_path` squeezes the light's path toward overhead (1: the game's; 0.5: half the swing at half the speed);
    // `sun_lowest` keeps the light we shade and trace with at least that many degrees above the horizon (0: the game's);
    // `sun_hold`: that light waits while the camera is still and catches up as it turns or travels.
    float sun_path = 1.f, sun_lowest = 0.f;
    uint32_t sun_hold = 0;
    // With our own light: the sun's and moon's path turned this many degrees toward the south (the world's -z) about the
    // east-west axis, as a sun's path is away from the equator. The game runs them exactly east, overhead, west, so walls
    // facing north or south stand edge-on to the light all day; tilted, south walls are lit and north ones in shade, and
    // shadows lean. -45 to 45; 0: the game's path.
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
    // kept (0: one bounce; 1: all); `bounce_colour` 0 grey to 1 the full colour of what the light bounced off;
    // `bounce_floor` the least light anywhere, as a share of the game's flat ambient, so dark places stay readable (0 to
    // 1; never added on top: a place the meters light better keeps their light alone); `bounce_speed` how far a meter
    // moves toward its new light each time it is re-lit (0.05 slow to 1 at once).
    uint32_t sun_bounce = 0;
    float bounce_strength = 1.f, bounce_sky = 1.f, bounce_back = 1.f, bounce_colour = 1.f, bounce_floor = 0.4f, bounce_speed = 0.5f;
    // Lamps and torches in the light meters: with bounce light, the game's
    // lamps near the eye light the spots the meters see, so their light bounces too; `bounce_lamp_strength` scales it
    // (0 to 3). Off is bounce light from the sun, the moon and the sky alone.
    uint32_t bounce_lamps = 1;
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
    // light made ours: no place, scenery or character, gets less of the light from all around than this many times (0 to 3)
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
    // `lamps_marked`: characters, trees and fences take our own lamp light too (on with it; off: they keep the game's).
    uint32_t lamps_own = 0;
    float lamp_strength = 1.f, lamp_reach = 1.f;
    uint32_t lamps_marked = 1;
    // `lamp_size`: a lamp's width in units (0 to 1; 0: a point, hard shadow edges): the edge of a lamp's shadow softens
    // with the distance of what casts it, by soft edges' filter.
    float lamp_size = 0.3f;
    // With lamps as our own lights. `lamps_place`: a light of the
    // game's that belongs to a lamp you can see (a lamp's flame or glow within 2.5 units) is lit from the flame's place,
    // not from the point the game hung it at (often 1 to 2 units under the lamp). `lamps_add`: a lamp's flame with no
    // light of the game's near gets the light of its nearest lit twin. `lamps_balls`: a check: every lamp the picture is
    // lit by is shown as a ball of its colour. `lamps_all`: every lamp whose light comes within 300 units of the
    // character is lit (up to 512), in the picture and the light meters alike; off, the 32 nearest (as before).
    uint32_t lamps_place = 0, lamps_add = 0, lamps_balls = 0, lamps_all = 0;
    // With `lamps_add`: a lamp whose game light hangs within 4 units of its flame (farther than lamps_place's 2.5) has a
    // light already and gets no second one of ours (castles' torches in twos with their light between them).
    uint32_t lamps_single = 0;
    // With lamps as our own lights: a lantern, torch or lamp post the game leaves dark, where 3 or more other copies of its
    // model in the zone hold a lit lamp at one place of the model (model_lamps), is lit there with its nearest lit copy's
    // light (Upper Jeuno's wall lanterns: 5 of 16 dark in the game), and with lamps_body its glass glows as theirs does.
    // The lit copy's flame pictures are drawn again in it while the game draws them (flame_copy_draws).
    uint32_t lamps_models = 0;
    // Flame-first lamps, a trial beside the rules above (with lamps as our own lights): every flame and lamp of the whole
    // game's list (flame_table.hpp) gives a light from its own picture once the game has drawn it in this zone: at the
    // flame's place, its colour and its share of full strength as the game draws it, its reach and power by its drawn
    // size (lamp_of_size). A light the game hangs within 4 units of it gives way to it. One not drawn yet stays as above.
    uint32_t lamps_flames = 0;
    // With lamps as our own lights: a lantern's glass (its own surface, SceneRegistry::lamp_glass) takes its lamp's light
    // evenly whichever way it faces, as lit by the flame inside it (the game lit it from outside, its light hung below).
    // The hood or housing beside it keeps ordinary light.
    uint32_t lamps_body = 0;
    // How many times farther away the zone's lamps stay in sight (a lamp's flame, glow and crystal: the effects the zone's
    // data file places, and the scenery piece they hang in), 1 to 5; 1: the game's (25 to 55 units for most lamps).
    float lamps_far = 3.f;
    // Which glowing things are lamps (with lamps_place and lamps_add): a kind of placed picture painted as a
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
    // Path tracing's sky by direction (traced_sky) from the game's own sky dome: its colours by height, as the game
    // blends them for the hour and the weather. Off: the simple model (the haze's hue toward the horizon).
    uint32_t traced_dome = 1;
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
    // Eyes that adapt to brightness, in the helper's last step: stepping from
    // a dark place into bright light dazzles for a moment and settles, stepping into the dark is dim at first and
    // recovers; a steady scene is left exactly as it is (night stays night). Independent of the sun; it needs the
    // helper (look_effective turns it on). `eyes_strength` 0 to 1 (how strong the passing effect is; into the dark half
    // of it), `eyes_speed` 0.5 to 10 seconds (how long the eye takes toward the light; toward the dark, twice that).
    uint32_t eyes = 0;
    float eyes_strength = 0.5f, eyes_speed = 2.f;
    // Contact shading (ambient occlusion), with our own sun light:
    // corners, creases and the ground at a character's feet lose `ao_strength` (0 to 1) of their light other than the
    // sun's and the lamps', by how closed-in they are within `ao_radius` units (0.25 to 4). `ao_view`: the shading
    // alone on white (a check, not remembered). `ao_bodies`: characters take it too, from their own point (while lamps
    // and torches light characters: the normal they write for them is the one it needs).
    uint32_t ao = 0;
    float ao_strength = 0.6f, ao_radius = 1.5f;
    uint32_t ao_view = 0, ao_bodies = 0;
    // Characters lit by the sun and moon per pixel, with the sun on (a character's directional lights in its pixel shader;
    // lamps, ambient and bounce light stay per vertex): smooth light across a low-polygon body. Off: per vertex, the game's.
    uint32_t bodies_pixel = 0;
    // Path tracing, with our own light, bounce light and lamps as our own lights (the flat screen only): every pixel of our
    // scenery, characters, trees and fences sends random rays each frame (the sun or moon, lamps and torches, one bounce
    // that ends in the light meters, the open sky), and NVIDIA's Ray Reconstruction removes the grain in DLSS's place. Off:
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
    // ... which surfaces take it: on, by the surface itself (a floor whole, a wall a quarter, green ground none, a dark
    // surface more than a pale one: no labels, only what each pixel already tells of itself); off, every surface alike.
    uint32_t traced_surfaces = 1;
    // ... and what a mirror shows of the things in the picture: on, as the game drew them (a character with its textures
    // and gear, a lantern's flare, a spell's light, wherever the mirrored spot is also in view); off, a character as a
    // figure in one colour and no effects, as before.
    uint32_t traced_screen = 1;
    // Water that mirrors, with path tracing: the sky, the shore and the buildings, more the flatter you look across it.
    // The water itself stays the game's. Only where a zone's scenery holds the game's own water planes (models named
    // "water...": Bastok Markets); where the water is the game's effect alone (Windurst Waters) there is no mirror yet.
    // 0 none (the start), to 1.
    float traced_water = 0.f;
    // Material maps (material_maps.hpp, Vana Client-compatible material pack read from `native.material_pack`): with our own light,
    // our scenery's textures take the pack's relief in the sun and moon, and its bent normal goes to path tracing's lamps,
    // bounces, mirrors and grain remover; with surface shine, each texel's roughness makes its mirror sharper or blurrier,
    // stronger or weaker. Their tilt: 0 none (the start), 1 as the pack made it, to 3.
    float material_maps = 0.f;
    // ... and their check (not remembered by the add-on): green over our scenery where its texture has maps, red where the
    // pack has none for it; the textures are looked up with the dial at 0 too.
    uint32_t material_check = 0;
    // ... the sky by direction, for the traced rays (0: one colour, as the light meters see it; to 1): toward the horizon
    // the hue of the game's haze (its fog colour), overhead what keeps a level floor's light as it was.
    float traced_sky = 1.f;
    // ... `traced_dlss`: DLSS's mode while path tracing is on (LookDlss; 0, an older choice: the same as `dlss`, or Quality
    // with it off). Ray Reconstruction costs far more at full size than DLSS does (7.7 ms against 1.1 ms at 5 120 x 2 160,
    // 3.8 ms at Quality), so path tracing has a mode of its own, as the headset does: it never waits for the Upscaling tab.
    uint32_t traced_dlss = 0;
    // Light from the game's effects, with lamps as our own lights (effect_lights.inl): a spell, a job ability, a weapon
    // skill, a monster's or a pet's move lights what is around it, with shadows, in the frame it shows. `spell_light` its
    // strength (0: none; to 3); `spell_reach` how far it carries, in units (3 to 15). (Values kept from an earlier RTX
    // Remix setup: strength 1, reach 7.)
    float spell_light = 1.f, spell_reach = 7.f;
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
    // that stands still in the world is turned toward the character instead, at the lean it has from the usual camera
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
    uint32_t view = 0;          // what the window shows: 0 the picture, else a check view (LookView)
    uint32_t stats_frames = 0, stats_serial = 0;   // "stats N": the motion error per kind over the next N frames, logged
    uint32_t helper_serial = 0; // +1 on every "helper on|mark" (a new try after a failure, even with no change of value)
    uint32_t revision = 0;
    // What is on screen (a check view included); a statistics request or a new try of the helper is not a change.
    bool operator==(const LookOptions &o) const;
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
    // (vr_dlss: the headset's DLSS, a picture change only in VR, where the frame's DLSS carries it: look_frame.inl.)
    return look_same_picture(*this, o) && vr_dlss == o.vr_dlss && vr_edge == o.vr_edge && vr_spacewarp == o.vr_spacewarp && view == o.view && jitter_frames == o.jitter_frames
        && dlss_last == o.dlss_last && dlss_flip == o.dlss_flip && sun == o.sun && sun_strength == o.sun_strength
        && sun_cutouts == o.sun_cutouts && sun_characters == o.sun_characters && sun_smooth == o.sun_smooth
        && sun_stage == o.sun_stage && sun_hour == o.sun_hour && sun_run == o.sun_run && sun_day_minutes == o.sun_day_minutes && eyes == o.eyes && eyes_strength == o.eyes_strength && eyes_speed == o.eyes_speed
        && ao == o.ao && ao_strength == o.ao_strength && ao_radius == o.ao_radius && ao_view == o.ao_view && ao_bodies == o.ao_bodies
        && shafts == o.shafts && shaft_strength == o.shaft_strength && glows == o.glows && glows_still == o.glows_still && lamp_halos == o.lamp_halos
        && sun_turned == o.sun_turned && sun_turned_gate == o.sun_turned_gate && sun_own == o.sun_own && sun_rock == o.sun_rock && rock_soft == o.rock_soft && plant_self == o.plant_self && lamps_place == o.lamps_place && lamps_add == o.lamps_add && lamps_balls == o.lamps_balls && lamps_all == o.lamps_all && lamps_single == o.lamps_single && lamps_models == o.lamps_models && lamps_flames == o.lamps_flames && lamps_plants == o.lamps_plants && lamps_crystals == o.lamps_crystals && lamps_windows == o.lamps_windows && lamps_body == o.lamps_body && lamps_far == o.lamps_far && lamps_enclosed == o.lamps_enclosed
        && sun_layers == o.sun_layers && sun_layers_drawn == o.sun_layers_drawn && sun_all == o.sun_all && sun_soft == o.sun_soft && sun_size == o.sun_size && sun_maps == o.sun_maps && sun_horizon == o.sun_horizon && sun_horizon_height == o.sun_horizon_height && sun_path == o.sun_path && sun_lowest == o.sun_lowest && sun_hold == o.sun_hold && sun_bounce == o.sun_bounce && bounce_strength == o.bounce_strength
        && bounce_sky == o.bounce_sky && bounce_back == o.bounce_back && bounce_colour == o.bounce_colour
        && bounce_floor == o.bounce_floor && bounce_speed == o.bounce_speed && bounce_lamps == o.bounce_lamps && bounce_lamp_strength == o.bounce_lamp_strength && bounce_caves == o.bounce_caves && bounce_ours == o.bounce_ours && cave_light == o.cave_light && min_light == o.min_light && glow_light == o.glow_light && lamps_own == o.lamps_own && lamp_strength == o.lamp_strength && lamp_reach == o.lamp_reach && lamps_marked == o.lamps_marked && lamp_size == o.lamp_size && sun_darkness == o.sun_darkness && sun_characters_shade == o.sun_characters_shade && sun_tuning == o.sun_tuning
        && game_light == o.game_light && scenery_paint == o.scenery_paint && characters_ambient == o.characters_ambient
        && paint_shade == o.paint_shade && air_fog == o.air_fog && gear_shine == o.gear_shine && traced_dome == o.traced_dome && traced_regen == o.traced_regen && streaks == o.streaks && halos == o.halos
        && vsync == o.vsync && fps_limit == o.fps_limit && fps_background == o.fps_background && cutscene_speed == o.cutscene_speed && framegen == o.framegen && framegen_by == o.framegen_by && game_shadows == o.game_shadows && detail == o.detail && aniso == o.aniso && sun_tilt == o.sun_tilt && sharpen == o.sharpen && cel == o.cel && cel_outline == o.cel_outline && cel_width == o.cel_width && cel_detail == o.cel_detail && cel_fade == o.cel_fade && cel_shade == o.cel_shade && cel_tones == o.cel_tones && night == o.night && bodies_pixel == o.bodies_pixel && dlss_effects == o.dlss_effects && mist == o.mist
        && traced == o.traced && traced_bounces == o.traced_bounces && traced_characters == o.traced_characters && traced_view == o.traced_view
        && traced_lamps == o.traced_lamps && traced_preset == o.traced_preset && spell_light == o.spell_light && spell_reach == o.spell_reach
        && personal == o.personal && personal_colour == o.personal_colour && personal_when == o.personal_when
        && personal_strength == o.personal_strength && personal_reach == o.personal_reach && personal_height == o.personal_height
        && target == o.target && target_colour == o.target_colour && target_glide == o.target_glide && target_strength == o.target_strength
        && target_reach == o.target_reach && target_height == o.target_height && spell_fade == o.spell_fade
        && personal_flicker == o.personal_flicker && named == o.named && target_glide_speed == o.target_glide_speed
        && seasons == o.seasons && season_tilt == o.season_tilt && moon_phase == o.moon_phase && cast_light == o.cast_light && small_soft == o.small_soft
        && personal_toward == o.personal_toward && target_toward == o.target_toward && cast_toward == o.cast_toward
        && cast_reach == o.cast_reach && cast_self == o.cast_self && cast_party == o.cast_party && cast_others == o.cast_others
        && cast_mobs_ours == o.cast_mobs_ours && cast_mobs_others == o.cast_mobs_others
        && traced_shine == o.traced_shine && traced_rough == o.traced_rough && traced_dlss == o.traced_dlss && traced_surfaces == o.traced_surfaces && traced_screen == o.traced_screen && traced_water == o.traced_water
        && material_maps == o.material_maps && material_check == o.material_check
        && traced_sky == o.traced_sky;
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
// What the lighting always has, the panel showing no switch for it (the frame applies it to the choices, after shadow
// maps are settled for the card): characters in the sun's shadows and casting their own, lit at every pixel and by our
// lamps as the ground is; the game's sunlit layers only where the sun reaches them; with ray or path tracing, our own sun
// and moon light (a choice under shadow maps alone, kept for them); lamps in GI by their strength (0: none, no lamp
// work); AO on characters with AO; trees, plants and fences casting and shading themselves fully, sunlight into
// covered places through their openings; our lamps at their flames, added where the game has none (one a lamp) and
// on dark lantern copies; GI following a change at half speed; path tracing's sky by direction in the game's sky
// colours. The game's painted daylight layers are drawn only under shadow maps (no GI there to light doorways and
// tunnels in their place). The typed commands still change the choices; these win.
inline void look_always_on(LookOptions &o) {
    o.sun_characters = o.bodies_pixel = o.lamps_marked = o.sun_layers = 1;
    o.sun_cutouts = o.sun_all = 1, o.plant_self = 1.f;
    o.lamps_place = o.lamps_add = o.lamps_single = o.lamps_models = 1;
    o.bounce_speed = 0.5f;
    o.traced_sky = 1.f, o.traced_dome = 1;
    o.sun_layers_drawn = o.sun_maps;
    if (o.sun && !o.sun_maps) o.sun_own = 1;
    o.bounce_lamps = o.bounce_lamp_strength > 0.f;
    o.ao_bodies = o.ao;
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
    if (!o.look) e.world = e.resize = e.names_after = e.motion = e.jitter = e.mip_bias = e.aniso = e.helper = e.view = e.dlss = e.sun = e.sun_smooth = e.eyes = e.framegen = 0;
    if (!o.look) { e.glows = 1; e.glows_still = 0; e.lamp_halos = 1; e.sharpen = 0.f; e.cel = 0; e.mist = 0.f; e.gear_shine = 0; }   // the game's own glow cards, as it turns them
    if (!e.sun) {   // only with the sun: switching them meanwhile changes nothing on screen
        e.sun_cutouts = e.sun_characters = e.sun_turned = e.sun_own = e.bodies_pixel = 0;
        if (e.view == ViewSun) e.view = ViewPicture;   // the sun view shows what the sun pass did: nothing without it
    }
    // Our own light's views show its share: nothing without it; its rock mode nothing either. (The turned faces' rule is
    // kept: a frame whose own light cannot run falls back to today's sun, rule included; the helper skips the rule in a
    // frame our own light draws.)
    if (!e.sun_own) {
        e.sun_rock = RockRound;
        e.rock_soft = 0.f;
        e.plant_self = 1.f;   // the plant is found from our own light's exact point
        e.sun_layers = 0;   // the game's sun-lit layers take our own light's ray: nothing without it
        e.sun_all = 0;      // nor is there a light of ours to add
        e.sun_darkness = e.sun_characters_shade = 0.f;   // the tuning tab's sliders work on our own light
        e.game_light = e.scenery_paint = e.characters_ambient = 1;   // and its checks
        e.paint_shade = 1.f;   // (the dial takes the shade out from under our own light)
        e.sun_bounce = 0;   // bounce light stands on our own light
        e.sun_soft = 0;     // and so do soft edges (the exact point and face the filter needs)
        e.sun_horizon = 0;  // the horizon fade and the crawl's try-outs shape our own light
        e.lamps_own = 0;    // lamps of our own are lit from our own light's surface
        e.ao = e.ao_view = e.ao_bodies = 0;   // contact shading starts from our own light's exact surface
        e.sun_path = 1.f; e.sun_lowest = 0.f; e.sun_hold = 0; e.sun_tilt = 0.f; e.night = 0.f;
        if (e.view == ViewSunOnly || e.view == ViewNoSun) e.view = ViewPicture;
    } else e.sun_strength = 1.f;   // with our own light, Shadow darkness sets the shade (strength would split it in two)
    if (e.sun_rock == RockFlat) e.rock_soft = 0.f;   // flat lights each face by its own facing: no cut to soften
    if (!e.lamps_own) e.lamps_place = e.lamps_add = e.lamps_balls = e.lamps_models = e.lamps_flames = 0;   // they shape and show our own lamp light
    if (!e.lamps_add) e.lamps_single = 0;   // (it narrows which lamps get one)
    if (!e.lamps_place && !e.lamps_add) e.lamps_models = 0;   // (it starts from their lamps and lights)
    if (!e.lamps_own) e.lamps_body = 0;
    if (!e.sun_cutouts) e.plant_self = 1.f;          // no plant casts: nothing of its own to pass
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
    if (!e.sun_characters || !e.sun_tuning) e.sun_characters_shade = 0.f;
    if (!e.sun_tuning) e.sun_darkness = 0.f;
    if (e.dlss || e.sun || e.framegen || e.view == ViewBetween) {   // DLSS, the sun and frame generation run in the helper, on the motion picture (its camera)
        if (!e.helper) e.helper = HelperOn;
        e.motion = 1;
    }
    if (e.eyes && !e.helper) e.helper = HelperOn;   // the eyes' step is the helper's last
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
// Path tracing's own DLSS mode (flat) where path tracing will run with it, also with the Upscaling tab off; else 0.
inline uint32_t look_traced_dlss(const LookOptions &o) {
    LookOptions t = o;
    look_hold_for_check(t);   // (a check that holds path tracing on: its own mode too)
    if (!t.look || !t.traced) return 0;
    const uint32_t mode = t.traced_dlss && t.traced_dlss < DlssModes ? t.traced_dlss : t.dlss ? t.dlss : uint32_t(DlssQuality);
    t.dlss = mode;
    return look_effective(t).traced ? mode : 0;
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
bool look_apply_command(LookOptions &o, const char *line);     // false leaves `o` unchanged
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
void look_settings_report(const std::string &what); // what the renderer made of them (sizes, anything unavailable)
// What took effect, as key=value lines for the add-on's options window (render thread, when it changes).
void look_settings_state(const std::string &values);
std::string look_values(const LookOptions &o);       // the choices as key=value lines (also used by the tests)
// "panel ..." commands go to the settings panel (panel.cpp), which sets this at start; without it they are refused.
void look_settings_panel(int (*handler)(const char *words));
}

extern "C" __declspec(dllexport) int __cdecl xi12_look_command(const char *line);
extern "C" __declspec(dllexport) unsigned __cdecl xi12_look_status(char *out, unsigned size);
// The choices and what took effect, as "key=value" lines (format 1), for the add-on's options window. Returns the full
// length; `out` gets as much as fits.
extern "C" __declspec(dllexport) unsigned __cdecl xi12_look_values(char *out, unsigned size);
