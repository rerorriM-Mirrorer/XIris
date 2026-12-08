#pragma once
#include "scenery_assets.hpp"
#include "flame_table.hpp"
#include <cstdio>
#include <memory_resource>
#include <unordered_map>
#include <unordered_set>

namespace xi12::native {
struct LampLayout {
    uintptr_t interpreter=0,retire=0,point_vtable=0,world_point=0,parent_matrix=0,pool=0;
    uint32_t position=0,color=0,gain=0,key=0,range=0,power=0,power_ratio=0,range_ratio=0,stream=0;
    uint32_t primary=0,secondary=0,override_matrix=0;
    float rgb_scale=0;
};
const char *discover_lamps(ClientText text,LampLayout &out);
bool safehold_flicker_program(const uint32_t *words);
struct LampSource {
    uintptr_t object=0,generator=0,primary=0,secondary=0,override_matrix=0;
    uint32_t key=0,color=0;
    uint32_t tag=0;   // its generator's name in the zone's data (four characters; one starting with 'c' is for characters only)
    uintptr_t root=0; // the data file its generator is of (its top resource; 0: not read)
    uint8_t pools=0;  // (in a bound record) which of the game's two scenery pools refer to it: bit 1 alone, a town's part
    uint64_t generation=0,updated_frame=0;
    DirectX::XMFLOAT3 stored{},world{};
    float base_range=0,base_power=0,power_ratio=0,range_ratio=0,schedule_gain=0;
    bool schedule_supported=false,position_supported=false,camera_fade_only=false;
    // The program's camera-distance fade (op 0x2e) thresholds, read from its words; {0,0}: none.
    float fade_near=0,fade_far=0;
};
// What a placed picture is painted as, by the names of its textures in the zone's data (crystals
// and windows give light, each with a switch; glowing plants and mushrooms do not): the texture a picture sheet or flat
// picture shows by name, or the textures of the file whose names its model's data holds. Their first eight characters
// are a group, the last eight an item.
enum LampGlow : uint8_t { GlowLamp, GlowPlant, GlowCrystal, GlowWindow };
LampGlow glow_of_texture(const char name[16]);
// A placed picture or picture sheet of the zone's scenery, as the game's data names it: a lamp's glow, a torch's flame
// (and a fountain's spray, smoke, a lit window: `shown` and `sheet` are its kind). Its place is its generator's own,
// fixed in the world.
struct LampFlame {
    uint32_t id=0;                     // its number, not used again while the game runs
    uintptr_t root=0;                  // the data file that listed it first (a town's part may have gone since)
    uint32_t tag=0,folder=0,shown=0;   // its own name, its directory's, and what it shows (four characters each)
    bool sheet=false;                  // a picture sheet (a flame); else a flat picture (a halo)
    bool switched=false;               // under the file's `door` directory: the server decides whether it shows
    bool ran=false;                    // the game has run it (or a copy of it) since the zone was entered
    bool learned=false;                // a town part's, and in the file of what earlier sessions learned (or from it)
    uint8_t glow=GlowLamp;             // what it is painted as (LampGlow; a lamp where its file was not read whole)
    bool lamp=false;                   // a flame or a lamp by the whole game's list (flame_is_lamp; look's lamps_flames)
    // The light the game gives this flame's lamp when its part of the town is loaded, at full strength (power 0: none
    // known): its reach, its power, its colour, and whether it has no schedule (lit by day as at night). Our lamp for
    // it carries this light while the part is not loaded.
    float own_range=0,own_power=0,own_colour[3]{};
    bool own_always=false;
    DirectX::XMFLOAT3 at{};
    uint64_t seen_frame=0;             // the last frame the game ran one of its elements
};
// Original scheduler remains a producer. These records never use published pool
// RGB/power or the post-update gain (which resets zero to one).
class LampRegistry {
public:
    // The placed pictures of the zone's scenery data files (the zone's own, and in a town the part loaded now). Read
    // by the layout of the data file (a generator's setup block: what it makes, what it shows, its place; a resource's
    // name, parent and next resource), which is confirmed on the loaded client by the point lights: each light's
    // generator must say "point light" where the layout expects it, and hang in a tree of named resources. Three such
    // lights confirm it, as long as the lights that read otherwise (counted, the first few named in the log) are no
    // more than those; until then nothing is listed. A file whose light has read so is read whole, from its own list
    // of resources, once the game has run its lights; every one of those lights must be found in that list, or the
    // file's pictures are listed only as the game runs them.
    bool flames_confirmed() const { return setup_checked_>=3 && setup_checked_>=setup_odd_; }
    const std::vector<LampFlame> &flames() const { static const std::vector<LampFlame> none; return flames_confirmed() ? flames_ : none; }
    uint32_t flames_version() const { return flames_version_; }   // steps whenever the list, or a flame's `ran`, changes
    unsigned flames_checked() const { return setup_checked_; }
    unsigned flames_odd() const { return setup_odd_; }
    unsigned files() const { return unsigned(files_.size()); }
    unsigned files_whole() const { unsigned n=0; for(const auto &f:files_) n+=f.walked && !f.refused; return n; }
    uint64_t restarts() const { return restarts_; }   // how often the game's lamp objects started anew (a zone, a town's part swapped)
    unsigned flames_recalled() const { return recalled_; }   // flames of this zone's parts known from earlier sessions
    // A part's light found to belong to this flame's lamp (look_lamps_frame): remembered with the flame, and kept.
    void flame_light(size_t index,float range,float power,const float colour[3],bool always);
    void new_scene();                                 // another zone: its own files
    // Every light of the zone the game holds a record for: f(key, source, light at its own strength, ready this frame).
    template<class F> void each_light(F &&f) const { for(const auto &[key,b]:bound_) if(b.sources==1) f(key,b.source,b.light,b.ready); }
    bool init(Renderer &renderer);
    void shutdown();
    ~LampRegistry() { shutdown(); }
    void begin(uint64_t epoch,uint64_t frame,const std::array<uintptr_t,2> &tables,
        const SceneryLayout &scenery,const SceneryInputLayout &inputs);
    bool light(unsigned pool,uint32_t reference,D3DLIGHT8 &out,uint32_t *source_key=nullptr,DirectX::XMFLOAT2 *fade=nullptr) const;
    // The game's op 0x2e rule: gain x1 nearer than `near`, linear to 0 at `far`, 0 beyond (and at distance 0).
    static float camera_fade(float distance,float near_distance,float far_distance);
    bool shadow_light(uint32_t requested,uint32_t &key,uint64_t &generation,D3DLIGHT8 &out) const;
    void disable(uint32_t key,bool disabled);
    void dump(FILE *file) const;
    const std::unordered_map<uintptr_t,LampSource> &sources() const { return sources_; }
    static bool make_light(const LampSource &source,float rgb_scale,D3DLIGHT8 &out);
    // Bodies: the game copies up to four floor lights into an actor's light slots 1..4 (its actor-light copier,
    // after a floor probe). This observer records each copied light's lamp key, in slot order. Identity only; it
    // is installed on request (the inspection switch or a consumer), never by default.
    bool observe_bodies();
    bool observing_bodies() const { return body_hook_.target!=0; }
    const std::array<uint32_t,4> *body_keys(uintptr_t actor) const { const auto i=body_keys_.find(actor);return i==body_keys_.end()?nullptr:&i->second; }
    uint32_t body_slots() const { return body_slots_; } // actor offset of copied light slot 1 (stride 0x68)
    // True while the game runs the op stream of a lamp's flame or glow of a scenery data file (a listed flame), an
    // element's or its generator's own (the one that makes the elements): the effects' distance fade (Device's
    // effect_distance) lets such lamps fade out farther away.
    static bool running_flame() { return running_flame_>=0; }
    // ... which flame (its index in flames(); -1: none): a lit lantern's flame copied into its dark copies stays in the
    // game's view tests (Device's flame_kept).
    static int32_t running_flame_index() { return running_flame_; }
    // Whether a generator is such a lamp's, run or not (the game's emitter range, Device's lamp_emitter_distance).
    // Lists and marks nothing.
    static bool zone_lamp(uintptr_t generator);
    // The listed flame a generator the game ran is (its index in flames(); -1: none, or not met yet). Lists nothing.
    static int32_t flame_of(uintptr_t generator);
private:
    static inline int32_t running_flame_=-1;
    struct Hook { uintptr_t target=0,trampoline=0; void *callback=nullptr; uint8_t saved[6]{}; };
    struct Bound { uint32_t key=0; unsigned sources=0; uint8_t pools=0; LampSource source{}; D3DLIGHT8 light{}; bool ready=false; };
    Renderer *renderer_=nullptr;
    LampLayout layout_{};
    Hook interpreter_hook_{},retire_hook_{},body_hook_{},generator_hook_{};
    std::unordered_map<uintptr_t,std::array<uint32_t,4>> body_keys_;
    uint32_t body_slots_=0;
    static uintptr_t body_original_;
    static void __fastcall copy_body_lights(uintptr_t actor,void *,const uintptr_t *lights);
    std::unordered_map<uintptr_t,LampSource> sources_;
    // Made anew in every begin(): its records come from a pool that keeps them, not from the heap each frame.
    std::pmr::unsynchronized_pool_resource bound_pool_;
    std::pmr::unordered_map<uint32_t,Bound> bound_{&bound_pool_};
    std::array<std::array<uint32_t,256>,2> references_{};
    // Each pool reference resolved once per frame in begin(); pieces share their lamps, so look-ups are per piece.
    std::array<std::array<const Bound *,256>,2> resolved_{};
    std::unordered_set<uint32_t> disabled_;
    uint64_t next_generation_=0,epoch_=0,retirements_=0,snapshots_=0;
    bool installed_=false,eye_fade_=true;   // native.vr_lamp_fade (0: eyes keep the unfaded lamp power)
    static LampRegistry *active_;
    static uintptr_t interpreter_original_,retire_original_,generator_original_;
    static uint32_t __fastcall interpret(uintptr_t generator,void *,uintptr_t element);
    static uint32_t __fastcall run_generator(uintptr_t generator,void *,uint32_t arg);
    static void __fastcall retire(uintptr_t object,void *);
    // Flames. A scenery data file, known by its top resource (and that one's name and first link, should the game put
    // another file at the same address): `generators` holds every generator of it once it is read whole.
    struct File {
        uintptr_t root=0; uint32_t tag=0; uintptr_t link=0;
        uint64_t added=0,stale_since=0;   // in begin() calls; stale: its lights have not been run since the lamp objects started anew
        unsigned lights=0;
        bool walked=false,refused=false;
        bool zone=false;   // the zone's own file (the game's first scenery pool refers to its lights); else a town's part
        std::unordered_set<uintptr_t> generators;
    };
    // Each generator the interpreter runs for an element that is no point light is looked at once (listed: its flame
    // looked up); `lamp` (-1 not yet known): whether it is a placed picture of a scenery data file, for zone_lamp, which lists nothing.
    struct Met { uint32_t tag=0; uintptr_t setup=0; int32_t flame=-1; bool listed=false; int8_t lamp=-1; };
    std::vector<LampFlame> flames_;
    std::vector<File> files_;
    std::unordered_map<uintptr_t,Met> met_;
    uintptr_t last_met_=0; int32_t last_flame_=-1;
    uint32_t flames_version_=0,next_flame_=0;
    uint64_t restarts_=0;
    unsigned setup_checked_=0,setup_odd_=0;
    // What earlier sessions learned of each zone's parts (lamp-places.txt beside the DLL): a part's data file is loaded
    // only at the part's line, so in a first visit its lamps are known only from there on. By the zone's own data file
    // (its name and what was read of it: `zone_key_`, 0 until that file is read whole).
    struct Learned { uint32_t shown=0; bool sheet=false,switched=false,always=false; DirectX::XMFLOAT3 at{}; float range=0,power=0,colour[3]{}; };
    std::unordered_map<uint64_t,std::vector<Learned>> learned_;
    bool learned_read_=false;
    uint64_t zone_key_=0;
    uintptr_t zone_root_=0;
    unsigned recalled_=0;
    void read_learned();
    bool remember(uint64_t key,const Learned &l);
    void learn_parts();
    void keep(const LampFlame &flame);
    int32_t list(uintptr_t root,uint32_t tag,uint32_t folder,uint32_t shown,bool sheet,bool switched,const DirectX::XMFLOAT3 &at,uint8_t glow=GlowLamp);
    File *file_of(uintptr_t root);
    void drop(size_t file);
    void walk(File &file);
    int32_t flame(uintptr_t root,const uint32_t tags[8],unsigned levels,uint32_t shown,bool sheet,const DirectX::XMFLOAT3 &at,uint8_t glow=GlowLamp);
    Met &met(uintptr_t generator);   // its entry (anew when its name or setup block changed)
    static bool picture_tags(const uint32_t tags[8],unsigned levels);   // a placed picture's chain of names (not weather's)
    // The listed flame a generator is (its index in flames(); -1: none): looked up once, by its name and setup block,
    // and listed where it is a placed picture or picture sheet of a scenery data file. Marks nothing as run or seen.
    int32_t listed_flame(uintptr_t generator);
    void meet(uintptr_t generator);
    static bool install(Hook &hook,uintptr_t target,void *callback);
    static void remove(Hook &hook);
    LampSource &touch(uintptr_t object,uintptr_t generator);
    void capture(LampSource &source);
};
}
