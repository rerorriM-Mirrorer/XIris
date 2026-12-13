#pragma once
#include "world_casters.hpp"
#include "scenery_assets.hpp"
#include "zone_environment.hpp"
#include "scene_view_query.hpp"
#include "water_map.hpp"
#include "actor_view_fade.hpp"
#include <atomic>
#include <cmath>
#include <memory>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include "owned_actor_animation.hpp"
#include "owned_actor_assets.hpp"
#include "owned_actor_deformation.hpp"
#include "owned_actor_materials.hpp"

namespace xi12::native {
struct SharedActorPose;
// Owned scene data shared by normal rendering and optional inspection.
// Draw matching exists only in scene-debug builds.
enum class SceneFamily { Scenery, Wind, Fixed, Transport, Actor };
enum class SceneStatus { Current, Stale, Unsupported, Empty, InteractionProxy };
inline constexpr const char *scene_status_names[]{"current", "stale", "unsupported", "empty", "interaction-proxy"};
static_assert(std::size(scene_status_names)==unsigned(SceneStatus::InteractionProxy)+1);
using SceneStatusCounts = std::array<size_t,std::size(scene_status_names)>;
enum class SceneryAdmission { NotScenery, Dormant, Ordinary, Fixed };
struct SceneGeometry {
    std::vector<DirectX::XMFLOAT3> positions;
    std::vector<uint32_t> triangles;
#ifdef XI12_SCENE_DEBUG
    std::vector<uintptr_t> source_buffers; // comparison keys only, never render-time pointers
#endif
    uint64_t fingerprint = 0;
};
struct SceneObject {
    uint64_t key = 0, generation = 0, asset_generation = 0, pose_version = 0, material_version = 0;
    uint64_t appearance_fingerprint = 0, material_fingerprint = 0, asset_fingerprint = 0, geometry_asset_generation = 0;
    unsigned sampled_pose = UINT_MAX;
    uintptr_t producer = 0, asset = 0, entity = 0, actor = 0;
    uint32_t entity_id = 0;
    uint16_t model = 0;   // an NPC's model as its look gives it (the entity's first look word; 0: none read)
    SceneFamily family = SceneFamily::Scenery;
    SceneStatus status = SceneStatus::Unsupported;
    const char *reason = "no geometry";
    const char *identity_producer = "placement pool";
    const char *asset_producer = "selected placement asset/groups / owned caster buffer copy";
    const char *transform_producer = "placement.world";
    const char *pose_producer = "not applicable";
    const char *material_producer = "original material not owned; diagnostic shading";
    DirectX::XMFLOAT4X4 world{};
    DirectX::XMFLOAT3 origin{}, geometry_origin{};
    bool hidden = false, invisible = false, base_hidden = false, event_hidden = false, selection_hidden = false;
    bool native_hide_known = false, native_hidden = false;
    bool hidden_at_draw = false; // hidden as read by the frame's first scan, which the frame's draws use (debug dump)
    uint16_t native_hide_word = 0; // the game's hidden word; every reader tests all of it
    bool empty_interaction = false;
    bool interaction_proxy = false;
    // A character's alone, made by SceneRegistry::touch (null on every other record: a zone holds thousands of scenery
    // pieces, and the two are 2,200 bytes).
    std::unique_ptr<ActorViewFadeState> view_fade;
    std::unique_ptr<OwnedActorMaterials> owned_materials;
    std::unique_ptr<OwnedActorAnimation> owned_animation;
    std::shared_ptr<scene::PoseData> owned_pose;
    std::shared_ptr<SharedActorPose> shared_pose;
#ifdef XI12_SCENE_DEBUG
    uint64_t shared_prepared = 0, shared_late = 0, shared_published = 0, shared_audits = 0;
    uint64_t consumer_visit_frame = UINT64_MAX, consumer_gap_frame = UINT64_MAX;
    uint64_t consumer_returns = 0, consumer_return_misses = 0;
    uint64_t shared_mismatches = 0, shared_private_writes = 0;
#endif
    std::shared_ptr<OwnedActorAssets> owned_assets;
    std::shared_ptr<OwnedActorDeformation> owned_deformation;
    uintptr_t native_ready_model = 0;
    bool native_ready = false;
    uintptr_t owned_pose_model = 0;
    uintptr_t owned_assets_model = 0;
    uint64_t owned_assets_owner = 0, owned_assets_revision = 0;
    // The last asset capture refused for what the model's own data holds: what was asked for, and at which actor tick.
    uintptr_t refused_assets_model = 0;
    uint64_t refused_assets_owner = 0, refused_assets_revision = 0, refused_assets_tick = 0;
    uint64_t owned_pose_frame = UINT64_MAX, owned_pose_tick = UINT64_MAX;
    uint64_t actor_ticks = 0, last_native_scene_tick = 0, actorless_ticks = 0;
    uint64_t look_step_frame = UINT64_MAX; // the frame our pose last took the game's draw-step head-look inputs
    // Our copy moves on our own clock while the game cannot pose this body: it has unloaded the model, or it keeps
    // the model and waits for a newly requested resource (actor_readiness). Cleared by the game's next pose.
    bool actorless_continuity = false;
    // Cloth meshes simulate once per pose tick, whether or not the game draws.
    std::vector<scene::ClothState> owned_cloth;
    std::vector<uintptr_t> owned_cloth_sources; // game instance each cloth state last took over from
    uint64_t owned_cloth_tick = UINT64_MAX;
    bool cloth_no_wind = false;
    std::array<float, 3> cloth_unseen_move{}; // original off-frustum carry, excluding the next full step
    // Rejoin rule: the game's own pose is the reference. The first native
    // capture after eviction replaces the retained visual at once (no blend).
    uint64_t rejoin_count = 0;
    double rejoin_max_error = 0; // retained visual vs first native-input pose, matrix elements
    // First failing admission stage, for the census. Literal or interned text.
    const char *pose_cause = "no native update observed", *assets_cause = "no asset capture attempted",
        *material_cause = "no late material publication attempted";
#ifdef XI12_SCENE_DEBUG
    OwnedActorDisplacement rejoin_displacement; // retained visual vs first native-input pose
    OwnedActorParity parity; // drawn pose vs the game's published palette, per native model visit
    OwnedActorParity cloth_parity; // our particles vs the game's, after our step
    OwnedActorParity cloth_parity_before; // the same, before our step (which pairing is same-tick depends on call order)
    uint64_t cloth_seeds = 0, cloth_steps = 0;
    uint64_t first_pose_qpc = 0, first_assets_qpc = 0;
    // The game's own drawing of a player's body while our copy keeps it on our clock (actor_draw_probe): lines left,
    // visits still to log after the gap, whether the game came to draw the body since the last draw-step visit and
    // whether ours replaced that draw, and the game's palette at the previous visit.
    uint32_t draw_probe_lines = 0, draw_probe_after = 0;
    bool draw_probe_drew = false, draw_probe_covered = false;
    std::vector<float> draw_probe_previous;
    std::string mount_probe_last; // mount_probe: this record's state at its last line
#endif
    bool world_space_geometry = false;
    uint64_t seen = 0, transform_frame = 0, pose_frame = 0, game_draw_frame = UINT64_MAX, model_visit_frame = UINT64_MAX;
    std::shared_ptr<SceneGeometry> geometry;
    std::array<std::shared_ptr<SceneryAsset>, 3> lods;
    float lod_distance[2]{};
    float wind_phase = 0;
    int16_t alpha_mode = 0;
    bool reverse_cull = false;
    uintptr_t area = 0;
    bool normalize_normals = false;
    uint32_t local_light_ids[4]{};
    std::array<D3DLIGHT8,4> local_lights{};
    std::array<D3DLIGHT8,4> eye_local_lights{};
    // Per eye light: the lamp program's camera-distance fade thresholds (near, far), {0,0} when it has none. The eyes
    // apply the game's fade from their own distance; the flat lights above already carry the game camera's value.
    std::array<DirectX::XMFLOAT2,4> eye_local_fade{};
    std::array<uint32_t,4> local_light_keys{},eye_local_light_keys{};
    unsigned local_light_count=0;
    unsigned eye_local_light_count=0;
    bool local_lights_ready=true,eye_local_lights_ready=true;
    // A switched-off lamp reference leaves the previous drawn placement's lamp in that slot (original draw-order
    // behaviour). observed_* is what the original routine left there the last time it drew this placement.
    bool inherits_lamp=false;
    std::array<D3DLIGHT8,4> observed_lights{};
    std::array<bool,4> observed_active{};
#ifdef XI12_SCENE_DEBUG
    // draw_sources keys this piece is currently listed under; replaced on every re-read so the map never accumulates.
    std::vector<uint64_t> draw_source_keys;
    uint64_t rigid_native_calls=0,rigid_suppressed_draws=0;
#endif
    uint64_t observed_frame=UINT64_MAX;
    SceneryAdmission admission = SceneryAdmission::NotScenery;
    uint32_t view_pool = UINT32_MAX, view_index = 0;
    bool view_own_distance = false;
    float view_distance_squared = 0;
    DirectX::XMFLOAT3 view_origin{};
    // The zone lamp listed at this piece's place (LampRegistry's flames as of SceneRegistry::lamp_places_stamp lamp_version; -1: none).
    mutable uint32_t lamp_version = UINT32_MAX;
    mutable int32_t lamp_flame = -1;
    // Which of the drawn level's surfaces are a lamp's glass (bit i: surface i; SceneRegistry::lamp_glass), for that level
    // as of lamp_places_stamp glass_version.
    mutable uint32_t glass_version = UINT32_MAX;
    mutable const SceneryAsset *glass_asset = nullptr;
    mutable uint64_t glass_mask = 0;
    mutable uint32_t glass_logged = 0;   // (the glass log's stamp this piece was written for)
    // The snapshot visits every placement every frame. These keep what its fingerprints, geometry and world box were
    // computed from, so a placement whose inputs did not change is not rehashed or re-transformed.
    bool fingerprints_ready = false, geometry_inputs_ready = false, world_bounds_ready = false, world_bounds_any = false;
    uint64_t asset_inputs[5]{}, material_inputs[4]{}, geometry_inputs[4]{};
    std::array<const SceneryAsset *, 3> world_bounds_lods{};
    CasterBounds world_bounds{}; // resident non-empty levels of detail, world space
    // Ours to draw (owned_scenery_geometry): decided when the placement is read, not asked again per view.
    bool owned = false;
    // Re-read every frame (door and lift parts, pieces the game flips without a state pass, transports); all other
    // placements change only through the game's state pass and are re-read by a full pass.
    bool dynamic = false;
    bool moving = false;   // in a moving-zone (mode 3) pool: world = placement x the zone's moving transform, re-read every frame
    uint64_t listed = 0; // snapshot in which it was put on the dynamic list
    const SceneryInputs *area_input = nullptr; // light inputs of the placement's area, refreshed every frame
};
inline bool owned_scenery_geometry(const SceneObject &object) { return object.owned; }
// The game's placement state pass, found in the loaded client. It rewrites every placement's state when a zone or a
// building interior (sub-area) loads: drawn, keyed group member (doors, lifts: drawn by the fixed list), or stand-in
// hidden while its interior is loaded. A second routine flips the state of pieces carrying one marker sub-area id
// (Mog House layout mode) without a state pass. Nothing else writes a placement's state after the zone loads.
struct SceneStatePass {
    uint32_t group = 0, subarea = 0;  // placement fields: keyed group id, sub-area id the piece stands in for
    uint32_t marker = 0;              // sub-area id of the pieces the toggle routine flips
    uintptr_t routine = 0;            // the pass (__thiscall, renderer, no arguments)
    std::vector<uintptr_t> calls;     // its direct call sites (zone load, the two interior loads): E8 rel32
};
// How many times the game's state pass has run: counted by the renderer's redirect of the pass's call sites. Every
// zone load and interior load runs it, so a change means every placement must be read again.
inline std::atomic<uint32_t> scene_state_passes{0};
const char *discover_scene_state_pass(ClientText text, const WorldCasterLayout &world, SceneStatePass &out);
// The renderer offset of the moving-zone transform the scenery-instance routine applies when its parent argument is set.
const char *discover_moving_transform(ClientText text, uintptr_t instance, const WorldCasterLayout &world, uint32_t &out);
// Pieces that change only through a full pass, binned by cell on the ground plane by the position the game measures
// view distance from, so a view visits only cells near it and inside it.
struct SceneGrid {
    float origin_x = 0, origin_z = 0, cell = 0;
    int width = 0, height = 0;
    std::vector<uint32_t> start;            // width * height + 1 offsets into members
    std::vector<const SceneObject *> members;
    std::vector<CasterBounds> bounds;       // per cell: union of the members' world boxes
};
struct SceneEntityLayout {
    uint32_t exclusion = 0, selection = 0, invisible = 0;
    uint32_t position = 0, appearance = 0;
    uintptr_t reset = 0, budget_count = 0, budget_limit = 0;
};
const char *discover_scene_entity_layout(ClientText text, const PlayerPresence &presence, SceneEntityLayout &out);
uintptr_t discover_empty_interaction_vtable(ClientText text);
uintptr_t discover_scene_actor_update(ClientText text);
uintptr_t discover_scene_actor_ready(ClientText text);
uintptr_t discover_scene_actor_material(ClientText text);
uintptr_t discover_scene_actor_destructor(ClientText text);
struct SceneActorClock { uintptr_t boundary = 0, state = 0, delta = 0; };
bool discover_scene_actor_clock(ClientText text, SceneActorClock &out);
struct RigidModelLayout {
    uintptr_t call=0, draw=0, light_lookup=0, light_enabled=0;
    uint32_t instance=0, countdown=0, alpha=0, hide=0, key=0;
};
const char *discover_rigid_model(ClientText text,const TransportCasterLayout &transport,const WorldCasterLayout &world,
    const SceneryLayout &scenery,RigidModelLayout &out);
// The game's own draw test for this family (discover_rigid_model): the whole hide word 0, the countdown run out, and
// the key not below 0.0 (a NaN key fails, -0.0 passes).
inline bool rigid_model_drawn(uint16_t hide,uint32_t countdown,float key) { return !hide && !countdown && key>=0.f; }
// A mount (chocobo, raptor and the other mounts) is a second actor of the rider's entity, in the entity slot after
// the rider's; rider and mount point at each other through one link field. Both offsets are read from the game's
// dismount, which clears the two links. Zero when not found: mounts are then left to the game.
struct SceneMountLink { uint32_t slot = 0, link = 0; };
const char *discover_scene_mount_link(ClientText text, const PlayerPresence &presence, SceneMountLink &out);
// Our record id for a mount: the rider's server id with this bit, the game's own convention for the animal's id.
inline constexpr uint32_t scene_mount_id_bit = 0x40000000;

// Which surfaces (bit i: surfaces[i], the first 64; their corners in the world) are a lamp's glass, for lamps at `lamps`:
// of the surfaces lying wholly within 1.5 units of the lamps (a lantern's own parts; never a wall or floor, which reach
// farther), the one with the corner nearest each lamp, when that corner is within half a unit. In Port Jeuno that picks
// the glass of every lantern looked at (its own texture: the crystal, its box or panel), never the hood or housing beside
// it (the next surface out: 0.24 to 0.45 units against the glass's 0.10 to 0.23).
uint64_t lamp_glass_surfaces(const std::vector<std::vector<DirectX::XMFLOAT3>> &surfaces, const std::vector<DirectX::XMFLOAT3> &lamps);
// Lamps the game leaves dark on copies of a lamp's model. A placed piece: its model's name, its
// matrix and its model's box (the model's own space).
struct LampModelPiece { const char *model = nullptr; DirectX::XMFLOAT4X4 world{}; DirectX::XMFLOAT3 lo{}, hi{}; };
struct ModelLamp { uint32_t piece = 0, twin = 0, from = 0; DirectX::XMFLOAT3 at{}; };
// A model is a lamp's when 3 or more of its copies hold a lit lamp (`lamps`: where each is lit) at one place of the model
// (within 0.3 of its units; the lamp inside its box, or 0.1 units out), more than half the copies holding a lamp anywhere
// in it hold it there, at most 8 copies hold none there for each that does, and it is lamp-sized: its box as placed at
// most 8 units long and 3.2 across (a lantern, a torch, a lamp post; not a wall or a house, whose copies hold lamps hung
// beside them). A copy holding nothing at that place, with no picture within 2 units of it (`flames`) and no scenery
// light within 4 (`lights`), is dark: it gets a lamp there, the twin of the nearest copy's (`twin`: its index in `lamps`;
// `from`: that copy, its index in `pieces`). One a lamp: none within 2 units of another.
std::vector<ModelLamp> model_lamps(const std::vector<LampModelPiece> &pieces, const std::vector<DirectX::XMFLOAT3> &lamps,
    const std::vector<DirectX::XMFLOAT3> &flames, const std::vector<DirectX::XMFLOAT3> &lights);
// Where a picture of a lit copy's lamp (`at`, in the world) stands in a dark copy of the same model: the same place of the
// model, through the dark copy's placement (`lit`, `dark`: the two copies' world matrices). False: a lit copy's placement
// that cannot be undone.
bool lamp_copy_place(const DirectX::XMFLOAT4X4 &lit, const DirectX::XMFLOAT4X4 &dark, const DirectX::XMFLOAT3 &at, DirectX::XMFLOAT3 &out);
// A draw's world matrix moved by `offset` in the world (the copy of a lit lamp's flame in a dark copy): the draw goes
// through `view` (the effect pass's is none: its world matrix holds the camera's view already), and the frame's camera
// `camera` turns the offset into the camera's space. False: a view that cannot be undone.
bool moved_draw_world(const DirectX::XMFLOAT4X4 &world, const DirectX::XMFLOAT4X4 &view, const DirectX::XMFLOAT4X4 &camera,
    const DirectX::XMFLOAT3 &offset, DirectX::XMFLOAT4X4 &out);
// A card the game's effect matrix builder pushed out to its near depth (discover_card_push): one within `cutoff` of the
// camera's plane, as a lit lantern's flame beside or just behind the camera, lands far off, on the camera's other side when
// it was behind it, scaled alike. The card at its own place and size (`centre`: the element's camera-space centre; `flip`:
// its flags 4 and 8, which turn y and depth over). False where `built` was not pushed.
bool unpushed_card(const DirectX::XMFLOAT4X4 &built, const DirectX::XMFLOAT3 &centre, bool flip, float cutoff, DirectX::XMFLOAT4X4 &out);
// A draw made from a card's matrix (world = local x built, or built itself): the same draw from `card` instead. False: a
// built matrix that cannot be undone under another world.
bool card_draw_world(const DirectX::XMFLOAT4X4 &world, const DirectX::XMFLOAT4X4 &built, const DirectX::XMFLOAT4X4 &card,
    DirectX::XMFLOAT4X4 &out);
// Whether a ball (`at` in the world, radius `reach`) can show on the screen of a camera with this view and perspective
// projection (either hand): false only when it lies wholly behind the camera or beyond a side of the view. A projection
// that is not a perspective one: true.
bool ball_in_view(const DirectX::XMFLOAT3 &at, float reach, const DirectX::XMFLOAT4X4 &view, const DirectX::XMFLOAT4X4 &projection);
struct SceneRegistry {
    std::unordered_map<uint64_t, SceneObject> objects;
    std::unordered_map<uint64_t, std::shared_ptr<SceneGeometry>> assets;
    std::unordered_map<uint64_t, std::shared_ptr<SceneryAsset>> surface_assets;
    std::vector<uintptr_t> pending_texture_slots;
    std::vector<std::shared_ptr<SceneryAsset>> texture_waits;   // the models those slots belong to (full pass)
#ifdef XI12_SCENE_DEBUG
    int64_t texture_check_ticks = 0, texture_check_max = 0;
    uint64_t texture_check_samples = 0, texture_check_slots = 0;
#endif
    SceneryLayout scenery_layout{};
    SceneryInputLayout input_layout{};
    SceneViewLayout view_layout{};
    SceneViewGrid view_grid{};
    // The zone's water from above (water_map.hpp), made with each collision snapshot while something reads it
    // (water_wanted: Device sets it with Water (Trial)); its generation tells a new one. Wanted in the middle of a zone,
    // the snapshot is taken again for it at the next begin (its water faces are kept only as the map); no longer wanted,
    // the map goes. In a large zone it is tens of megabytes and tens of milliseconds to make.
    WaterMap water_map{}; uint64_t water_generation=0;
    bool water_wanted=false, water_read=false;   // (water_read: this snapshot's faces were made into the map)
    // ... and the sea the game draws past it (water_map.hpp's WaterSheets), from the sheets' draws as Device notes them;
    // its generation tells a new one. Each sheet once (its box rounded to a tenth).
    std::vector<WaterSheet> water_sheet_list; WaterSheets water_sheets{}; uint64_t water_sheets_generation=0;
    std::unordered_set<uint64_t> water_sheet_keys;
    bool note_water_sheet(const WaterSheet &sheet) {
        const auto r=[](float v) { return uint64_t(int64_t(std::lround(v*10))&0xFFFF); };
        const uint64_t key=r(sheet.height)|r(sheet.x0)<<16|r(sheet.z0)<<32|r(sheet.x1)<<48^r(sheet.z1)*0x9E3779B97F4A7C15ull;
        if(water_sheet_list.size()>=4096 || !water_sheet_keys.insert(key).second) return false;
        water_sheet_list.push_back(sheet); water_sheets=water_sheets_build(water_sheet_list); ++water_sheets_generation;
        return true;
    }
    bool view_requested=false, view_ready=false;
#ifdef XI12_SCENE_DEBUG
    // outside-keep.flag beside the DLL (inspection build): a piece wholly outside a view is not counted as decided, so
    // the game draws it itself; toggled at a fixed camera, two pictures show whether that rule ever hides pixels.
    bool keep_outside=false;
#endif
    bool view_distance_only=false;   // ride zones: no camera-list grid; our view selects by distance like the game
    bool view_has_lists=false;
    bool view_error_logged=false;
    float view_distance_scale=0, view_general_distance=0;
    uintptr_t view_native_list=0;
    DirectX::XMFLOAT3 view_native_eye{};
    DirectX::XMFLOAT3 view_main_eye{}, view_eye[2]{};
    uint32_t view_main_list=0, view_eye_list[2]{};
    // The last camera list found at an eye (its native address), and the eyes that found none since the log's last line:
    // given the game's own list, the last one found, or neither.
    mutable uintptr_t view_list_found=0;
    mutable uint64_t view_lists_missed[3]{};
    bool view_eye_ready[2]{};
    uint64_t view_audit_frame=UINT64_MAX;
#ifdef XI12_SCENE_DEBUG
    bool view_compare=false;
    std::wstring view_compare_path;
    uint64_t view_compare_frame=UINT64_MAX;
    uintptr_t view_compare_list=UINTPTR_MAX;
    DirectX::XMFLOAT3 view_compare_eye{};
    std::vector<uint8_t> view_native_drawn;
    std::vector<uint8_t> view_native_visited;
    void compare_native_instance(uintptr_t placement);
    std::vector<uint8_t> view_native_fallback;
#endif
    // Pieces each owned view decided this frame: drawn, or found wholly outside the view (no pixels either way).
    mutable std::vector<uint8_t> view_owned_drawn;
    mutable std::vector<uint8_t> view_eye_drawn[2];
#ifdef XI12_SCENE_DEBUG
    mutable std::vector<uint8_t> view_owned_stage;
    void record_view_stage(const SceneObject &object, uint8_t stage) const;
    uint32_t view_native_instances=0,view_native_api_visits=0;
    mutable uint32_t view_owned_selection_visits=0;
#endif
    class LampRegistry *lamps=nullptr;
    // A piece holding a zone lamp whose flame, glow or crystal the game is running (seen this frame or the one before) is
    // admitted though the camera's list leaves it out, by the distance rule alone, while lamp_pieces is set (Device: look's
    // lamps_far above 1, so the game's lamps run farther away). Port Jeuno's wall lanterns: the glass and chain are such a
    // piece, out of the lists from about 25 units, where the crystal in them is now kept going.
    bool lamp_pieces=false;
    bool lamp_piece_live(const SceneObject &object) const;
    // A lamp's glass: the surfaces of `asset` (the level drawn of a still piece) that are some zone lamp's glass, bit i for
    // surface i (lamp_glass_surfaces' rule on its corners in the world). The lamp then lights its glass evenly, whichever
    // way it faces (the shaders' lamp body), with lamp_glass_on.
    bool lamp_glass_on=false;
    // The glass log (while the light sources are shown, with the lamp list): each lamp piece within 20 units of
    // `glass_log_at` once per stamp, its surfaces' boxes from the nearest flame and which were taken as glass.
    uint32_t glass_log_stamp=0;
    DirectX::XMFLOAT3 glass_log_at{};
    uint64_t lamp_glass(const SceneObject &object, const SceneryAsset &asset) const;
    // Lamps of ours where the game has no flame (a dark copy of a lantern), whose glass lamp_glass finds as
    // a flame's. A changed list has each piece's glass found again as it is next drawn.
    void set_model_lamp_places(const std::vector<DirectX::XMFLOAT3> &places);
    std::vector<DirectX::XMFLOAT3> model_lamp_places;
    void lamp_places_fresh() const;
    mutable uint32_t lamp_places_version=UINT32_MAX, lamp_places_stamp=0;   // (the list's version and size it was made from)
    mutable size_t lamp_places_size=0;
    mutable uint64_t lamp_places_hash=0;   // (the places in order: a new version with the same places keeps the stamp)
    mutable std::unordered_multimap<uint64_t,uint32_t> lamp_places;   // flame indices by their place, in cells of 1/8 unit
    bool capture_light_keys=false;
    std::unordered_map<uintptr_t, SceneryInputs> area_inputs;
    std::array<uintptr_t,2> local_light_tables{};
    // This frame's local light records by (pool, id), read once per record however many pieces share it: ids 1 to 256
    // in a flat table stamped with local_generation (bumped wherever the records are re-read), any other id in the map.
    struct LocalInput { uint64_t generation=0; LocalLightState state{}; D3DLIGHT8 light{}; };
    std::array<std::array<LocalInput,257>,2> local_slots{};
    uint64_t local_generation=1;
    // Every lamp resolved for this frame's flat picture (the game's own records, tinted, as the placements they light
    // receive them; every placement with lamps resolves its own each frame): f(key, light), the key steady in a zone.
    template<class F> void each_local_light(F &&f) const {
        for(unsigned pool=0;pool<local_slots.size();++pool) for(unsigned id=1;id<local_slots[pool].size();++id) {
            const auto &c=local_slots[pool][id];
            if(c.generation==local_generation && c.state==LocalLightState::Resolved) f((pool<<16)|id,c.light);
        }
    }
    std::unordered_map<uint64_t,std::pair<LocalLightState,D3DLIGHT8>> local_inputs;
    std::array<D3DLIGHT8,4> inherited_lights{};
    std::array<bool,4> inherited_light_ready{},inherited_light_active{};
#ifdef XI12_SCENE_DEBUG
    // Diagnostic comparison: actual D3D8 draw API visits of a known buffer/world pair.
    std::unordered_map<uint64_t, std::vector<uint64_t>> draw_sources;
#endif
    PlayerPresence presence{};
    // Entities whose updates we capture: NPCs and players (the client's own index ranges). Without the ranges,
    // NPCs only, as in Step 3.
    EntityRanges entity_ranges{};
    uint32_t actor_index_end = 0x400;
    ClientText actor_text{};
    std::unordered_map<uintptr_t, int32_t> actor_position_offsets;
    SceneEntityLayout entity_layout{};
    ActorServerHide actor_hide{};
    SceneMountLink mount_link{};
    uintptr_t empty_interaction_vtable = 0;
    bool schedule_actor_pose = false;
    bool actor_consumers = false, actor_eye_consumer = false;
    bool actor_gpu_skin = false;
    bool actor_background_consumer(const SceneObject &o) const;
    unsigned share_actor_pose = 0; // 0 off, 1 share, 2 independently audit native publication
    // Our copies draw a body the game shows see-through for Invisible (issue 98), in the main view and the eyes, at the
    // strength the game's own draw takes (owned_actor_alpha). Drawing only: it stays hidden to lighting and shadows.
    bool invisible_body = false;
    // Publication eligibility only: logical hide state and shadow admission stay original.
    bool actor_visual_hidden(const SceneObject &o) const {
        return o.hidden && !(invisible_body && o.invisible && !o.selection_hidden &&
            !(o.native_hide_known ? o.native_hidden : o.base_hidden));
    }
    bool vr_keep_unloaded_characters = false;
    bool actor_parity_probe = false; // scene-debug measurement only
    uint32_t draw_probe_unadmitted_lines = 0; // actor_draw_probe: lines for player actors not admitted yet (capped)
    uint32_t mount_probe_lines = 0; // mount_probe: lines written (capped)
    bool actor_body_suppression = false; // the game's cloth stops simulating for covered actors
    uint64_t actor_update_ticks = 0, actor_pose_evaluations = 0, actor_scene_ticks = 0;
#ifdef XI12_SCENE_DEBUG
    // Step 4 probe: actor updates the registry turned away (mounts and other linked actors), last frame seen.
    struct RejectedTick { uint64_t frame = 0, count = 0; uintptr_t entity = 0; uint32_t index = 0; uint8_t reason = 0; };
    std::unordered_map<uintptr_t, RejectedTick> rejected_ticks;
#endif
    float actor_scene_delta = 0;
    // The game's frame steps (camera +0x28, at least 1; the motion clocks' delta, 0x10014CF0 in build 0x6A7297F5),
    // read at the draw step for the head-look easing. Null keeps the update-time head-look (one draw step late).
    float (__cdecl *actor_frame_steps)() = nullptr;
    uint64_t actor_look_steps = 0;
    WorldCasterLayout layout{};
    TransportCasterLayout transport{};
    RigidModelLayout rigid{};
    bool rigid_models=false;
    int rigid_validated=0;   // 0 not yet drawn, 1 our matrix matched the game's own draw, -1 one differed (the game keeps the family)
    // Furniture actors are walked each frame only for a reader: the eye visibility (eyes configured), owned rigid
    // models (rigid_models) or the inspection view. A flat session without rigid models has none.
    bool transport_readers=true;
    WorldCasterPools pools{};
    std::array<bool, 2> pool_moving{};   // registered mode-3 pools (only with moving_transform discovered)
    uint32_t moving_transform = 0;       // renderer offset of the moving-zone matrix; 0 = moving pools stay on the game's path
    int moving_validated = 0;            // 0 not yet seen, 1 placement x matrix matched the game's own draw, -1 it did not
    DirectX::XMFLOAT4X4 moving_world{};  // this frame's moving-zone matrix
    void moving_pass();
    void move_placement(SceneObject &o, uintptr_t placement);   // a moving-zone piece re-placed with this frame's matrix
    void place_bounds(SceneObject &o);
    uint64_t moving_reread = 0;
    int64_t moving_ticks = 0, moving_ticks_max = 0; unsigned moving_frames = 0;   // the pass's cost, logged every 600 ride frames
    uintptr_t renderer = 0;
    uint64_t epoch = 0, next_generation = 0, frame = 0, snapshot = 0;
    uint64_t surface_version = 0;
    // +1 at every pool change, a sub-area swap included (the epoch changes only with a new scene): the lamps' game
    // objects of a replaced part are gone.
    uint64_t pool_generation = 0;
    // The CPU shape copy of each placement's model (SceneObject::geometry): read by the inspection view and dumps only.
    bool caster_copies = true;
    uint64_t resets = 0, retirements = 0, actor_reloads = 0;
    uint32_t position_slot = 0;
    bool in_world = false, roster_ready = false;
    uint64_t empty_zone_since = 0;   // (GetTickCount64) the game in a zone with none of its scenery loaded; 0: not
    bool prune_surface_assets = false; // set when read models were kept across a sub-area pool change
    // Change-driven snapshot (R2). Without the state pass contract every frame is a full pass.
    SceneStatePass state_pass{};
    bool incremental = false;
    std::vector<SceneObject *> slots;       // placement objects by pool index (pool 0 first)
    std::vector<SceneObject *> dynamic;     // re-read this frame
    std::vector<SceneObject *> lit;         // other placements with local lights: lights resolved every frame
    std::vector<uintptr_t> toggled, areas;  // marker pieces; distinct area producers of the zone
    std::vector<uint64_t> transient;        // transport keys seen last frame
    SceneGrid grid;
    float max_own_distance = 0;             // largest own view distance among grid pieces (squared, unscaled)
    uint32_t state_key = 0; bool state_key_ready = false, grid_view_ready = false;  // scene_state_passes at the last full pass
    uint64_t grid_epoch = UINT64_MAX, full_passes = 0, full_frame = UINT64_MAX;
    uint64_t draw_state_frame = UINT64_MAX;
    // Each owned view's camera this frame: a piece the view did not visit is decided when it lies wholly outside.
    mutable DirectX::XMFLOAT4X4 view_clip[3]{};
    mutable bool view_clip_ready[3]{};
    float wind_phase(const SceneObject &object) const;
    // The detail level a piece is drawn with from `eye` (an index into SceneObject::lods): the game's distance rule, or,
    // with full detail on, the most detailed model at every distance it is drawn (the game's own path gets the same
    // change in its code; see Device::set_scenery_detail). Every view, lamp and the sun's casters choose through here.
    bool full_detail = false;
    unsigned lod(const SceneObject &object, const DirectX::XMFLOAT3 &eye) const {
        const auto band = scenery_lod(object.lod_distance, eye, object.origin);
        return full_detail && band < 3 ? 2 : band;
    }
    // Pieces a view may need: grid cells whose pieces can be within `radius` (the game's view distance, measured from
    // each piece's distance origin) of `center`, whose world box is inside `clip` when given and touches the sphere
    // of `sphere` around `center` when positive; then every dynamic piece. Without a grid, every object.
    template<class F> void for_each_candidate(const DirectX::XMFLOAT3 &center, float radius, const DirectX::XMFLOAT4X4 *clip, float sphere, F &&f) const;
    float view_radius() const;
#ifdef XI12_SCENE_DEBUG
    // Observation only (placement-watch.flag): which bytes of the game's placement records change after the zone
    // loads, and whether this registry would have missed any it reads.
    struct PlacementWatch;
    std::shared_ptr<PlacementWatch> watch;
    void watch_placements(bool start, const std::wstring &path);
    void watch_step();
#endif
    const char *coverage_reason = "not initialized";
    std::unordered_map<uintptr_t, uint64_t> actors;
    // Includes released bodies retained for lighting, unlike the live actor-address index.
    std::unordered_map<uint64_t, SceneObject *> actor_objects;
    // Character records touched since the last begin, and the ones before: what a frame without a full pass must retire.
    std::vector<uint64_t> actor_keys, actor_keys_last;

