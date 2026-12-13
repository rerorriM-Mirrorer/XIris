#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace xi12::native {

struct ClientText {
    uintptr_t start;
    size_t size;
    uintptr_t data_start, rdata_start;
    size_t data_size, rdata_size;

    static ClientText loaded(uintptr_t base);
    uintptr_t find(const char *pattern) const;
    bool matches(uintptr_t address, const char *pattern) const;
    bool contains(uintptr_t address, size_t length = 1) const;
    uintptr_t branch(uintptr_t site, uint8_t opcode = 0xe8) const;
    uintptr_t data_operand(uintptr_t address, size_t length = sizeof(uint32_t)) const;
};

// The game's tick function a call leads to (`mov ecx,[app]; fld [ecx+28h]`, at least one 60th): `at` itself, or the function
// before it when `at` is XIris's timing's jump in the padding after one (game_time.cpp sends the game's calls there and
// leaves the function as the game has it); 0 for anything else. Every search that checks a call into the tick goes through
// this: XIris's timing moves the calls at the device's start, before most of them run.
uintptr_t tick_function(ClientText text, uintptr_t at);
// The game's calls into its two tick functions (`call rel32`; the game keeps no other way in: no jump, no stored address, in
// the two builds checked).
std::vector<uintptr_t> tick_calls(ClientText text, const uintptr_t (&ticks)[2]);

// Native processor vtable cohort used by eye halo/flare projection. Validates
// the actual selected methods, including their ABI and shared bounds helper.
struct EyeProcessor { uintptr_t point = 0, flare = 0, bounds = 0; bool sse = false; };
bool discover_eye_processor(ClientText text, uintptr_t vtable, EyeProcessor &out);

// Returns the unresolved contract on failure. Discovery never writes game code.
const char *discover_legacy_shadow_branch(ClientText text, uintptr_t &branch);

// A lit lantern's flame copied into its dark copies stays in two more of the game's view tests. The effect generators'
// own op stream, which stops making a generator's pictures while its box is out of view (LampRegistry hooks its entry:
// the first six bytes are whole instructions); 0 where it is not found once.
uintptr_t discover_generator_run(ClientText text);
// The model drawer's view test for effect pictures drawn as models (one call, in the drawer): its call site and target.
const char *discover_model_view(ClientText text, uintptr_t &site, uintptr_t &test);
// The effect element matrix builder's near push (`builder`: the builder the element draw wrapper calls). A card whose camera
// depth is under the cutoff is moved out to that depth along the eye's line, its width and height scaled alike; its place is
// the element's camera-space centre (+0x188), turned over in y and depth for flags 4 and 8. The cutoff (0.2 in the game),
// or 0 where any of it is not matched.
float discover_card_push(ClientText text, uintptr_t builder);
// The camera's widest view, as a focal length (242 in the game): where Page Down stops lowering the focal length it reads
// from the camera at `camera_slot` (+`focal_offset`), compared with and then written. 0 where not matched.
float discover_widest_focal(ClientText text, uintptr_t camera_slot, uint32_t focal_offset);

// The game's screen-rectangle visibility test (one function, six callers) and the contract a replacement reproduces.
struct ScreenVisibilityHooks {
    uintptr_t query, impl, read;
    uintptr_t character_call, door_call, glow_call;   // named callers for the statistics; 0 when not matched
    // A character is tested only in its frame of four: the `jz` after the frame-of-four compare leads to the test block
    // (character_test); in the other frames the code falls through to the `cmp` after it (character_gate). Testing every
    // frame writes a short jump to the test block over that `cmp`, so the counter call and the compare up to the `jz`
    // stay as the game has them (TrueFPS checks those bytes and replaces the call). Both 0: not matched.
    uintptr_t character_gate, character_test;
    // The game's own character cadence, read with the gate (all 0 when the gate is not matched): a character is tested
    // when the frame counter ([[counter_object] + counter_offset]) mod 4 equals its frame of four, or every frame while
    // its forced byte, its entity's event bits or the global mode ([[mode_object] + mode_offset]) say so. Offsets
    // relative to the character's query object are fixed by the matched code (see screen_visibility.cpp).
    uintptr_t counter_object, mode_object;
    uint8_t counter_offset, mode_offset;
    // The character's screen box, which the character test sends as its rectangle (minimum at actor + 0x8F8, maximum at
    // + 0x908, x y z w each): the box producer starts it at (1000, 1000, 1000) .. (-1000, -1000, -1000) and widens it
    // by the eight projected corners. The addresses of the pushed start values minimum x, minimum y, maximum x,
    // maximum y; all 0 when not matched.
    uintptr_t box_start[4];
};
const char *discover_screen_visibility(ClientText text, ScreenVisibilityHooks &out);
// Per-eye visibility (VR) borrows fields of the game's own objects for one query: the top of its viewport stack (width
// at +8, height at +12), the depth recorded in its renderer object (+0x1A4), the result owner's words at +12, and two
// calls of an actor (its bounds, vtable +0x3C8 with one argument; whether it is a player, +0x304). True when the game's
// own screen test and character producer read exactly these: `producer` and `mode` are the producer's two matched
// places, `cdx_slot` the renderer object's slot as the test's entry loads it.
bool eye_query_fields_match(const ClientText &text, const ScreenVisibilityHooks &hooks, uintptr_t producer, uintptr_t mode,
                            uintptr_t cdx_slot);

