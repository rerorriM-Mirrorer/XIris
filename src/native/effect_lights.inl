// Light from the game's effects: a spell, a job ability, a weapon skill, a monster's or a pet's move lights what is
// around it, in the frame it shows. The game lights nothing from its effects; this is our own.
//
// Which effects: by what the effect is in the game, never by how it looks. Every element the game draws names its
// generator (a handle at +0xfc); a running copy of a generator (CMoGeneratorClone) keeps its owner at +0x64; for
// everything an action starts the owner is the action's script (CMoSchedularTask), whose status (+0x90) names the
// action's record (+0x0c), whose kind is at +0x0c: 1 melee, 2 ranged, 3 weapon skill, 4 magic, 5 item, 6 job ability,
// 11 monster move, 13 pet ability. Footsteps, weather, scenery and mounts have no such owner. (Worked out on the
// local client: effect light by FFXI's own effect categories. The
// classes are found by their names in the client, each step unique; without them no effect gives light.)
// Kinds that give light: weapon skills, magic, job abilities, monsters' moves and pets' abilities; melee swings, ranged
// shots and items do not (an earlier RTX Remix setup's defaults). Crafting too (issue 136): a synthesis's pieces have no
// action (their script's status is empty, or another class runs them as they fade), but each is a running copy of a
// generator from the game's crystal effect, whose top resource is `cris`, in every outcome and with every crystal
// (effect_kinds.hpp). Its light follows what it draws, so a break, a success and a high quality light as they look.
// Weapon glows give light too, on their own dial (weapon_light): the glow a level-119 Relic, Mythic or Empyrean weapon
// puts round its wielder is a copy of a generator in a directory named `aura` (`fr00`, `gp00` under `aura` in the
// race's file), owned by a script with no action (status 0) that runs while the weapon is worn, one a character (issue
// 135: Ragnarok, Bravura, Conqueror and Ukonvasara on the local client, December 9, 2026). A job emote (/jobemote) is
// run the same way, from a job's folder in the race's emote file (`war0` under `hm_e`: effect_job_emote), and lights as
// a glow does, on its own dial (emote_light; issue 221: Warrior, Monk, Scholar and Rune Fencer on the local client,
// December 11, 2026). Unlike a weapon's glow it is still left out where painted onto the ground.
// An element the game paints onto the zone's ground gives none (Stone's glow, Raise's circle, 61 animations of the census
// of December 5, 2026): one class of element also draws the floor's collision triangles round it again, with
// its picture, each floor piece from that piece's own place. Counted as pieces of the spell they lit rubble, steps and
// walls well outside it, in pale light at the top strength (Stone in Fei'Yin). The glow stays as the game paints it.
//
// Where and how bright: each glowing draw of such an element (added to the picture: destination blend ONE, with a
// texture) counts at the middle of what it draws in the world (its origin where its corners are not in memory), in its texture's mean colour times the game's colour factor
// and its corners' own colours (where the game's effects carry their hue). A spell's draws within 1.5 units become one
// light, where they were drawn: the effect lights from its source, on every body's size; a glow's draws become one light
// with each other only (its script), so characters side by side keep their own (effect_light_list.hpp). At most
// kEffectLightsMost a frame (the hand-off's whole lamp list; a test of 254 lights at once cost no more than 64, within
// the PC's noise, December 9, 2026), the nearest the camera. A light's strength follows the square root
// of what was drawn there, a median spell as strong as before (the spell census of December 5, 2026: the drawn weight
// follows how bright an effect looks). It is handed over with the frame's lamps and torches, so it shadows as they
// do, but for the body of the character it sits in (effect_lights_own). What a draw adds to that strength: its opacity times its triangles (a burst of many sprites
// more than one card) or how much it covers (effect_light_cover), whichever is more, so an effect of a few large pieces
// (Aero, Water: a twentieth of Fire's light by triangles alone) lights too, and one of many small sparks (Fire, Bio)
// keeps its light.
// (ended: CMoTask, a finished script's pieces' owner: by its name once one is seen, effect_class_named; the client's name
// for it is not unique enough for effect_class_table)
struct EffectLightTables { uintptr_t clone=0, task=0, ground=0, ended=0; };
static inline EffectLightTables effect_light_tables{};
// A class's table in the client, by its name: the name, the one descriptor that points to it, that descriptor's accessor
// (mov eax, descriptor; ret), and the one table whose first entry is that accessor. 0: a step is missing or not unique.
static uintptr_t effect_class_table(const ClientText &t,const char *name) {
    const struct { uintptr_t start; size_t size; } parts[3]{{t.start,t.size},{t.rdata_start,t.rdata_size},{t.data_start,t.data_size}};
    const size_t length=strlen(name)+1;
    const auto each_dword=[&](uint32_t value,bool aligned,auto &&found) {
        for(const auto &p:parts) {
            if(!p.start || p.size<4) continue;
            const auto *bytes=reinterpret_cast<const uint8_t *>(p.start);
            for(size_t off=aligned ? (4-(p.start&3))&3 : 0; off+4<=p.size; off+=aligned?4:1) {
                uint32_t v; memcpy(&v,bytes+off,4);
                if(v==value) found(p.start+off);
            }
        }
    };
    std::vector<uintptr_t> accessors;
    for(const auto &p:parts) {
        if(!p.start || p.size<=length) continue;
        const auto *bytes=reinterpret_cast<const uint8_t *>(p.start);
        for(size_t off=1; off+length<=p.size; ++off) {
            if(bytes[off-1]!=0 || bytes[off]!=uint8_t(name[0]) || memcmp(bytes+off,name,length)) continue;
            each_dword(uint32_t(p.start+off),true,[&](uintptr_t descriptor) {
                each_dword(uint32_t(descriptor),false,[&](uintptr_t at) {
                    if(t.contains(at-1,6) && *reinterpret_cast<const uint8_t *>(at-1)==0xb8 && *reinterpret_cast<const uint8_t *>(at+4)==0xc3)
                        accessors.push_back(at-1);
                });
            });
        }
    }
    if(accessors.size()!=1) return 0;
    std::vector<uintptr_t> tables;
    each_dword(uint32_t(accessors[0]),true,[&](uintptr_t at) { tables.push_back(at); });
    return tables.size()==1 ? tables[0] : 0;
}
static void discover_effect_lights(const ClientText &t) {
    // The ground painter: the element class's own draw (its table's +0x48), by its call into the walk over the floor's
    // pieces (two vectors and the element, to a helper that passes them on with a reach of 10 units), 0xf9 bytes in.
    const auto walk=t.find("8D 44 24 14 8D 4C 24 20 50 51 8D 4C 24 18 E8 ?? ?? ?? ?? 8B 13 8B CB FF 52 3C 50 8B CB E8");
    const auto walker=walk ? t.branch(walk+14) : 0;
    const bool painter=walker && t.matches(walk-0xf9,"83 EC 28 53 8B D9 8B 83 04 01 00 00 85 C0 0F 84") && t.matches(walker+0x1c,"68 00 00 20 41");
    effect_light_tables={effect_class_table(t,"CMoGeneratorClone"),effect_class_table(t,"CMoSchedularTask"),painter ? walk-0xf9 : 0};
    if(effect_light_tables.clone && effect_light_tables.task && effect_light_tables.ground)
        log("native: effect light: the game's generator copies, action scripts and ground painter found (tables +0x%x, +0x%x, draw +0x%x)",
            unsigned(effect_light_tables.clone-t.start),unsigned(effect_light_tables.task-t.start),unsigned(effect_light_tables.ground-t.start));
    else {
        log("native: effect light unavailable: %s",effect_light_tables.clone && effect_light_tables.task ? "the game's ground painter was not found" : "the game's effect classes were not found by name");
        effect_light_tables={};
    }
}
// What is read of an effect element (effect objects can end while their pieces fade: every read is guarded): the names
// from its generator copy up to the top resource of its data file (`chain`, the top last; a resource's parent: a handle at
// +0x28, its name at +0x20, as lamps.cpp reads them) and that file's number (the top's +0x34); its generator copy's owner
// (+0x64): a running script (`script`; its action status +0x90 -> record +0x0c -> kind +0x0c, its caster's and target's actors +0x40 and +0x44), a finished one's (`ended`: CMoTask, its pieces still fading) or another (a character's
// footsteps, scenery: none).
struct EffectSeen {
    uint32_t chain[8]{}; uint32_t links=0, file=0, action=0;
    uintptr_t script=0; bool status=false, ended=false;
    uintptr_t actors[2]{};
};
static bool effect_seen(uintptr_t element,EffectSeen &s) {
    if(!effect_light_tables.clone) return false;
    __try {
        const auto handle=*reinterpret_cast<const uintptr_t *>(element+0xfc);
        uintptr_t p=handle ? *reinterpret_cast<const uintptr_t *>(handle) : 0;
        if(!p || *reinterpret_cast<const uintptr_t *>(p)!=effect_light_tables.clone) return false;
        const auto owner=*reinterpret_cast<const uintptr_t *>(p+0x64);
        while(s.links<8) {
            s.chain[s.links++]=*reinterpret_cast<const uint32_t *>(p+0x20);
            const auto parent=*reinterpret_cast<const uintptr_t *>(p+0x28);
            const auto next=parent ? *reinterpret_cast<const uintptr_t *>(parent) : 0;
            if(!next || next==p) { s.file=*reinterpret_cast<const uint32_t *>(p+0x34); break; }
            p=next;
        }
        const auto owner_class=owner ? *reinterpret_cast<const uintptr_t *>(owner) : 0;
        if(owner_class==effect_light_tables.task) {
            s.script=owner;
            const auto status=*reinterpret_cast<const uintptr_t *>(owner+0x90);
            const auto record=status ? *reinterpret_cast<const uintptr_t *>(status+0x0c) : 0;
            s.status=status!=0;
            s.action=record ? *reinterpret_cast<const uint32_t *>(record+0x0c) : 0;
            s.actors[0]=*reinterpret_cast<const uintptr_t *>(owner+0x40); s.actors[1]=*reinterpret_cast<const uintptr_t *>(owner+0x44);
        } else if(owner_class) {
            if(!effect_light_tables.ended && effect_class_named(owner_class,"CMoTask")) {
                effect_light_tables.ended=owner_class;
                log("native: effect light: finished scripts' pieces found (their owner's table %p)",reinterpret_cast<void *>(owner_class));
            }
            s.ended=owner_class==effect_light_tables.ended;
        }
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Whether a class's table is the one with this name: its first entry the accessor (mov eax, descriptor; ret), the
// descriptor's first words the name's (as effect_class_table finds them, the other way round).
static bool effect_class_named(uintptr_t table,const char *name) {
    __try {
        const auto accessor=*reinterpret_cast<const uintptr_t *>(table);
        if(*reinterpret_cast<const uint8_t *>(accessor)!=0xb8 || *reinterpret_cast<const uint8_t *>(accessor+5)!=0xc3) return false;
        const auto descriptor=*reinterpret_cast<const uintptr_t *>(accessor+1);
        for(int i=0;i<4;++i) {
            const auto *p=*reinterpret_cast<const char *const *>(descriptor+4*i);
            if(p && p[0]=='C' && !strcmp(p,name)) return true;
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}
// An actor's entity index (actor +0x70 -> entity +0x74), UINT32_MAX: none or unreadable.
static uint32_t effect_actor_index(uintptr_t actor) {
    if(!actor) return UINT32_MAX;
    __try {
        const auto entity=*reinterpret_cast<const uintptr_t *>(actor+0x70);
        return entity ? *reinterpret_cast<const uint32_t *>(entity+0x74) : UINT32_MAX;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return UINT32_MAX; }
}
// The generator behind an element, 0: none or unreadable (guarded as above).
static uintptr_t effect_generator(uintptr_t element) {
    __try {
        const auto handle=*reinterpret_cast<const uintptr_t *>(element+0xfc);
        return handle ? *reinterpret_cast<const uintptr_t *>(handle) : 0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
// ... of an element drawn as a card kept turned to the screen (its flags: bit 0, none of 0x1c0, as
// effect_element_matrix notes a glow card).
static uintptr_t effect_card_generator(uintptr_t element) {
    if(!effect_element.flags) return 0;
    __try {
        const uint32_t flags=*reinterpret_cast<const uint32_t *>(element+effect_element.flags);
        if(!(flags&1) || (flags&0x1c0)) return 0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return effect_generator(element);
}
// Whether an element is one the game paints onto the zone's ground (above): its class's own draw is the ground painter.
static bool effect_ground_painted(uintptr_t element) {
    __try { return *reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(element)+0x48)==effect_light_tables.ground; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static constexpr size_t kEffectLightsMost=look::max_lamps;
size_t effect_lights_most() const { return std::clamp<size_t>(size_t(look_used_.spell_most),1,kEffectLightsMost); }   // (spell_most)

std::vector<EffectLight> effect_lights_;          // this frame's, merged
uint64_t effect_lights_frame_=UINT64_MAX;
float effect_lights_eye_[3]{};                    // this frame's camera, in the world (the nearest lights are kept)
uint32_t effect_light_kind_=0;                    // the group of the element being drawn (EffectGroup), where it gives light
uintptr_t effect_light_source_=0;                 // ... for a weapon's glow or a job emote, its script (EffectGlows, EffectEmotes)
uintptr_t effect_light_actors_[2]{};              // ... its script's caster and target (actors), whose bodies may let its light through
// What each data file's effect was, by the file's number, while its script ran: its group and whose (EffectWho), and the
// frame last seen, so its pieces still fading once the script has ended (owner `ended`) light as it did.
// shortcut: by file number alone, two characters' same effect share one entry; key by the generator copy if that mixes.
struct EffectLeftover { uint32_t group=0, who=0; uint64_t frame=0; uintptr_t actors[2]{}; };
std::unordered_map<uint32_t,EffectLeftover> effect_leftovers_;
int32_t effect_crystal_=-1;                       // the zone's glowing crystal whose picture is being drawn (its flame), -1: none
// What each kind of glowing crystal (what its pictures show, sheet or flat: as look_lamps_frame's kind_of) looks like as
// the game draws it: its draws' colours, weighed (effect_crystal_note), and their weight. For this zone (sun_epoch_).
std::unordered_map<uint64_t,std::array<float,4>> crystal_kind_colours_;
uint32_t effect_light_said_=0,effect_light_draws_=0,effect_light_most_=0;
// The draw's own corners, where the caller has them in memory (a draw from memory, or from a buffer we keep a copy of):
// set around prepare() by the draw calls while such an element draws.
const uint8_t *effect_light_vertices_=nullptr; UINT effect_light_stride_=0,effect_light_vertex_count_=0;
bool effect_light_upload_=false;   // the corners lie in upload memory (a dynamic buffer's slice): read with upload_read
mutable std::vector<uint8_t> effect_light_copy_;   // ... copied out at the draw's first read (effect_light_corner)
mutable bool effect_light_copied_=false;
void effect_light_corners(const void *data,UINT stride,UINT count,bool upload=false) {
    effect_light_vertices_=effect_light_kind_ || effect_crystal_>=0 || effect_flame_>=0 || effect_sea_ ? static_cast<const uint8_t *>(data) : nullptr; effect_light_stride_=stride; effect_light_vertex_count_=count;
    effect_light_upload_=upload; effect_light_copied_=false;
}
// `size` bytes of corner v, `at` bytes in. In upload memory, the draw's first read copies all its corners out in whole
// lines and the rest read the copy, up to 32 KB (past that, copying costs more than the reads it saves: the cover reads
// at most 256 corners).
void effect_light_corner(UINT v,UINT at,void *out,UINT size) const {
    const uint8_t *from=effect_light_vertices_+size_t(v)*effect_light_stride_+at;
    const size_t all=size_t(effect_light_vertex_count_)*effect_light_stride_;
    if(!effect_light_upload_) memcpy(out,from,size);
    else if(all>32768) upload_read(from,out,size);
    else {
        if(!effect_light_copied_) { effect_light_copy_.resize(all); upload_copy(effect_light_vertices_,effect_light_copy_.data(),all); effect_light_copied_=true; }
        memcpy(out,effect_light_copy_.data()+(from-effect_light_vertices_),size);
    }
}
// ... from stream 0's buffer, `first` corners in. (Not stream_vertices(): a draw whose corner count runs past the buffer's
// end, as the game's count for an indexed draw can, still lights by the corners there.)
void effect_light_corners_stream(UINT first,UINT count) {
    effect_light_vertices_=nullptr;
    if((!effect_light_kind_ && effect_crystal_<0 && effect_flame_<0 && !effect_sea_) || !streams_[0].vb || !streams_[0].stride) return;
    const auto &b=streams_[0].vb->buf;
    const uint8_t *bytes=b.dynamic ? b.slice.cpu : (b.shadow.empty() ? nullptr : b.shadow.data());
    const UINT64 from=UINT64(first)*streams_[0].stride;
    if(!bytes || from>=b.size) return;
    effect_light_corners(bytes+from,streams_[0].stride,UINT((std::min)(UINT64(count),(b.size-from)/streams_[0].stride)),b.dynamic);
}
// Each group's strength (Effect Lighting's sliders), 0 for none.
float effect_group_dial(uint32_t group) const {
    const auto &o=look_used_;
    switch(group) {
    case EffectSpells: return o.spell_light;   case EffectAbilities: return o.ability_light; case EffectSkills: return o.skill_light;
    case EffectMonsters: return o.monster_light; case EffectPets: return o.pet_light;     case EffectItems: return o.item_light;
    case EffectCrafting: return o.craft_light; case EffectGlows: return o.weapon_light;   case EffectEmotes: return o.emote_light;
    default: return 0.f;
    }
}
bool effect_lights_wanted() const {
    if(!look_used_.effect_light || !look_used_.lamps_own || !effect_light_tables.clone) return false;
    for(uint32_t g=EffectSpells; g<EffectGroups; ++g) if(effect_group_dial(g)>0.f) return true;
    return false;
}
EffectWho effect_who_of(uintptr_t actor) const {
    const auto &r=GameTime::entity_ranges();
    return effect_who(effect_actor_index(actor),environment_installed_ ? environment_.local_index() : UINT32_MAX,r.players,r.players_end);
}
// From the game's element dispatch: the element about to draw (its group and a glow's script kept while it draws), and
// after it.
struct EffectLightNow { uint32_t kind; uintptr_t source, actors[2]; };
EffectLightNow effect_light_enter(uintptr_t element) {
    const EffectLightNow prior{effect_light_kind_,effect_light_source_,{effect_light_actors_[0],effect_light_actors_[1]}};
    effect_light_kind_=0; effect_light_source_=0; effect_light_actors_[0]=effect_light_actors_[1]=0;
    if(!effect_lights_wanted()) return prior;
    EffectSeen s;
    if(!effect_seen(element,s)) return prior;
    uint32_t group=EffectNone; EffectWho who=WhoUnknown;
    if(s.script) {
        const auto &r=GameTime::entity_ranges();
        const auto pet=[&](uintptr_t actor) { const uint32_t i=effect_actor_index(actor); return r.players_end && i!=UINT32_MAX && i>=r.players_end; };
        const bool glow=!s.status && s.links>2 && s.chain[2]==effect_tag("aura");   // (lop0 < aura < the weapon's file)
        group=effect_group(s.action,s.chain,s.links,glow,!s.action && (pet(s.actors[0]) || pet(s.actors[1])));
        who=effect_who_of(s.actors[0]);
        if(group==EffectGlows || group==EffectEmotes) effect_light_source_=s.script;   // (each character's its own light)
        if(group && s.file) {
            if(effect_leftovers_.size()>=512)   // (the long gone, now and then)
                for(auto i=effect_leftovers_.begin(); i!=effect_leftovers_.end();) i=r_.frame-i->second.frame>=600 ? effect_leftovers_.erase(i) : std::next(i);
            effect_leftovers_[s.file]={group,uint32_t(who),r_.frame,{s.actors[0],s.actors[1]}};
        }
        effect_light_actors_[0]=s.actors[0]; effect_light_actors_[1]=s.actors[1];
    } else if(s.ended && s.file) {
        const auto left=effect_leftovers_.find(s.file);
        if(left!=effect_leftovers_.end()) {
            if(r_.frame-left->second.frame<600) {   // (10 s at 60 FPS)
                group=left->second.group,who=EffectWho(left->second.who);
                effect_light_actors_[0]=left->second.actors[0]; effect_light_actors_[1]=left->second.actors[1];
            }
            else effect_leftovers_.erase(left);
        }
    }
    if(!group || !(effect_group_dial(group)>0.f) || !effect_who_lights(who,look_used_.effect_mine,look_used_.effect_players,look_used_.effect_others)
       || (group!=EffectGlows && effect_ground_painted(element))) { effect_light_source_=0; return prior; }
    effect_light_kind_=group;
    return prior;
}
void effect_light_leave(const EffectLightNow &prior) {
    effect_light_kind_=prior.kind; effect_light_source_=prior.source; effect_light_actors_[0]=prior.actors[0]; effect_light_actors_[1]=prior.actors[1];
}
// ... and whether it is a glowing crystal's picture (its generator a placed picture of the zone painted as a crystal),
// while crystals give light: its flame, -1 none.
int32_t effect_crystal_enter(uintptr_t element) {
    const int32_t prior=effect_crystal_;
    effect_crystal_=-1;
    if(look_used_.lamps_crystals && look_used_.lamps_own && scenery_ && scenery_->registry.lamps) {
        const int32_t f=LampRegistry::flame_of(effect_generator(element));
        const auto &flames=scenery_->registry.lamps->flames();
        if(f>=0 && size_t(f)<flames.size() && flames[size_t(f)].glow==GlowCrystal) effect_crystal_=f;
    }
    return prior;
}
// Flame-first lamps (lamps_flames, a trial): a flame or lamp of the whole game's list (LampFlame::lamp) whose picture is
// being drawn (its flame; -1: none), and each such flame as the game last drew it, by its number, for this zone
// (sun_epoch_): the frame, the colour its draws added (its texture's mean times the game's colour factors and its
// opacity; summed over the frame's draws), the brightest of them (`now`: its strongest channel), where its draws'
// corners are in the world, from its own place (`off`: their middle, eased over its draws; `placed` once there is one.
// The game sets a picture's place and draws its shape from there, and the shape need not be round it: Aht Urhgan
// Whitegate's hanging lamps are drawn a unit below their place, its pillars' fires 10.9 units above theirs, on the
// ground), and how far the corners have reached from that middle (`size`: the farthest times the square root of two,
// which is the side of a square card whichever way the card or the camera is turned; 0 while no draw had its corners
// in memory). `elsewhere`: its draws that were not at that place (the game draws some pictures at several places:
// two of Aht Urhgan Whitegate's wall lamps, whose draws' middle lay 8 units from their place and spread 20 units; the
// lamp is lit at the first place drawn, and a draw more than its size from there, or 2 units, counts neither for its
// place nor for its size).
// `missed`: how long
// the game has run it in view without drawing it, in seconds (a fire's pictures come in bursts); `seen_from`: the farthest from the camera it has been drawn
// (look_lamps_frame).
int32_t effect_flame_=-1;
// The sea the game draws past the water it marks (Water (Trial): water_map.hpp's WaterSheets): the generator of the
// zone's own placed picture being drawn, while it is one whose draws are still looked at (0: none), and each such
// generator's draws looked at in its first three frames drawn (for the zone's water map's generation).
uintptr_t effect_sea_=0;
struct SeaSeen { uint64_t frame=0; uint8_t frames=0; };
std::unordered_map<uintptr_t,SeaSeen> effect_sea_seen_; uint64_t effect_sea_zone_=UINT64_MAX; unsigned effect_sea_said_=0;
uintptr_t effect_sea_enter(uintptr_t element) {
    const uintptr_t prior=effect_sea_;
    effect_sea_=0;
    if(!look_used_.water || !scenery_ || scenery_->registry.water_map.empty()) return prior;
    if(effect_sea_zone_!=scenery_->registry.water_generation) { effect_sea_seen_.clear(); effect_sea_zone_=scenery_->registry.water_generation; effect_sea_said_=0; }
    const uintptr_t g=effect_generator(element);
    if(!g) return prior;
    const auto found=effect_sea_seen_.find(g);
    if(found!=effect_sea_seen_.end() && found->second.frames>=3 && found->second.frame!=r_.frame) return prior;
    if(LampRegistry::zone_lamp(g)) effect_sea_=g;
    else effect_sea_seen_[g].frames=3;   // (not one: never looked at again)
    return prior;
}
// One draw of such a picture into the world picture (Device::prepare): a sheet lying level (its corners within 0.05 of
// one height), at least 32 units each way, within a unit of a level the zone's water gives, is the sea there.
void effect_sea_note() {
    SeaSeen &seen=effect_sea_seen_[effect_sea_];
    if(seen.frame!=r_.frame) { seen.frame=r_.frame; ++seen.frames; }
    if(glow_view_frame_!=r_.frame || !effect_light_vertices_ || effect_light_vertex_count_<3 || (vs_&0x80000000) ||
       (vs_&D3DFVF_POSITION_MASK)==D3DFVF_XYZRHW || effect_light_stride_<12) return;
    using namespace DirectX;
    XMVECTOR det;
    const XMMATRIX to=XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&xf_[10]))*XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&xf_[0]))*
        XMMatrixInverse(&det,XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&glow_view_)));
    WaterSheet s{0,1e30f,1e30f,-1e30f,-1e30f};
    float low=1e30f,high=-1e30f;
    static float points[1024][2];
    size_t count=0;
    for(UINT v=0,step=(effect_light_vertex_count_+1023)/1024;v<effect_light_vertex_count_ && count<1024;v+=step) {
        XMFLOAT3 p; effect_light_corner(v,0,&p,12);
        XMFLOAT3 w; XMStoreFloat3(&w,XMVector3TransformCoord(XMLoadFloat3(&p),to));
        if(!(std::isfinite(w.x) && std::isfinite(w.y) && std::isfinite(w.z))) return;
        low=(std::min)(low,w.y); high=(std::max)(high,w.y);
        s.x0=(std::min)(s.x0,w.x); s.z0=(std::min)(s.z0,w.z); s.x1=(std::max)(s.x1,w.x); s.z1=(std::max)(s.z1,w.z);
        points[count][0]=w.x; points[count][1]=w.z; ++count;
    }
    // (a strip narrower than 32 units is a wave along a shore, not the sea: Valkurm's at 3.87, 24 wide, lay on its beach)
    if(!(high-low<0.05f) || s.x1-s.x0<32 || s.z1-s.z0<32) return;
    s.height=0.5f*(low+high);
    auto &scene=scenery_->registry;
    bool near_level=false;
    for(const float l:scene.water_map.marked) near_level=near_level || std::fabs(l-s.height)<=1.f;
    if(!near_level || !water_sheet_past_marked(scene.water_map,points,count,s.height) || !scene.note_water_sheet(s)) return;
    if(effect_sea_said_<16) log("native: water: the game's sea sheet at %.2f over %.0f %.0f to %.0f %.0f taken as water (%zu sheets, the map %d x %d squares of %.0f units)%s",
        s.height,s.x0,s.z0,s.x1,s.z1,scene.water_sheet_list.size(),scene.water_sheets.width,scene.water_sheets.height,WaterSheets::kCell,++effect_sea_said_==16 ? "; no more said this zone" : "");
}
struct FlameDrawn { uint64_t frame=0; float colour[3]{},now=0,size=0,seen_from=0,missed=0,off[3]{}; bool placed=false; uint32_t elsewhere=0; };
std::unordered_map<uint32_t,FlameDrawn> flame_drawn_;
int32_t effect_flame_enter(uintptr_t element) {
    const int32_t prior=effect_flame_;
    effect_flame_=-1;
    if(look_used_.lamps_flames && look_used_.lamps_own && scenery_ && scenery_->registry.lamps) {
        const int32_t f=LampRegistry::flame_of(effect_generator(element));
        const auto &flames=scenery_->registry.lamps->flames();
        if(f>=0 && size_t(f)<flames.size() && flames[size_t(f)].lamp) effect_flame_=f;
    }
    return prior;
}
// One draw of such a flame's picture into the world picture (Device::prepare).
void effect_flame_note() {
    const auto &flames=scenery_->registry.lamps->flames();
    if(size_t(effect_flame_)>=flames.size() || glow_view_frame_!=r_.frame) return;
    const LampFlame &f=flames[size_t(effect_flame_)];
    float colour[3],amount,corner_alpha;
    if(!effect_draw_colour(colour,amount,corner_alpha)) return;
    FlameDrawn &d=flame_drawn_[f.id];
    if(d.frame!=r_.frame) { d.frame=r_.frame; d.now=0; d.colour[0]=d.colour[1]=d.colour[2]=0; }
    for(int i=0;i<3;++i) { d.colour[i]+=colour[i]*amount; d.now=(std::max)(d.now,colour[i]*amount); }
    // Its corners in the world (as effect_light_note takes a spell's), those within 16 units of the flame's own place
    // (the widest lamp there is; up to 64 of them, evenly spread).
    if(!effect_light_vertices_ || effect_light_vertex_count_<3 || (vs_&0x80000000) || (vs_&D3DFVF_POSITION_MASK)==D3DFVF_XYZRHW || effect_light_stride_<12) return;
    using namespace DirectX;
    XMVECTOR det;
    const XMMATRIX to=XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&xf_[10]))*XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&xf_[0]))*
        XMMatrixInverse(&det,XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&glow_view_)));
    XMFLOAT3 from[64]; UINT n=0; float sum[3]{};
    for(UINT v=0,step=(effect_light_vertex_count_+63)/64;v<effect_light_vertex_count_ && n<64;v+=step) {
        XMFLOAT3 p; effect_light_corner(v,0,&p,12);
        XMFLOAT3 w; XMStoreFloat3(&w,XMVector3TransformCoord(XMLoadFloat3(&p),to));
        const XMFLOAT3 o{w.x-f.at.x,w.y-f.at.y,w.z-f.at.z};
        if(!(o.x*o.x+o.y*o.y+o.z*o.z<=16.f*16.f)) continue;   // (also one that is no number)
        from[n++]=o; sum[0]+=o.x; sum[1]+=o.y; sum[2]+=o.z;
    }
    if(!n) return;
    const float middle[3]{sum[0]/float(n),sum[1]/float(n),sum[2]/float(n)};
    if(d.placed) {
        const float x=middle[0]-d.off[0],y=middle[1]-d.off[1],z=middle[2]-d.off[2],within=(std::max)(2.f,d.size);   // (`near` is a macro of windows.h)
        if(x*x+y*y+z*z>within*within) { ++d.elsewhere; return; }
    }
    for(int i=0;i<3;++i) d.off[i]=d.placed ? d.off[i]+(middle[i]-d.off[i])*0.05f : middle[i];
    d.placed=true;
    float farthest=0;
    for(UINT i=0;i<n;++i) {
        const float x=from[i].x-d.off[0],y=from[i].y-d.off[1],z=from[i].z-d.off[2];
        farthest=(std::max)(farthest,x*x+y*y+z*z);
    }
    d.size=(std::max)(d.size,sqrtf(2*farthest));
}
// How much one draw covers, the opacity its alpha stages give it (the colour factor's alpha and its corners'
// alpha, where a stage reads them) times its size in the world (the two longest sides of the box round its corners, at
// most 100 square units); -1 without its corners in memory. `to` takes its corners into the world; `mid` gets the middle
// of the box round them (left as it was without them). Times 1.1, so Fire's pieces add up to what they did (measured in
// game over 36 spells, 11 job abilities and 7 weapon skills: the mean over Fire's own part).
float effect_light_cover(const DirectX::XMMATRIX &to,float corner_alpha,float mid[3]) const {
    if(!effect_light_vertices_ || effect_light_vertex_count_<3 || (vs_&0x80000000) || (vs_&D3DFVF_POSITION_MASK)==D3DFVF_XYZRHW || effect_light_stride_<12)
        return -1;
    bool factor=false,corners=false;
    for(unsigned s=0;s<2;++s) {
        const DWORD op=tss_[s][D3DTSS_ALPHAOP];
        if(op==D3DTOP_DISABLE) break;
        for(const auto arg:{D3DTSS_ALPHAARG1,D3DTSS_ALPHAARG2}) {
            if((arg==D3DTSS_ALPHAARG1 && op==D3DTOP_SELECTARG2) || (arg==D3DTSS_ALPHAARG2 && op==D3DTOP_SELECTARG1)) continue;
            const DWORD from=tss_[s][arg]&D3DTA_SELECTMASK;
            factor=factor || from==D3DTA_TFACTOR; corners=corners || from==D3DTA_DIFFUSE;
        }
    }
    using namespace DirectX;
    float lo[3]{FLT_MAX,FLT_MAX,FLT_MAX},hi[3]{-FLT_MAX,-FLT_MAX,-FLT_MAX};
    for(UINT v=0,step=(std::max)(1u,effect_light_vertex_count_/256);v<effect_light_vertex_count_;v+=step) {
        XMFLOAT3 p; effect_light_corner(v,0,&p,12);
        XMFLOAT3 w; XMStoreFloat3(&w,XMVector3TransformCoord(XMLoadFloat3(&p),to));
        const float c[3]{w.x,w.y,w.z};
        for(int i=0;i<3;++i) { lo[i]=(std::min)(lo[i],c[i]); hi[i]=(std::max)(hi[i],c[i]); }
    }
    if(std::isfinite(lo[0]+lo[1]+lo[2]+hi[0]+hi[1]+hi[2])) for(int i=0;i<3;++i) mid[i]=(lo[i]+hi[i])/2;
    float side[3]{hi[0]-lo[0],hi[1]-lo[1],hi[2]-lo[2]};
    std::sort(side,side+3,std::greater<float>());
    const float area=side[0]*side[1];
    if(!std::isfinite(area)) return -1;
    return 1.1f*(factor ? float(rs_[D3DRS_TEXTUREFACTOR]>>24)/255 : 1.f)*(corners ? corner_alpha : 1.f)*(std::min)(area,100.f);
}
// One draw of such an element into the world picture (Device::prepare).
void effect_light_note(UINT primitives) {
    if(!effect_light_kind_ || !rs_[D3DRS_ALPHABLENDENABLE] || rs_[D3DRS_DESTBLEND]!=D3DBLEND_ONE || !tex_[0] || glow_view_frame_!=r_.frame) return;
    using namespace DirectX;
    XMVECTOR det;
    const XMMATRIX back=XMMatrixInverse(&det,XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&glow_view_)));
    if(effect_lights_frame_!=r_.frame) {
        effect_lights_frame_=r_.frame; effect_lights_.clear();
        XMFLOAT3 eye; XMStoreFloat3(&eye,XMVector3TransformCoord(XMVectorZero(),back));
        effect_lights_eye_[0]=eye.x; effect_lights_eye_[1]=eye.y; effect_lights_eye_[2]=eye.z;
    }
    // Where the draw's own origin lands: through its world and view matrices into the camera's space, then by this
    // frame's main camera back into the world (the game places some effects in the camera's space with a plain view).
    const XMMATRIX world=XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&xf_[10])),view=XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&xf_[0]));
    const XMVECTOR seen=XMVector3TransformCoord(XMVectorZero(),world*view);
    if(!(XMVectorGetX(XMVector3LengthSq(seen))>0.25f)) return;   // (at the eye itself: a draw whose corners carry their own places)
    XMFLOAT3 at; XMStoreFloat3(&at,XMVector3TransformCoord(seen,back));
    if(!std::isfinite(at.x+at.y+at.z)) return;
    float colour[3],amount,corner_alpha;
    if(!effect_draw_colour(colour,amount,corner_alpha)) return;
    amount*=(std::min)(float(primitives),64.f)/8;   // (a burst of many sprites counts for more than one card)
    float mid[3]{at.x,at.y,at.z};
    amount=(std::max)(amount,effect_light_cover(world*view*back,corner_alpha,mid));   // (whichever is more)
    at={mid[0],mid[1],mid[2]};   // (the draw counts where it draws, not at its origin)
    if(!(colour[0]+colour[1]+colour[2]>0.02f) || !(amount>0)) return;
    ++effect_light_draws_;
    const float where[3]{at.x,at.y,at.z};
    effect_light_add(effect_lights_,where,colour,amount,effect_light_kind_,effect_light_source_,effect_lights_eye_,effect_lights_most(),
                     effect_light_actors_);
}
// One draw of a glowing crystal's picture into the world picture (Device::prepare): its colour into its kind's
// (crystal_kind_colours_), until the kind is well known.
void effect_crystal_note(UINT primitives) {
    const auto &flames=scenery_->registry.lamps->flames();
    if(size_t(effect_crystal_)>=flames.size()) return;
    const LampFlame &f=flames[size_t(effect_crystal_)];
    auto &kind=crystal_kind_colours_[uint64_t(f.shown)|(uint64_t(f.sheet)<<32)];
    if(kind[3]>=200.f) return;   // (well known: no more to learn)
    float colour[3],amount,corner_alpha;
    if(!effect_draw_colour(colour,amount,corner_alpha)) return;
    amount*=(std::min)(float(primitives),64.f)/8;
    if(!(colour[0]+colour[1]+colour[2]>0.02f) || !(amount>0)) return;
    for(int i=0;i<3;++i) kind[i]+=colour[i]*amount;
    if((kind[3]+=amount)>=200.f) {
        const float most=(std::max)(kind[0],(std::max)(kind[1],kind[2]));
        char shown[5]; for(unsigned i=0;i<4;++i) { const char c=char((f.shown>>(8*i))&255); shown[i]=c>=32 && c<=126 ? c : '?'; } shown[4]=0;
        log("native: lamps you see: crystals showing %s (%s) are drawn in colour (%.2f %.2f %.2f): their light's",shown,f.sheet ? "sheet" : "picture",
            kind[0]/most,kind[1]/most,kind[2]/most);
    }
}
// The colour one effect draw adds: its texture's mean (weighed by its alpha) times the game's colour factor where a stage
// reads it, and its corners' own colours; `amount` its opacity from those, `corner_alpha` its corners' alone. False: no
// texture.
bool effect_draw_colour(float colour[3],float &amount,float &corner_alpha) {
    if(!tex_[0] || tex_[0]->GetType()!=D3DRTYPE_TEXTURE) return false;
    const uint32_t mean=texture_colour(static_cast<Texture8 *>(tex_[0])->img,true,0x808080);
    colour[0]=float((mean>>16)&255)/255; colour[1]=float((mean>>8)&255)/255; colour[2]=float(mean&255)/255;
    amount=1; corner_alpha=1;
    bool factor=false;
    for(unsigned s=0;s<2;++s) for(const auto arg:{D3DTSS_COLORARG1,D3DTSS_COLORARG2}) factor=factor || (tss_[s][arg]&D3DTA_SELECTMASK)==D3DTA_TFACTOR;
    if(factor) {
        const DWORD f=rs_[D3DRS_TEXTUREFACTOR];
        colour[0]*=float((f>>16)&255)/255; colour[1]*=float((f>>8)&255)/255; colour[2]*=float(f&255)/255; amount=float(f>>24)/255;
    }
    // The corners' own colours (a fixed-function draw with a diffuse colour: after the position, the normal and the
    // point size), up to 32 of them, evenly spread.
    if(effect_light_vertices_ && effect_light_vertex_count_ && !(vs_&0x80000000) && (vs_&D3DFVF_DIFFUSE)) {
        UINT at_colour=0;
        switch(vs_&D3DFVF_POSITION_MASK) {
        case D3DFVF_XYZ: at_colour=12; break;
        case D3DFVF_XYZRHW: case D3DFVF_XYZB1: at_colour=16; break;
        case D3DFVF_XYZB2: at_colour=20; break;
        case D3DFVF_XYZB3: at_colour=24; break;
        case D3DFVF_XYZB4: at_colour=28; break;
        case D3DFVF_XYZB5: at_colour=32; break;
        }
        if(vs_&D3DFVF_NORMAL) at_colour+=12;
        if(vs_&D3DFVF_PSIZE) at_colour+=4;
        if(at_colour && at_colour+4<=effect_light_stride_) {
            const UINT step=(std::max)(1u,effect_light_vertex_count_/32);
            float sum[4]{}; UINT n=0;
            for(UINT v=0;v<effect_light_vertex_count_;v+=step,++n) {
                DWORD c; effect_light_corner(v,at_colour,&c,4);
                sum[0]+=float((c>>16)&255); sum[1]+=float((c>>8)&255); sum[2]+=float(c&255); sum[3]+=float(c>>24);
            }
            if(n) { for(int i=0;i<3;++i) colour[i]*=sum[i]/(255*n); corner_alpha=sum[3]/(255*n); amount*=corner_alpha; }
        }
    }
    return true;
}
// Into the hand-off's lamps, after the lamps and torches, the nearest the camera first (where the lamps leave too little
// room): each as a spell's light (kind 3: a ball of light on the characters within it, look_lamps.hlsli's spell_ball),
// a weapon's glow as a light of our own (kind 2: its point is inside its wielder, and a ball lit the wielder whole in the
// glow's colour, Ukonvasara's a solid red: it lights what is around them), its colour kept and its strength by what was drawn there (1 at the most), times its dial (a weapon's glow:
// its group's: effect_group_dial); its light reaches `spell_reach` units. A job emote's light gives a surface at most half
// its colour (Slot::lamp_peak), kept a unit over its character's feet (effect_lights_own): a unit over the floor it lit the
// floor under the character at its full colour, Monk's a solid gold, Rune Fencer's pure white (issue 221); what is
// farther away, lit at less than that, is lit as before.
// A's fork: Spell Light Fade (LookOptions::spell_fade). While an effect shows, its light is the frame's own, exactly as
// above (its flicker kept). Each frame's lights are remembered; one with no light of this frame within kSpellGlowMatch
// units fades from its last strength, to 5 % in spell_fade seconds, dropped below kSpellGlowLeast, and handed over after
// this frame's lights, with no body of its own (its effect is gone). Kept lights count against max_lamps like the rest.
static constexpr float kSpellGlowMatch = 3.f;      // units: a light this near a kept one is the same light (moved)
static constexpr float kSpellGlowLeast = 0.01f;    // a kept light dimmer than this (its brightest colour) is dropped
static constexpr size_t kSpellGlowMost = 64;       // at most this many kept lights
struct SpellGlow { float at[3], colour[3]; uint32_t bits; uint8_t peak; bool seen; };
std::vector<SpellGlow> spell_glow_;
double light_clock_=-1; float light_dt_=0.f;       // seconds since the last slot (at most 0.25), for the fades
void light_clock_tick() {
    const double now=std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    light_dt_=light_clock_<0 ? 0.f : float((std::min)(0.25,now-light_clock_));
    light_clock_=now;
}
void effect_lights_slot(look::Slot &slot) {
    light_clock_tick();
    effect_lamp_lights_.clear();
    const bool lamps=slot.lamp_gain>0 || slot.lamp_direct>0;
    const float fade=look_used_.spell_fade;
    if(!lamps || !effect_lights_wanted() || !(fade>0)) spell_glow_.clear();
    if(!lamps || !effect_lights_wanted()) return;
    for(auto &g:spell_glow_) g.seen=false;
    uint32_t added=0,glows=0;
    const bool fresh=effect_lights_frame_==r_.frame && !effect_lights_.empty();
    if(fresh) {
    std::sort(effect_lights_.begin(),effect_lights_.end(),[this](const EffectLight &a,const EffectLight &b) {
        return effect_light_distance2(a,effect_lights_eye_)<effect_light_distance2(b,effect_lights_eye_);
    });
    for(const auto &l:effect_lights_) {
        if(slot.lamp_count>=look::max_lamps) break;
        const float most=(std::max)(l.colour[0],(std::max)(l.colour[1],l.colour[2]));
        const float dial=effect_group_dial(l.kind);
        if(!(most>0) || !(dial>0)) continue;
        // (3 at the census's median weight, 11; the square root, from a quarter to two and a half times that)
        const float power=3.f*dial*std::clamp(std::sqrt(l.weight/11.f),.25f,2.5f)/most;
        glows+=l.source!=0;
        const uint32_t i=slot.lamp_count++;
        slot.lamp[i]={{l.at[0],l.at[1],l.at[2]},look_used_.spell_reach,{l.colour[0]*power,l.colour[1]*power,l.colour[2]*power},0.3f};
        if(l.kind==EffectEmotes) slot.lamp_peak[i]=128;   // (half)
        const uint32_t bits=l.source ? 2u : 3u;
        slot.lamp_kinds[i/16]|=bits<<(2*(i%16));
        if(l.actors[0] || l.actors[1]) effect_lamp_lights_.push_back({i,uint32_t(&l-effect_lights_.data())});
        ++added;
        if(fade>0) {   // (A's fork) remembered: the kept light it continues, else a new one
            const SpellGlow now{{l.at[0],l.at[1],l.at[2]},{l.colour[0]*power,l.colour[1]*power,l.colour[2]*power},bits,
                                uint8_t(l.kind==EffectEmotes ? 128 : 0),true};
            SpellGlow *same=nullptr; float nearest=kSpellGlowMatch*kSpellGlowMatch;
            for(auto &g:spell_glow_) {
                if(g.seen) continue;
                const float dx=g.at[0]-now.at[0],dy=g.at[1]-now.at[1],dz=g.at[2]-now.at[2],d=dx*dx+dy*dy+dz*dz;
                if(d<nearest) nearest=d,same=&g;
            }
            if(same) *same=now;
            else if(spell_glow_.size()<kSpellGlowMost) spell_glow_.push_back(now);
        }
    }
    }
    if(fade>0) {   // (A's fork) the lights whose effect is gone, fading
        const float keep=std::exp(-3.f*light_dt_/fade);   // (to 5 % in `fade` seconds)
        for(auto &g:spell_glow_) if(!g.seen) for(float &c:g.colour) c*=keep;
        spell_glow_.erase(std::remove_if(spell_glow_.begin(),spell_glow_.end(),[](const SpellGlow &g) {
            return (std::max)(g.colour[0],(std::max)(g.colour[1],g.colour[2]))<kSpellGlowLeast; }),spell_glow_.end());
        for(const auto &g:spell_glow_) {
            if(g.seen) continue;
            if(slot.lamp_count>=look::max_lamps) break;
            const uint32_t i=slot.lamp_count++;
            slot.lamp[i]={{g.at[0],g.at[1],g.at[2]},look_used_.spell_reach,{g.colour[0],g.colour[1],g.colour[2]},0.3f};
            if(g.peak) slot.lamp_peak[i]=g.peak;
            slot.lamp_kinds[i/16]|=g.bits<<(2*(i%16));
            ++added;
        }
    }
    if(added>effect_light_most_ && added>=8)   // a new most (from 8 up), to see how full a busy frame gets
        log("native: effect light: frame %llu: %u lights, the most yet (of at most %zu), from %u draws",
            static_cast<unsigned long long>(r_.frame),added,effect_lights_most(),effect_light_draws_);
    effect_light_most_=(std::max)(effect_light_most_,added);
    if (fresh && added && effect_light_said_<24) {   // the first few, for a look at what it found
        const auto &l=effect_lights_.front();
        ++effect_light_said_;
        log("native: effect light: frame %llu: %u lights (%u weapon glows) from %u draws; the nearest: kind %u at (%.2f %.2f %.2f), colour (%.2f %.2f %.2f), weight %.2f",
            static_cast<unsigned long long>(r_.frame),added,glows,effect_light_draws_,l.kind,l.at[0],l.at[1],l.at[2],l.colour[0],l.colour[1],l.colour[2],l.weight);
    }
    effect_light_draws_=0;
}
// Which body lets each effect's light through (Slot::lamp_own), once this frame's bodies are listed: of its caster's and
// target's, the one standing nearest the light, which sits inside it (the middle of what it draws: a spell on its
// target, a glow in its wielder). Blocking it, that body threw its own shadow on the ground and walls round it; every
// other character's body still blocks it. A job emote's light stays at least a unit over where that body stands (+y is
// down): Rune Fencer's circle put the middle of what it draws on the floor, which it lit on one side of a hard line.
std::vector<std::pair<uint32_t,uint32_t>> effect_lamp_lights_;   // this frame's: (lamp, light in effect_lights_)
void effect_lights_own(look::Slot &slot) {
    if(effect_lights_frame_!=r_.frame) return;
    const auto &cast=sun_body_pool_.cast();
    const size_t bodies=(std::min)(cast.size(),size_t(slot.bodies));
    uint32_t owned=0,glows=0,glows_owned=0;
    for(const auto &[lamp,light]:effect_lamp_lights_) {
        if(lamp>=slot.lamp_count || light>=effect_lights_.size()) continue;
        const auto &l=effect_lights_[light];
        float nearest=1e30f,stands=0;
        for(size_t b=0;b<bodies;++b) {
            if(!cast[b].actor || (cast[b].actor!=l.actors[0] && cast[b].actor!=l.actors[1])) continue;
            const float dx=cast[b].at.x-l.at[0],dy=cast[b].at.y-l.at[1],dz=cast[b].at.z-l.at[2],d2=dx*dx+dy*dy+dz*dz;
            if(d2<nearest) nearest=d2,slot.lamp_own[lamp]=uint8_t(b),stands=cast[b].at.y;
        }
        if(l.kind==EffectEmotes && nearest<1e30f) slot.lamp[lamp].at[1]=(std::min)(slot.lamp[lamp].at[1],stands-1.f);
        owned+=nearest<1e30f; glows+=l.source!=0; glows_owned+=l.source && nearest<1e30f;
    }
    if(!effect_lamp_lights_.empty() && effect_own_said_<24 && r_.frame-effect_own_said_at_>=60) {   // (a few, a second apart)
        ++effect_own_said_; effect_own_said_at_=r_.frame;
        log("native: effect light: frame %llu: %u of %zu lights pass their own character's body (%u of %u weapon glows), of %zu bodies",
            static_cast<unsigned long long>(r_.frame),owned,effect_lamp_lights_.size(),glows_owned,glows,bodies);
    }
}
uint32_t effect_own_said_=0; uint64_t effect_own_said_at_=0;

