// Light from the game's effects: a spell, a job ability, a weapon skill, a monster's or a pet's move lights what is
// around it, in the frame it shows. The game lights nothing from its effects; this is our own.
//
// Which effects: by what the effect is in the game, never by how it looks. Every element the game draws names its
// generator (a handle at +0xfc); a running copy of a generator (CMoGeneratorClone) keeps its owner at +0x64; for
// everything an action starts the owner is the action's script (CMoSchedularTask), whose status (+0x90) names the
// action's record (+0x0c), whose kind is at +0x0c: 1 melee, 2 ranged, 3 weapon skill, 4 magic, 5 item, 6 job ability,
// 11 monster move, 13 pet ability. Footsteps, weather, scenery, glows and mounts have no such owner. (Worked out on the
// local client: effect light by FFXI's own effect categories. The
// classes are found by their names in the client, each step unique; without them no effect gives light.)
// Kinds that give light: weapon skills, magic, job abilities, monsters' moves and pets' abilities; melee swings, ranged
// shots and items do not (an earlier RTX Remix setup's defaults).
// An element the game paints onto the zone's ground gives none (Stone's glow, Raise's circle, 61 animations of the census
// of December 5, 2026): one class of element also draws the floor's collision triangles round it again, with
// its picture, each floor piece from that piece's own place. Counted as pieces of the spell they lit rubble, steps and
// walls well outside it, in pale light at the top strength (Stone in Fei'Yin). The glow stays as the game paints it.
//
// Where and how bright: each glowing draw of such an element (added to the picture: destination blend ONE, with a
// texture) counts at the middle of what it draws in the world (its origin where its corners are not in memory), in its texture's mean colour times the game's colour factor
// and its corners' own colours (where the game's effects carry their hue). Draws within 1.5 units become one light, where
// they were drawn: the effect lights from its source, on every body's size. A light's strength follows the square root
// of what was drawn there, a median spell as strong as before (the spell census of December 5, 2026: the drawn weight
// follows how bright an effect looks). It is handed over with the frame's lamps and torches, so it shadows as they
// do. What a draw adds to that strength: its opacity times its triangles (a burst of many sprites
// more than one card) or how much it covers (effect_light_cover), whichever is more, so an effect of a few large pieces
// (Aero, Water: a twentieth of Fire's light by triangles alone) lights too, and one of many small sparks (Fire, Bio)
// keeps its light.
struct EffectLightTables { uintptr_t clone=0, task=0, ground=0; };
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
// The action kind behind an element (above), 0: none, or anything unreadable (effect objects can end while their pieces
// fade: every read is guarded).
static uint32_t effect_action_kind(uintptr_t element) {
    if(!effect_light_tables.clone) return 0;
    __try {
        const auto handle=*reinterpret_cast<const uintptr_t *>(element+0xfc);
        const auto generator=handle ? *reinterpret_cast<const uintptr_t *>(handle) : 0;
        if(!generator || *reinterpret_cast<const uintptr_t *>(generator)!=effect_light_tables.clone) return 0;
        const auto owner=*reinterpret_cast<const uintptr_t *>(generator+0x64);
        if(!owner || *reinterpret_cast<const uintptr_t *>(owner)!=effect_light_tables.task) return 0;
        const auto status=*reinterpret_cast<const uintptr_t *>(owner+0x90);
        const auto record=status ? *reinterpret_cast<const uintptr_t *>(status+0x0c) : 0;
        return record ? *reinterpret_cast<const uint32_t *>(record+0x0c) : 0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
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
static bool effect_kind_lights(uint32_t kind) { return kind==3 || kind==4 || kind==6 || kind==11 || kind==13; }

struct EffectLight { float at[3]{},colour[3]{},weight=0; uint32_t kind=0; };
std::vector<EffectLight> effect_lights_;          // this frame's, merged
uint64_t effect_lights_frame_=UINT64_MAX;
uint32_t effect_light_kind_=0;                    // the action kind of the element being drawn, where it gives light
int32_t effect_crystal_=-1;                       // the zone's glowing crystal whose picture is being drawn (its flame), -1: none
// What each kind of glowing crystal (what its pictures show, sheet or flat: as look_lamps_frame's kind_of) looks like as
// the game draws it: its draws' colours, weighed (effect_crystal_note), and their weight. For this zone (sun_epoch_).
std::unordered_map<uint64_t,std::array<float,4>> crystal_kind_colours_;
std::unordered_map<const void *,uint32_t> effect_light_colours_;   // each effect texture's mean colour (0xRRGGBB), by its picture
uint32_t effect_light_said_=0,effect_light_draws_=0,effect_light_most_=0;
// The draw's own corners, where the caller has them in memory (a draw from memory, or from a buffer we keep a copy of):
// set around prepare() by the draw calls while such an element draws.
const uint8_t *effect_light_vertices_=nullptr; UINT effect_light_stride_=0,effect_light_vertex_count_=0;
void effect_light_corners(const void *data,UINT stride,UINT count) {
    effect_light_vertices_=effect_light_kind_ || effect_crystal_>=0 || effect_flame_>=0 ? static_cast<const uint8_t *>(data) : nullptr; effect_light_stride_=stride; effect_light_vertex_count_=count;
}
// ... from stream 0's buffer, `first` corners in.
void effect_light_corners_stream(UINT first,UINT count) {
    effect_light_vertices_=nullptr;
    if((!effect_light_kind_ && effect_crystal_<0 && effect_flame_<0) || !streams_[0].vb || !streams_[0].stride) return;
    const auto &b=streams_[0].vb->buf;
    const uint8_t *bytes=b.dynamic ? b.slice.cpu : (b.shadow.empty() ? nullptr : b.shadow.data());
    const UINT64 from=UINT64(first)*streams_[0].stride;
    if(!bytes || from>=b.size) return;
    effect_light_corners(bytes+from,streams_[0].stride,UINT((std::min)(UINT64(count),(b.size-from)/streams_[0].stride)));
}
bool effect_lights_wanted() const { return look_used_.spell_light>0.f && look_used_.lamps_own && effect_light_tables.clone; }
// From the game's element dispatch: the element about to draw (its kind kept while it draws), and after it.
uint32_t effect_light_enter(uintptr_t element) {
    const uint32_t prior=effect_light_kind_;
    const uint32_t kind=effect_lights_wanted() ? effect_action_kind(element) : 0;
    effect_light_kind_=effect_kind_lights(kind) && !effect_ground_painted(element) ? kind : 0;
    return prior;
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
        XMFLOAT3 p; memcpy(&p,effect_light_vertices_+size_t(v)*effect_light_stride_,12);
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
        XMFLOAT3 p; memcpy(&p,effect_light_vertices_+size_t(v)*effect_light_stride_,12);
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
    if(effect_lights_frame_!=r_.frame) { effect_lights_frame_=r_.frame; effect_lights_.clear(); }
    using namespace DirectX;
    // Where the draw's own origin lands: through its world and view matrices into the camera's space, then by this
    // frame's main camera back into the world (the game places some effects in the camera's space with a plain view).
    const XMMATRIX world=XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&xf_[10])),view=XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&xf_[0]));
    const XMVECTOR seen=XMVector3TransformCoord(XMVectorZero(),world*view);
    if(!(XMVectorGetX(XMVector3LengthSq(seen))>0.25f)) return;   // (at the eye itself: a draw whose corners carry their own places)
    XMVECTOR det;
    const XMMATRIX back=XMMatrixInverse(&det,XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&glow_view_)));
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
    for(auto &l:effect_lights_) {   // within 1.5 units of one already there: the same light
        const float dx=l.at[0]-at.x,dy=l.at[1]-at.y,dz=l.at[2]-at.z;
        if(dx*dx+dy*dy+dz*dz>1.5f*1.5f) continue;
        const float w=l.weight+amount;
        l.at[0]=(l.at[0]*l.weight+at.x*amount)/w; l.at[1]=(l.at[1]*l.weight+at.y*amount)/w; l.at[2]=(l.at[2]*l.weight+at.z*amount)/w;
        for(int i=0;i<3;++i) l.colour[i]+=colour[i]*amount;
        l.weight=w;
        return;
    }
    if(effect_lights_.size()>=64) return;
    EffectLight l; l.at[0]=at.x; l.at[1]=at.y; l.at[2]=at.z; l.weight=amount; l.kind=effect_light_kind_;
    for(int i=0;i<3;++i) l.colour[i]=colour[i]*amount;
    effect_lights_.push_back(l);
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
    auto &image=static_cast<Texture8 *>(tex_[0])->img;
    uint32_t mean=0x808080;
    if(const auto known=effect_light_colours_.find(image.res); known!=effect_light_colours_.end()) mean=known->second;
    else {
        UINT level=0;
        while(level+1<image.levels && (std::min)(image.level_width(level+1),image.level_height(level+1))>=16) ++level;
        const UINT sub=image.sub(0,level);
        if(sub<image.shadow.size())
            mean=rt_texture_colour(uint32_t(image.format),image.shadow[sub].data(),image.shadow[sub].size(),image.level_width(level),image.level_height(level),true);
        if(effect_light_colours_.size()>4096) effect_light_colours_.clear();
        effect_light_colours_.emplace(image.res,mean);
    }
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
                DWORD c; memcpy(&c,effect_light_vertices_+size_t(v)*effect_light_stride_+at_colour,4);
                sum[0]+=float((c>>16)&255); sum[1]+=float((c>>8)&255); sum[2]+=float(c&255); sum[3]+=float(c>>24);
            }
            if(n) { for(int i=0;i<3;++i) colour[i]*=sum[i]/(255*n); corner_alpha=sum[3]/(255*n); amount*=corner_alpha; }
        }
    }
    return true;
}
// Into the hand-off's lamps, after the lamps and torches: each as a spell's light (kind 3: a ball of light on the
// characters within it, look_lamps.hlsli's spell_ball), its colour kept and its strength by what was drawn there (1 at
// the most), times the dial; its light reaches `spell_reach` units.
// The frame's spell lights into the slot, after the lamps. A's fork: with Spell Light Fade (LookOptions::spell_fade) each
// light is kept a moment after its effect is gone and fades out, instead of stopping at once. While its effect shows, a
// light is exactly the frame's own (its flicker kept); a light this frame within kSpellGlowMatch units of one kept from
// before is that light, moved. One with no light near it this frame fades from its last strength, to 5 % by spell_fade
// seconds, and is dropped below kSpellGlowLeast. Kept lights count against max_lamps like the rest.
static constexpr float kSpellGlowMatch = 3.f;      // units: a light this near a kept one is the same light (moved)
static constexpr float kSpellGlowLeast = 0.01f;    // a kept light dimmer than this (its brightest colour) is dropped
static constexpr size_t kSpellGlowMost = 64;       // at most this many kept lights
struct SpellGlow { float at[3], colour[3]; bool seen; };
std::vector<SpellGlow> spell_glow_;
double light_clock_=-1; float light_dt_=0.f;       // seconds since the last slot (at most 0.25), for the fades
void light_clock_tick() {
    const double now=std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    light_dt_=light_clock_<0 ? 0.f : float((std::min)(0.25,now-light_clock_));
    light_clock_=now;
}
void effect_lights_slot(look::Slot &slot) {
    light_clock_tick();
    const bool lamps=slot.lamp_gain>0 || slot.lamp_direct>0;
    if (!lamps || !effect_lights_wanted()) { spell_glow_.clear(); effect_light_draws_=0; return; }
    const bool fresh=effect_lights_frame_==r_.frame && !effect_lights_.empty();
    const float fade=look_used_.spell_fade;
    if (!(fade>0)) spell_glow_.clear();
    for (auto &g:spell_glow_) g.seen=false;
    uint32_t added=0;
    if (fresh) for (const auto &l:effect_lights_) {
        const float most=(std::max)(l.colour[0],(std::max)(l.colour[1],l.colour[2]));
        if (!(most>0)) continue;
        // (upstream 1.0.13: 3 at the census's median weight, 11; the square root, from a quarter to two and a half times
        // that; the light where the spell draws, not 1.5 units over it)
        const float power=3.f*look_used_.spell_light*std::clamp(std::sqrt(l.weight/11.f),.25f,2.5f)/most;
        const SpellGlow now{{l.at[0],l.at[1],l.at[2]},{l.colour[0]*power,l.colour[1]*power,l.colour[2]*power},true};
        if (fade>0) {   // the kept light it continues, else a new one
            SpellGlow *same=nullptr; float nearest=kSpellGlowMatch*kSpellGlowMatch;
            for (auto &g:spell_glow_) {
                if (g.seen) continue;
                const float dx=g.at[0]-now.at[0],dy=g.at[1]-now.at[1],dz=g.at[2]-now.at[2],d=dx*dx+dy*dy+dz*dz;
                if (d<nearest) nearest=d,same=&g;
            }
            if (same) *same=now;
            else if (spell_glow_.size()<kSpellGlowMost) spell_glow_.push_back(now);
            continue;
        }
        if (slot.lamp_count>=look::max_lamps) break;
        const uint32_t i=slot.lamp_count++;
        slot.lamp[i]={{now.at[0],now.at[1],now.at[2]},look_used_.spell_reach,{now.colour[0],now.colour[1],now.colour[2]},0.3f};
        slot.lamp_kinds[i/16]|=3u<<(2*(i%16));
        ++added;
    }
    if (fade>0) {
        const float keep=std::exp(-3.f*light_dt_/fade);   // (to 5 % in `fade` seconds)
        for (auto &g:spell_glow_) if (!g.seen) for (float &c:g.colour) c*=keep;
        spell_glow_.erase(std::remove_if(spell_glow_.begin(),spell_glow_.end(),[](const SpellGlow &g) {
            return (std::max)(g.colour[0],(std::max)(g.colour[1],g.colour[2]))<kSpellGlowLeast; }),spell_glow_.end());
        for (const auto &g:spell_glow_) {
            if (slot.lamp_count>=look::max_lamps) break;
            const uint32_t i=slot.lamp_count++;
            slot.lamp[i]={{g.at[0],g.at[1],g.at[2]},look_used_.spell_reach,{g.colour[0],g.colour[1],g.colour[2]},0.3f};
            slot.lamp_kinds[i/16]|=3u<<(2*(i%16));
            ++added;
        }
    }
    effect_light_most_=(std::max)(effect_light_most_,added);
    if (fresh && added && effect_light_said_<24) {   // the first few, for a look at what it found
        const auto &l=effect_lights_.front();
        ++effect_light_said_;
        log("native: effect light: frame %llu: %u lights from %u draws; the first: action kind %u at (%.2f %.2f %.2f), colour (%.2f %.2f %.2f), weight %.2f",
            static_cast<unsigned long long>(r_.frame),added,effect_light_draws_,l.kind,l.at[0],l.at[1],l.at[2],l.colour[0],l.colour[1],l.colour[2],l.weight);
    }
    effect_light_draws_=0;
}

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
    if (!player_id_ || !scenery_) return false;
    for (const auto &[key,o]:scenery_->registry.actor_objects)
        if (o && o->entity_id==player_id_ && o->transform_frame && std::isfinite(o->origin.x)) { at=o->origin; return true; }
    return false;
}
bool self_missed_said_=false;
void self_missed() {   // once: why your character was not found (for A's log)
    if (self_missed_said_) return;
    self_missed_said_=true;
    size_t characters=0, same=0; int status=-1, hidden=-1; uint64_t moved=0;
    if (scenery_) for (const auto &[key,o]:scenery_->registry.actor_objects) {
        if (!o) continue;
        ++characters;
        if ((o->entity_id&0x3fffffff)==player_id_) ++same, status=int(o->status), hidden=o->hidden, moved=o->transform_frame;
    }
    log("native: personal light: your character not found among XIris's characters (your id 0x%x, %zu characters, %zu with your id: status %d hidden %d position frame %llu)",
        player_id_,characters,same,status,hidden,static_cast<unsigned long long>(moved));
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
    const DirectX::XMFLOAT3 at=toward_eye({feet.x,feet.y-look_used_.personal_height,feet.z},look_used_.personal_toward);   // (+y is down)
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
    const DirectX::XMFLOAT3 at=toward_eye({target_at_.x,target_at_.y-look_used_.target_height,target_at_.z},look_used_.target_toward);
    put_light(slot,at,look_used_.target_reach,colour,3.f*look_used_.target_strength*target_gain_,kTargetSize);
    if (!target_said_) {
        target_said_=true;
        log("native: target light: lit from frame %llu at (%.2f %.2f %.2f), your feet at (%.2f %.2f %.2f), strength %.2f, reach %.1f, colour %u, %s",
            static_cast<unsigned long long>(r_.frame),at.x,at.y,at.z,feet.x,feet.y,feet.z,look_used_.target_strength,
            look_used_.target_reach,look_used_.target_colour,look_used_.target_glide ? "gliding" : "fading");
    }
}