struct EnvironmentHooks {
    uintptr_t projection_call, set_transform;
    uint32_t projection_offset, light_slot_offset, ambient_offset;
    // The second light's slot. The game lights the outdoors with one light (whichever of sun and moon is above) or,
    // in its other mode, with two: the sun always first, the moon second.
    uint32_t second_slot_offset;
};

const char *discover_environment_hooks(ClientText text, EnvironmentHooks &out);

// The game's one ordinary arc call (MOV EAX,[clock]; PUSH EAX; CALL arc) and what its clock is made from: the timer's
// seconds and milliseconds and the server offset. `zone` and `fixed`: the zone global the arc routine itself reads
// first and its fixed-time field (the routine uses that instead of its argument when it is 0 or more). `producer`: the
// routine that makes the clock each frame (its entry a whole 5-byte instruction, A0 and its address).
struct CelestialClockHooks {
    uintptr_t call, update, timer, server_offset, zone;
    uint32_t fixed;
    uint8_t seconds, milliseconds;
    uintptr_t producer;
};
const char *discover_celestial_clock(ClientText text, CelestialClockHooks &out);

// The game's own word on a zone's light: the zone object the arc routine reads (`arc.zone`'s pointer) holds at +0x18
// the light record in use, whose first byte's bit 0 is 1 for a fixed light (a cave's or an indoor zone's: no sun or
// moon); at +0x10 its weather blender. While one weather blends into the next the blender holds the outgoing one at
// +0x08 and the new one's weight at +0x1C (0 to 1), and each blender its weather's two records around the hour at +0x24
// and +0x28 (a resource, its record from +0x30). Each offset is checked against the game's own instruction that uses it.
// `number`: where the zone object keeps the zone's number (+0x1B4), from the game's own read of it (0: not found; the
// marker works without it, only no zone is known by its number).
struct ZoneLightSets { uintptr_t zone = 0; uint32_t number = 0; };
const char *discover_zone_light_sets(ClientText text, const CelestialClockHooks &arc, ZoneLightSets &out);
// The light the zone object at `object` uses now (the global's value, read in the game's frame): `fixed` 0 the sun and
// moon, 1 a fixed light, between while a weather of one kind blends into one of the other (the new one's weight);
// `blending`: a weather blend under way, `from` and `to` each one's kind. `known` false: no object or record (between
// zones): nothing to go by. `zone`: the zone's number, read at `number` (-1 without it).
struct ZoneLightKind { bool known = false, blending = false, from = false, to = false; float fixed = 0, weight = 1; int zone = -1; };
ZoneLightKind zone_light_kind(uintptr_t object, uint32_t number = 0);

// The game's time-of-day reader, which the zone's light colours, fog, sky and weather look ask for the hour: the clock
// the arc call pushes, or the zone's fixed time (the arc's field) while the camera's flag is set. `entry` begins with
// the camera load (A1 and its address: 5 bytes, a whole instruction); ret 4, its one argument where the answer goes.
struct ZoneClockReader { uintptr_t entry, camera, zone, clock; uint32_t fixed; };
const char *discover_zone_clock_reader(ClientText text, const CelestialClockHooks &arc, ZoneClockReader &out);

// The effects' time of day: a float share of the day (0 to 1) that the clock's producer writes each frame, from the timer
// or from the clock, and the effect programs read (the lamps' clock tracks among them: lit at night, out by day).
const char *discover_effect_day(ClientText text, const CelestialClockHooks &arc, uintptr_t &share);

struct PlayerPresence {
    uintptr_t user_handle, control_handle, entries;
    uint32_t limit;
    uint8_t handle_index, handle_id, entity_id, actor;
    uint32_t entity_flags, valid_bit;
};

const char *discover_player_presence(ClientText text, PlayerPresence &out);