// A's fork: where your own character stands (its body's origin: its feet), from the characters XIris draws, by the server
// id the renderer names your character with (player_id_); false when it is not among them (in a cutscene, say). The light
// the game points at its characters (light_centre_) follows your target instead, so it cannot say where you are.
// Its origin is the entity's logical position (scene_registry.cpp's observe_body); a mount has its own id (the mount bit
// set), so only the rider matches. (Test 2 asked for SceneStatus::Current and a shown character, and never found yours,
// cause Unknown; now only the id and a known position. self_missed says once why, if it still fails.)
// Test 3 (Live): player_id_ also takes the player character you target (its handles name the target), so the lights
// followed a targeted player. First, then: who the Windower add-on says you are (look_who), by its own index.
bool self_at(DirectX::XMFLOAT3 &at) const {
    uint32_t self=0,self_index=0,target=0,target_index=0;
    if (look_who(self,self_index,target,target_index)) return entity_feet(self_index,self,at);
    // (else upstream's own reader of your character: the control handle, kept by your server id)
    if (!environment_installed_ || environment_.local_index()==UINT32_MAX) return false;
    return entity_feet(environment_.local_index(),environment_.local_id(),at);
}
bool self_missed_said_=false;
void self_missed() {   // once: why your character was not found (for A's log)
    if (self_missed_said_) return;
    self_missed_said_=true;
    size_t characters=0, same=0; int status=-1, hidden=-1; uint64_t moved=0;
    if (scenery_) for (const auto &[key,o]:scenery_->registry.actor_objects) {
        if (!o) continue;
        ++characters;
        if ((o->entity_id&0x3fffffff)==environment_.local_id()) ++same, status=int(o->status), hidden=o->hidden, moved=o->transform_frame;
    }
    log("native: personal light: your character not found among XIris's characters (your id 0x%x, %zu characters, %zu with your id: status %d hidden %d position frame %llu)",
        environment_.local_id(),characters,same,status,hidden,static_cast<unsigned long long>(moved));
}
// A's fork: the game draws no sky here, or has not for kDarkAfter seconds: a dungeon, a cave or an indoor zone, even one
// whose light still follows the sun's arc (Palborough Mines). Counted in frames of the slot, about 60 a second.
static constexpr uint64_t kDarkAfter = 120;   // frames without the sky dome before a place counts as dark
bool sky_unseen() const { return sky_rings_frame_==UINT64_MAX || r_.frame>sky_rings_frame_+kDarkAfter; }
static void put_light(look::Slot &slot, const DirectX::XMFLOAT3 &at, float reach, const float *colour, float power, float size) {
    if (slot.lamp_count>=look::max_lamps) return;
    const uint32_t i=slot.lamp_count++;
    slot.lamp[i]={{at.x,at.y,at.z},reach,{colour[0]*power,colour[1]*power,colour[2]*power},size};
    slot.lamp_kinds[i/16]|=3u<<(2*(i%16));   // (as a spell's light: a character inside its ball takes it whichever way it faces)
}
// A's fork: a light of your own (LookOptions::personal). A small lamp over your character's feet (self_at; where XIris
// does not draw your character, the game's character-light point while it is yours, never the eye), handed over with
// the frame's lamps after the spells' lights, so it shadows and lights the light meters as they do. Its strength eases
// in and out (kPersonalEase of the way a frame) at zoning, switching and dusk alike. At night: by the share darker nights
// use (look_night_share: none 07:00 to 17:00, all 20:00 to 04:00), whatever Night Darkness is set to. Dark zones: no sun
// or moon, or no sky drawn (sky_unseen).
static constexpr float kPersonalEase = 0.06f;   // share of the way to its new strength each frame (about half a second at 60 FPS)
static constexpr float kPersonalSize = 0.3f;    // its width in units, as a spell's light (soft shadow edges)
static constexpr double kFlickerSpeeds[3] = {7.3, 13.1, 23.7};   // radians a second of the flicker's three waves
float personal_gain_=0.f;                       // its strength now, 0 to 1, eased
bool personal_said_=false;
void personal_light_slot(look::Slot &slot) {
    const bool lamps=slot.lamp_gain>0 || slot.lamp_direct>0;
    DirectX::XMFLOAT3 feet{};
    const bool self=self_at(feet);
    if (!self && look_used_.personal) self_missed();
    if (!self && light_centre_player_) feet=light_centre_;
    const bool placed=self || light_centre_player_;
    float want=0.f;
    if (look_used_.personal && lamps && placed) {
        const float night=night_clock_>=0 ? look_night_share(float(night_clock_%5184000)/3600.f) : 0.f;
        const bool dark=!sun_celestial_ || sky_unseen() || cave_share_>0.5f;   // (upstream's cave marker: Palborough Mines, Fei'Yin)
        want=look_used_.personal_when==0 ? 1.f : look_used_.personal_when==1 && dark ? 1.f : night;
    }
    personal_gain_+=(want-personal_gain_)*kPersonalEase;
    if (want==0.f && personal_gain_<0.002f) personal_gain_=0.f;
    if (personal_gain_<=0.f || !lamps || !placed) return;
    const float *colour=kPersonalColours[look_used_.personal_colour<PersonalColours ? look_used_.personal_colour : 0];
    // (facing: eased in target_light_slot each frame, which runs after this one: last frame's here)
    const bool faced=self && facing_ok_;
    const float face=facing_self_;
    if (self) facing_learn(feet);
    const DirectX::XMFLOAT3 at=light_place({feet.x,feet.y-look_used_.personal_height,feet.z},look_used_.personal_toward,
                                           look_used_.personal_place,faced,face);   // (+y is down)
    // Flicker (personal_flicker 0 to 1): the strength wavers as a flame does, by three slow waves of unrelated speeds
    // (kFlickerSpeeds, a second's turns), down by at most the flicker's share; never up, so the set strength is the most.
    float flicker=1.f;
    if (look_used_.personal_flicker>0) {
        const double t=light_clock_;
        const float wave=0.5f+0.5f*float(std::sin(t*kFlickerSpeeds[0])*0.5+std::sin(t*kFlickerSpeeds[1]+1.3)*0.3+std::sin(t*kFlickerSpeeds[2]+2.1)*0.2);
        flicker=1.f-look_used_.personal_flicker*0.45f*wave;
    }
    put_light(slot,at,look_used_.personal_reach,colour,3.f*look_used_.personal_strength*personal_gain_*flicker,kPersonalSize);   // (3: a spell's)
    if (!personal_said_) {
        personal_said_=true;
        log("native: personal light: lit from frame %llu at (%.2f %.2f %.2f) over %s, strength %.2f, reach %.1f, colour %u, when %u",
            static_cast<unsigned long long>(r_.frame),at.x,at.y,at.z,self ? "your character" : "the game's character light point",
            look_used_.personal_strength,look_used_.personal_reach,look_used_.personal_colour,look_used_.personal_when);
    }
}