    void clear();
    void begin(const ZoneLight *light, uint64_t current_frame);
    // begin() with a fault in reading the game's memory caught: false, and the scene dropped (read anew next frame).
    bool begin_guarded(const ZoneLight *light, uint64_t current_frame);
    unsigned read_faults = 0;
    unsigned read_run = 0;        // faults in a row (begin_guarded waits longer after each)
    uint64_t read_retry = 0;      // the frame the scene is next read at
    const char *init_actors(ClientText text);
    void reset_entity(uintptr_t entity);
    void resource_retired(uintptr_t actor);
    void actor_scene_begin(float delta);
    void actor_scene_end();
    void actor_native_pose(uintptr_t actor, uint32_t wrapper);
    // Debug builds: where the game's own drawing puts a player's body while our copy keeps it on our clock (a
    // mount-up's load), at each draw-step visit; and the game's body draw of it (covered: ours replaced it).
    void actor_draw_probe(uintptr_t actor);
    void actor_draw_seen(uintptr_t actor, bool covered);
    // At the game's model draw of `actor`: the sky reflection matrix its body draw computes now.
    void actor_sky_transform(uintptr_t actor);
    // Debug builds: each change of a player's or its mount's body state at a game tick (actor, the game's hide word,
    // arrival and near fades, our record's hidden/ready/continuity and whether it has a pose to draw, and the
    // entity's appearance state, motion state and status bytes), for the mount-up and dismount sequence.
    void mount_probe();
    void actor_readiness(uintptr_t actor, bool ready);
    bool actor_inputs_ready(uintptr_t actor, uintptr_t model);
    void actor_tick(uintptr_t actor, uint32_t model, uint32_t manager, uint32_t motion_start);
    void actor_pose_snapshot(uintptr_t actor, uint32_t model, uint32_t manager, uint32_t motion_start, uint64_t tick = UINT64_MAX);
    // At the game's per-actor draw step, before its pose and before our main-view draw of the body.
    void actor_look_step(uintptr_t actor, uint32_t model, uint32_t manager, uint32_t motion_start,
                         const float *position = nullptr, const float *direction = nullptr);
    bool actor_assets_needed(uintptr_t actor, uintptr_t model, uint64_t owner, uint64_t revision);
    void actor_assets_snapshot(uintptr_t actor, uintptr_t model, uint64_t owner, uint64_t revision, std::shared_ptr<OwnedActorAssets> assets);
    void actor_excluded(uintptr_t actor, const char *cause);
    // Null when every input an owned body draw needs is current this tick;
    // otherwise the first failing stage in plain words (census/diagnostics).
    const char *actor_cause(const SceneObject &object) const;
    // `model` (not 0): refused for what the model's own data holds, so the same model with the same owner and revision
    // is not needed again for 30 of the actor's ticks (a refusal that was only passing is asked for again every tick).
    void actor_assets_refused(uintptr_t actor, const char *cause, uintptr_t model = 0, uint64_t owner = 0, uint64_t revision = 0);
#ifdef XI12_SCENE_DEBUG
    void finish();
    void model_visit(uintptr_t actor);
    void actor_drawn(uintptr_t actor);
    void actor_interaction_proxy(uintptr_t actor);
    void observe_draw(VertexBuffer8 *buffer, const D3DMATRIX &world);
    void actor_geometry(uintptr_t actor, uintptr_t model, std::shared_ptr<SceneGeometry> geometry, uint64_t material);
    void dump(const std::wstring &path) const;
#endif
    SceneObject &touch(SceneFamily family, uintptr_t producer, uint32_t identity = 0);
    const SceneObject *placement_object(uintptr_t producer) const;
    uint32_t drawn_count() const { return scenery_layout.drawn_counter ? *reinterpret_cast<const uint32_t *>(renderer+scenery_layout.drawn_counter) : 0; }
    void observe_lamp_slots(uintptr_t producer);
    bool view_admits(const SceneObject &object, uint32_t selected_list, const DirectX::XMFLOAT3 &eye) const;
    // The camera list at `eye` (one-based; 0: none). Where the eye finds none (the camera swung over a wall's top or into
    // a gap of the grid), the game's own list this frame, else the last one found: taken as no list, every piece was
    // drawn and traced, and the zone's plainer stand-ins covered and shaded its detailed walls as the camera moved.
    uint32_t camera_list(const DirectX::XMFLOAT3 &eye) const;
    // view_admits with no camera list (the game's own distance rule alone), and that rule's limit for the piece: the
    // squared distance from its view origin within which the game draws it (FLT_MAX: none). The sun's cut-outs fade
    // toward it.
    bool view_admits_distance(const SceneObject &object, const DirectX::XMFLOAT3 &eye, float &limit_squared) const;
#ifdef XI12_SCENE_DEBUG
    void compare_view();
    void compare_native_draw(uintptr_t placement, bool fallback=false);
#endif
    void record_view_selection(const SceneObject &object, unsigned view) const;
    bool selected_for_view(const SceneObject &object, unsigned view) const;
    // The flat and eye lamp lists of a placement from its four lamp slots (once a frame per lit piece).
    void resolve_lights(SceneObject &object, uintptr_t placement);
private:
    friend class ActorHandoff;
    SceneObject *actor_record(uintptr_t actor);
    SceneObject &observe_actor(uintptr_t entity);
    SceneObject &observe_mount(uintptr_t entity, uintptr_t mount);
    SceneObject &observe_body(uintptr_t entity, uintptr_t actor, bool mount);
    // The entity's mount while it and the rider still point at each other; otherwise 0.
    uintptr_t linked_mount(uintptr_t entity) const;
    // The record for an update of a roster entity's body or of its linked mount; null for every other actor.
    SceneObject *admitted_actor(uintptr_t actor);
    void scan_actors();
    void deform_actor_snapshot(SceneObject &object);
    void step_actor_cloth(SceneObject &object);
#ifdef XI12_SCENE_DEBUG
    bool measure_actor_parity(SceneObject &object, OwnedActorParity &parity) const;
#endif
    SceneObject *placement(SceneFamily family, uintptr_t placement, bool active);
    SceneObject &read_placement(SceneFamily family, uintptr_t placement);
    SceneObject *dormant_placement(uintptr_t placement);
    void full_pass(const ZoneLight &light);
#ifdef XI12_SCENE_DEBUG
    void register_draw_sources(SceneObject &o);
#endif
    void fixed_pass(const ZoneLight &light);
    void transport_pass();
    void build_grid();
    std::shared_ptr<SceneGeometry> read_asset(uintptr_t asset, unsigned pose, bool wind);
    std::shared_ptr<SceneryAsset> read_surfaces(uintptr_t asset, bool plain_stream = false);   // plain_stream: the transport drawer's reading
    // The retained model still matches the game's (revisions from scenery_asset_revision): the same shape, with its
    // texture bindings rebound in place when only they changed.
    bool same_model(SceneryAsset &model, uint64_t revision, uint64_t textures);
};
extern SceneRegistry *scene_registry; // null when actor ownership and inspection are both off
uint64_t scene_hash(const void *data, size_t bytes);
const char *scene_cause(const char *text); // stable copy of an exception/reason text
void scene_add_triangles(SceneGeometry &mesh, const void *positions, unsigned stride, unsigned vertices,
    const void *indices, bool index32, unsigned first, unsigned count, bool strip);
inline bool scene_box_touches_sphere(const CasterBounds &b, const DirectX::XMFLOAT3 &c, float r) {
    const float x = c.x < b.min.x ? b.min.x - c.x : c.x > b.max.x ? c.x - b.max.x : 0;
    const float y = c.y < b.min.y ? b.min.y - c.y : c.y > b.max.y ? c.y - b.max.y : 0;
    const float z = c.z < b.min.z ? b.min.z - c.z : c.z > b.max.z ? c.z - b.max.z : 0;
    return x * x + y * y + z * z <= r * r;
}
// The members of `grid` a view may need, by the same cell rules as SceneRegistry::for_each_candidate (no dynamic
// pieces). An empty grid visits nothing.
template<class F> void for_each_in_grid(const SceneGrid &grid, const DirectX::XMFLOAT3 &center, float radius, const DirectX::XMFLOAT4X4 *clip, float sphere, F &&f) {
    if (!grid.width) return;
    int x0 = 0, x1 = grid.width - 1, z0 = 0, z1 = grid.height - 1;
    if (radius < 1e30f) {
        const auto cell = [&](float v, float origin) { return int(std::floor((v - origin) / grid.cell)); };
        x0 = (std::max)(x0, cell(center.x - radius, grid.origin_x)); x1 = (std::min)(x1, cell(center.x + radius, grid.origin_x));
        z0 = (std::max)(z0, cell(center.z - radius, grid.origin_z)); z1 = (std::min)(z1, cell(center.z + radius, grid.origin_z));
    }
    for (int z = z0; z <= z1; ++z) for (int x = x0; x <= x1; ++x) {
        const auto c = size_t(z) * grid.width + x;
        if (grid.start[c] == grid.start[c + 1]) continue;
        if (clip && !scenery_visible(grid.bounds[c], *clip)) continue;
        if (sphere > 0 && !scene_box_touches_sphere(grid.bounds[c], center, sphere)) continue;
        for (auto i = grid.start[c]; i < grid.start[c + 1]; ++i) f(*grid.members[i]);
    }
}
template<class F> void SceneRegistry::for_each_candidate(const DirectX::XMFLOAT3 &center, float radius, const DirectX::XMFLOAT4X4 *clip, float sphere, F &&f) const {
    if (!grid.width) { for (const auto &entry : objects) f(entry.second); return; }
    for_each_in_grid(grid, center, radius, clip, sphere, f);
    for (const auto *o : dynamic) f(*o);
}
}