// Your character's entity (0: none), as last found: `id` and `index` carry over from call to call. In the world the
// control handle names it; the user handle follows what you select (an enemy, another player), so it is never taken
// for you. A talk or a cutscene hands the control handle to the event's NPC, so it is read only outside events and
// only for a player character's index (`is_player`); your character is found again by its server id (kept across
// zones) when its index changes.
template <class IsPlayer>
uintptr_t local_player(const PlayerPresence &p, bool in_event, IsPlayer is_player, uint32_t &id, uint32_t &index) {
    if (!p.control_handle)
        return 0;
    const auto valid = [&](uint32_t i, uint32_t want) -> uintptr_t {
        const auto entity = i < p.limit ? reinterpret_cast<const uintptr_t *>(p.entries)[i] : 0;
        return entity && *reinterpret_cast<const uint32_t *>(entity + p.entity_id) == want &&
            (*reinterpret_cast<const uint32_t *>(entity + p.entity_flags) & p.valid_bit) ? entity : 0;
    };
    if (!in_event) {
        const auto named = *reinterpret_cast<const uint32_t *>(p.control_handle + p.handle_id);
        const auto at = *reinterpret_cast<const uint32_t *>(p.control_handle + p.handle_index);
        if (named && is_player(at) && valid(at, named))
            id = named, index = at;
    }
    if (!id)
        return 0;
    if (const auto entity = valid(index, id))
        return entity;
    for (uint32_t i = 0; i < p.limit; ++i)
        if (is_player(i))
            if (const auto entity = valid(i, id)) {
                index = i;
                return entity;
            }
    return 0;
}

// The input update's call of the game's device search (every 91 frames with its gamepad on and none connected), the search,
// and the byte that says whether the gamepad is on.
struct PadSearchCall { uintptr_t call, search, enabled; };
const char *discover_pad_search(ClientText text, PadSearchCall &out);

// The game's clock (game_time.cpp). The app object (its pointer at `app_slot`) holds the frame's tick at +0x28 (the 60ths
// of a second the frame stands for), the frame's uncut 60ths at +0x2C and the frame-rate divisor at +0x30, as the game's
// own frame timing writes and reads them (`timing`). Its code reads the tick through two identical functions, max(+0x28,
// 1.0), each followed by 15 bytes of padding (`tick`); your character's movement is the one reader of +0x2C (`move`:
// `mov eax,[app_slot]`, then `mov ecx,[eax+2Ch]`).
struct GameClockSites { uintptr_t app_slot = 0, tick[2] = {}, move = 0, timing = 0; };
const char *discover_game_clock(ClientText text, GameClockSites &out);
// Cutscenes (game_time.cpp's speed-up): the game's local event flag (a byte its action gate reads and its final event
// cleanup clears; both must name it) and the menu manager's focused window (the cutscene's choice menus pause the speed-up).
struct CutsceneSites { uintptr_t event_flag = 0, menu_focus = 0; };
const char *discover_cutscene(ClientText text, CutsceneSites &out);

bool discover_world_position_slot(ClientText text, uint32_t &slot);

// Entity table ranges, from the client's own index predicates: NPCs and monsters below `players`, players up to
// `players_end`, then pets, trusts and other dynamic entities up to `dynamic_end`.
struct EntityRanges { uint32_t players = 0, players_end = 0, dynamic_end = 0; };
const char *discover_entity_ranges(ClientText text, EntityRanges &out);

struct ActorServerHide { uint32_t offset; uint8_t bit; };
bool discover_actor_server_hide(ClientText text, ActorServerHide &out);

struct CutoutCasterLayout {
    uint32_t asset_kind, asset_pose_count, placement_phase, placement_bounds;
    uint32_t mesh_pose_buffers, mesh_attributes, mesh_indices, mesh_texture;
    uint32_t texture_primary, texture_alternate;
    uint32_t packed_mode, packed_vertices, packed_triangles, packed_stride;
};

struct FixedCasterLayout {
    uint32_t records, count, record_step;
    uint32_t placements, placement_count, vertex_format;
    // The game's own call of its fixed-list (door/lever) piece routine: __thiscall(renderer; table, placement), callee pops.
    uintptr_t call = 0, routine = 0;
};

struct WorldCasterLayout {
    uint32_t pool_mode, pool_count, pool_data, pool_step;
    uint32_t placement_step, placement_active, placement_lod, placement_world, placement_alpha_mode;
    uint32_t asset_group_count, asset_groups, group_step;
    uint32_t asset_topology, asset_stride;
    uint32_t mesh_step, mesh_blend, mesh_buffer, mesh_triangles;
    uint32_t area_state;
    CutoutCasterLayout cutout;
    FixedCasterLayout fixed;
};

const char *discover_world_caster_layout(ClientText text, const EnvironmentHooks &environment, WorldCasterLayout &out);

struct WindCasterLayout {
    uintptr_t update, calls[2];
    uintptr_t seed_call, seed;
    uint32_t initialized, asset_wind, state;
};
bool discover_wind_caster_layout(ClientText text, const CutoutCasterLayout &cutout, WindCasterLayout &out);