// A's fork: a light at your target's feet (LookOptions::target). The game's character-light point (light_centre_) follows
// the target you select and comes back to you when there is none, so while it is more than kTargetApart units from your
// own feet it is your target. To a new target (kTargetJump units or more away) the light either fades out, moves and fades
// in again (kTargetEase a frame), or glides over (kTargetGlide of the way a frame); a target walking about it simply
// follows.
static constexpr float kTargetApart = 1.5f;    // units between the point and your feet for it to count as a target
static constexpr float kTargetJump = 3.f;      // units: a move this far in one go is a new target
static constexpr float kTargetEase = 0.15f;    // share of the way to its new strength a frame (about a fifth of a second)
static constexpr float kTargetGlide = 0.12f;   // share of the way to the new target a frame when gliding
static constexpr float kTargetSize = 0.3f;     // its width in units
static constexpr double kTargetAhead = 0.6;    // seconds the light may lead the add-on's word toward the game's point
float target_gain_=0.f;
DirectX::XMFLOAT3 target_centre_{};
bool target_centre_seen_=false;
double target_ahead_until_=0;
DirectX::XMFLOAT3 target_at_{};
bool target_said_=false;
void target_light_slot(look::Slot &slot) {
    const bool lamps=slot.lamp_gain>0 || slot.lamp_direct>0;
    DirectX::XMFLOAT3 feet{};
    const bool self=self_at(feet);
    const auto d2=[](const DirectX::XMFLOAT3 &a,const DirectX::XMFLOAT3 &b) {
        const float x=a.x-b.x,y=a.y-b.y,z=a.z-b.z; return x*x+y*y+z*z; };
    // The target: as the Windower add-on says (any target, you included, however near), else the game's character-light
    // point while it is away from you (Ashita, or an add-on from before).
    DirectX::XMFLOAT3 there=light_centre_;
    uint32_t who_self=0,who_index=0,who_target=0,who_target_index=0;
    const bool told=look_who(who_self,who_index,who_target,who_target_index);
    float face_self=0,face=0;   // (A's fork: facings, eased once a frame here; the personal light reads facing_self_)
    facing_ok_=facing_now(face_self,face,who_target);
    // The add-on's word comes a tenth to a third of a second after a new target; the game's character-light point jumps
    // there at once. So a jump of that point away from you starts the light toward it for up to kTargetAhead seconds,
    // until the add-on names a target there (or another), which it then follows. (Test 4, Live: the glide had grown slow.)
    if (light_centre_player_) {
        if (target_centre_seen_ && d2(light_centre_,target_centre_)>kTargetJump*kTargetJump && (!self || d2(light_centre_,feet)>kTargetApart*kTargetApart))
            target_ahead_until_=light_clock_+kTargetAhead;
        target_centre_=light_centre_, target_centre_seen_=true;
    }
    bool targeted=told ? who_target && entity_feet(who_target_index,who_target,there)
                       : self && light_centre_player_ && d2(light_centre_,feet)>kTargetApart*kTargetApart;
    if (told && light_clock_<target_ahead_until_) {
        if (!targeted || d2(there,light_centre_)>kTargetJump*kTargetJump) there=light_centre_, targeted=true;
        else target_ahead_until_=0;   // (the add-on has caught up)
    }
    float want=look_used_.target && lamps && targeted ? 1.f : 0.f;
    if (targeted) {
        const bool jump=d2(there,target_at_)>kTargetJump*kTargetJump;
        if (target_gain_<=0.f) target_at_=there;   // (unlit: start where the target is)
        else if (look_used_.target_glide) {
            const float glide=look_used_.target_glide_speed;
            target_at_.x+=(there.x-target_at_.x)*glide;
            target_at_.y+=(there.y-target_at_.y)*glide;
            target_at_.z+=(there.z-target_at_.z)*glide;
        } else if (jump) want=0.f;   // (fade out where it is; once out it starts again at the new target)
        else target_at_=there;
    }
    target_gain_+=(want-target_gain_)*kTargetEase;
    if (want==0.f && target_gain_<0.01f) target_gain_=0.f;
    if (target_gain_<=0.f || !lamps) return;
    const float *colour=kPersonalColours[look_used_.target_colour<PersonalColours ? look_used_.target_colour : 0];
    // (facing: the target's own, or yours with the add-on's lead light ahead of its word; snaps with a new target)
    const bool faced=facing_ok_ && who_target!=0;
    const DirectX::XMFLOAT3 at=light_place({target_at_.x,target_at_.y-look_used_.target_height,target_at_.z},
                                           look_used_.target_toward,look_used_.target_place,faced,face);
    put_light(slot,at,look_used_.target_reach,colour,3.f*look_used_.target_strength*target_gain_,kTargetSize);
    // A's fork: the Target Body Light: a second light at the same target (its own height, place and strength), to light
    // the body while the first lights the ground round its feet. Fades and glides with the first.
    if (look_used_.target2 && look_used_.target2_strength>0) {
        const DirectX::XMFLOAT3 body=light_place({target_at_.x,target_at_.y-look_used_.target2_height,target_at_.z},
                                                 look_used_.target2_toward,look_used_.target2_place,faced,face);
        put_light(slot,body,look_used_.target2_reach,colour,3.f*look_used_.target2_strength*target_gain_,kTargetSize);
    }
    if (!target_said_) {
        target_said_=true;
        log("native: target light: lit from frame %llu at (%.2f %.2f %.2f), your feet at (%.2f %.2f %.2f), strength %.2f, reach %.1f, colour %u, %s",
            static_cast<unsigned long long>(r_.frame),at.x,at.y,at.z,feet.x,feet.y,feet.z,look_used_.target_strength,
            look_used_.target_reach,look_used_.target_colour,look_used_.target_glide ? "gliding" : "fading");
    }
}