struct TransportCasterLayout {
    uintptr_t draw, position_getter, angles_getter, identity, rotate_z, rotate_y, rotate_x, translate;
    uintptr_t actor_head;
    uint32_t resource, asset, position, angles, stock_world;
    uint32_t actor_next, hidden_flags;
    uint8_t hidden_bit;
};

const char *discover_transport_caster(ClientText text, const WorldCasterLayout &world, TransportCasterLayout &out);

struct ActorHooks {
    uintptr_t model, destructor;
    uintptr_t draw[2], destroy[3];
};

struct ActorRender {
    uintptr_t animate, deform, light_tint;
    uintptr_t cpu_feature[2];
    uintptr_t resources, textures, device, scene_lights, ambient, environment_matrix;
    // The sky reflection matrix's inputs (the body draw builds diag(1,-1,-1) x scene rotation x light view): the global
    // holding the object that carries the rotation, the rotation's offset in it, and the light view matrix (per body,
    // rebuilt by the draw step just before each body's model draw).
    uintptr_t sky_camera, sky_camera_offset, sky_light_view;
    // The body draw's reflection layout, from the body draw and its draw-step helper (discover_reflection_layout):
    // the actor's flag word, its environment-map handle and loaded bit, the handle's texture field, its sky map and
    // loaded bit, and the device's reflection switch byte. `reflection_found` false: none of it is used (bodies that
    // could carry a reflection stay on the game's drawing).
    struct Reflection {
        uint32_t flags, env, env_loaded, env_texture, sky, sky_loaded, device_switch;
    } reflection;
    bool reflection_found;
    uintptr_t enable_model, deformation_override;
    uintptr_t zone, query_ambient, query_fog, area_getter, mode_getter, material, mip_filter;
    uint32_t v2_default_factor;
    // The aura outline (discover_actor_aura; 0 when not found: bodies carrying one stay on the game's drawing).
    // aura_frame_call: where the game's own call of the frame step returns (XIris's copy reads the step as that call does).
    uintptr_t aura_setting, aura_frame_step, aura_frame_call;
    float aura_radius_scale, aura_degree;
};

// The glowing outline some bodies carry (avatars among them), drawn by the game's body draw (`model`, the
// CXiSkeletonActor_DrawModel hook) after the body has gone into its offscreen picture: the picture is shrunk into a
// 256 x 256 target, drawn around the body once per colour of the aura's definition at offsets that turn a few degrees
// per draw, and once more under the body. Fills the setting reader (the aura is drawn only while game setting 200 is
// on), the frame-step reader (whole degrees per draw) and the radius and degree scales read from those passes.
const char *discover_actor_aura(ClientText text, uintptr_t model, ActorRender &out);

struct ActorCelestialLayout { uint32_t source, filtered, stride, count; };
bool discover_actor_celestial_layout(ClientText text, ActorCelestialLayout &out);

// Earlier diagnostic exports share the cohort, but an unresolved diagnostic
// dependency does not prevent the ordinary actor path from starting.
struct ActorPose {
    uintptr_t compose, compose_sites[2], animate, bind, motion_start;
    uintptr_t binding, mask, count;
    uintptr_t constrain, constraint_value, blend, position, direction;
    uintptr_t prepare_lights, primary_light;
    uint32_t initial_skeleton_blend;
};

// Cloth simulation inputs: zone wind and the per-actor move/no-wind fields.
// Offsets are read from the loaded client's own solver and skin routines.
struct ClothClient {
    uintptr_t zone = 0;
    uint32_t wind_direction = 0, wind_strength = 0, no_wind = 0, move = 0;
    bool ready = false;
};
const char *discover_cloth_client(ClientText text, uintptr_t zone, uintptr_t model_call, ClothClient &out);

// Head-look for owned poses: the turn routine (checked, never called), including its easing-step rule.
struct ActorLook { uintptr_t turn = 0; };
const char *discover_actor_look(ClientText text, uintptr_t animate_and_pose, ActorLook &out);

// Held weapons for owned poses: what the pose driver reads to decide which weapon follows which hand, and the
// two compose passes that carry it (checked, never called).
struct ActorCarry {
    uintptr_t engaged_getter = 0, hand_getter = 0; // vtable +0x320 and +0x328 defaults
    uint32_t engaged = 0, hands = 0;               // actor word (engaged) and the two per-hand bytes after it
    uint8_t info[2]{}, points[2]{};                // per pair: offset in the weapon info block, grip point
};
const char *discover_actor_carry(ClientText text, const ActorPose &pose, ActorCarry &out);

// Held, dead and seated bodies for owned poses: where both copies of the per-actor draw step put them (checked,
// never called).
const char *discover_actor_placement(ClientText text);

const char *discover_actor_hooks(ClientText text, ActorHooks &out);
const char *discover_actor_render(ClientText text, ActorRender &out);
const char *discover_actor_pose(ClientText text, ActorPose &out);

} // namespace xi12::native
