// A's fork: lights on named things. A list beside XIris (xiris\named-lights.txt; written with A's first entries when it is
// missing, read again when it changes) names characters, NPCs, monsters, pets and objects whose light XIris adds: a
// portal's glow, an avatar's own light, a monster's. Each line: the name (a trailing * matches every name starting so),
// then its colour (a palette name below or #RRGGBB), intensity in percent, range in units and height over its feet in
// units. Names match any letter case, and every one of that name around (everyone's Ifrit). Lines starting # are notes.
//
// Which: every kNamedScanEvery seconds the game's roster (the player presence's entries, the same list the scene reads)
// is walked; an entity counts while it is valid (its flags' valid bit), has a server id and is not invisible (the entity
// layout's invisible word, bit 64, as scene_registry.cpp reads it). Its name: 0x7C into the entity (resources.cpp's
// label layout). Its place: the entity's logical position (scene_registry.cpp's entity_layout.position: its feet). Of
// those matching, the kNamedMost nearest within kNamedNear units of your character are lit; each eases in and out
// (kNamedEase a frame) as it starts or stops being lit. Handed over as a spell's light (kind 3), like the fork's others.
static constexpr double kNamedScanEvery = 0.5;   // seconds between walks of the roster (twice a second; was 15 frames)
static constexpr size_t kNamedMost = 16;          // at most this many named lights at once, the nearest
static constexpr float kNamedNear = 60.f;         // units from your character
static constexpr float kNamedEase = 0.08f;        // share of the way to its new strength a frame
static constexpr float kNamedFade = 0.05f;        // ... on the way out (about a second to dark at 60 FPS)
static constexpr uint32_t kEntityName = 0x7C;     // the entity's name, up to 24 characters
// A's fork: a point moved along the ground toward this frame's eye (sun_eye_) by `by` units (below 0: away), at its own
// height; never past the eye (at most 90 % of the way). Unmoved with no eye yet or right under it.
DirectX::XMFLOAT3 toward_eye(const DirectX::XMFLOAT3 &at,float by) const {
    if (by==0.f) return at;
    const float dx=sun_eye_.x-at.x,dz=sun_eye_.z-at.z,length=std::sqrt(dx*dx+dz*dz);
    if (!(length>0.05f)) return at;
    const float move=(std::min)(by,0.9f*length);
    return {at.x+dx/length*move,at.y,at.z+dz/length*move};
}
// A's fork: facing. The Windower add-on sends your facing and your target's (look_facing, Windower's mob.facing, every
// tenth of a second at most, in steps of about 3 degrees); each light eases toward its facing over kFacingEase seconds
// (so a quick turn swings the light round, a little behind). Forward along the ground is (cos f, 0, s sin f): Windower's
// angle against the renderer's axes; s starts at kFacingSign and is learned from your own walking (facing_learn: you
// walk the way you face), once kFacingVotes steps more agree with the other sign than with this one.
static constexpr float kFacingEase = 0.25f;     // seconds to most of the way round
static constexpr int kFacingSign = -1, kFacingVotes = 12;
static constexpr float kFacingStep = 0.4f;      // units walked between two of facing_learn's looks
float facing_self_=0.f,facing_target_=0.f; bool facing_ok_=false,facing_self_set_=false,facing_target_set_=false; uint32_t facing_target_id_=0;
int facing_sign_=kFacingSign,facing_votes_=0; DirectX::XMFLOAT3 facing_walk_{}; bool facing_walk_set_=false;
static float ease_angle(float now,float want,float k) {
    float d=std::fmod(want-now,6.2831853f);
    if (d>3.14159265f) d-=6.2831853f; else if (d<-3.14159265f) d+=6.2831853f;
    return now+d*k;
}
// Your facing and your target's, eased; false without the add-on's word. Snaps on a new target.
bool facing_now(float &self,float &target,uint32_t target_id) {
    float s=0,t=0;
    if (!look_facing(s,t)) return false;
    const float k=1.f-std::exp(-light_dt_/kFacingEase);
    facing_self_=facing_self_set_ ? ease_angle(facing_self_,s,k) : s, facing_self_set_=true;
    if (!facing_target_set_ || target_id!=facing_target_id_) facing_target_=t, facing_target_set_=true, facing_target_id_=target_id;
    else facing_target_=ease_angle(facing_target_,t,k);
    self=facing_self_, target=facing_target_;
    return true;
}
DirectX::XMFLOAT3 facing_forward(float f) const { return {std::cos(f),0.f,float(facing_sign_)*std::sin(f)}; }
// Learns the sign from your feet: each kFacingStep units walked, the step against forward by both signs; a vote for the
// one that agrees better. (Walking backwards, rare, votes wrong; a dozen more for the other sign are needed to switch.)
void facing_learn(const DirectX::XMFLOAT3 &feet) {
    float s=0,t=0;
    if (!look_facing(s,t)) return;
    if (!facing_walk_set_) { facing_walk_=feet, facing_walk_set_=true; return; }
    const float dx=feet.x-facing_walk_.x,dz=feet.z-facing_walk_.z,step=std::sqrt(dx*dx+dz*dz);
    if (step<kFacingStep) return;
    facing_walk_=feet;
    if (step>5.f) return;   // (a warp, not a step)
    const float along=(dx*std::cos(s)+dz*float(facing_sign_)*std::sin(s))/step;
    const float other=(dx*std::cos(s)-dz*float(facing_sign_)*std::sin(s))/step;
    if (other>along+0.5f) ++facing_votes_; else if (along>other+0.5f) facing_votes_=(std::max)(0,facing_votes_-1);
    if (facing_votes_>=kFacingVotes) {
        facing_sign_=-facing_sign_, facing_votes_=0;
        log("native: facing: forward taken as (cos f, %d sin f) from your walking",facing_sign_);
    }
}
// A light's place: `at` moved `by` units toward the camera (place 0), or along `facing` (place 1, in front; below 0
// behind), at its own height. Facing unknown (no add-on word): toward the camera.
DirectX::XMFLOAT3 light_place(const DirectX::XMFLOAT3 &at,float by,uint32_t place,bool faced,float facing) const {
    if (place!=1 || !faced || by==0.f) return toward_eye(at,by);
    const auto f=facing_forward(facing);
    return {at.x+f.x*by,at.y,at.z+f.z*by};
}
struct NamedColour { const char *name; float rgb[3]; };
static constexpr NamedColour kNamedPalette[] = {
    {"lantern", {1.00f, 0.72f, 0.42f}}, {"candle", {1.00f, 0.55f, 0.25f}}, {"white", {1.00f, 0.95f, 0.86f}},
    {"moon", {0.62f, 0.75f, 1.00f}}, {"crystal", {0.45f, 0.90f, 1.00f}}, {"rose", {1.00f, 0.55f, 0.75f}},
    {"magenta", {1.00f, 0.25f, 0.75f}}, {"gold", {1.00f, 0.85f, 0.55f}}, {"ember", {1.00f, 0.45f, 0.15f}},
    {"ice", {0.55f, 0.80f, 1.00f}}, {"emerald", {0.35f, 1.00f, 0.55f}}, {"wind", {0.55f, 1.00f, 0.65f}},
    {"earth", {1.00f, 0.72f, 0.35f}}, {"thunder", {0.75f, 0.60f, 1.00f}}, {"water", {0.30f, 0.60f, 1.00f}},
    {"dusk", {0.55f, 0.30f, 0.90f}}, {"holy", {1.00f, 0.95f, 0.80f}},
};
struct NamedRule { std::string name; bool prefix=false; float colour[3]{}; float strength=1.f, reach=6.f, height=1.5f; };
struct NamedLit { uintptr_t entity=0; uint32_t id=0; uint16_t rule=0; float gain=0.f; bool wanted=false; float at[3]{}; bool placed=false; };
std::vector<NamedRule> named_rules_;
std::vector<NamedLit> named_lit_;
double named_scanned_=-1;
ULONGLONG named_checked_=0;
FILETIME named_written_{};
bool named_said_=false;
std::wstring named_path() const { return dll_dir()+L"\\xiris\\named-lights.txt"; }
// The list as A asked for it first (2026-12-04): the portals, the avatars and the elemental spirits. Heights are guesses
// from how tall each one stands (where its glow is), for A to tune.
static const char *named_first_list() {
    return
        "# XIris (A's fork): lights on named things. Edit and save: XIris reads it again within a few seconds.\n"
        "# name                    colour   intensity%  range  height   (a trailing * matches names starting so)\n"
        "# colours: lantern candle white moon crystal rose magenta gold ember ice emerald wind earth thunder water dusk holy, or #RRGGBB\n"
        "\n"
        "# Portals\n"
        "Undulating Confluence     magenta  150         8      1.5\n"
        "Ethereal Junction         gold     120         8      1.5\n"
        "Eschan Portal             gold     120         8      1.5\n"
        "\n"
        "# Avatars (everyone's)\n"
        "Carbuncle                 emerald  80          5      0.8\n"
        "Fenrir                    moon     90          6      1.5\n"
        "Ifrit                     ember    110         7      2.5\n"
        "Titan                     earth    100         8      3.0\n"
        "Leviathan                 water    100         8      2.5\n"
        "Garuda                    wind     100         7      2.2\n"
        "Shiva                     ice      100         7      1.8\n"
        "Ramuh                     thunder  100         7      2.2\n"
        "Diabolos                  dusk     90          8      3.0\n"
        "Cait Sith                 holy     80          5      1.0\n"
        "Siren                     wind     90          6      1.8\n"
        "Atomos                    dusk     90          8      2.5\n"
        "Alexander                 holy     130         10     4.0\n"
        "Odin                      dusk     100         8      3.0\n"
        "\n"
        "# Elemental spirits\n"
        "Fire Spirit               ember    70          5      1.2\n"
        "Ice Spirit                ice      70          5      1.2\n"
        "Air Spirit                wind     70          5      1.2\n"
        "Earth Spirit              earth    70          5      1.2\n"
        "Thunder Spirit            thunder  70          5      1.2\n"
        "Water Spirit              water    70          5      1.2\n"
        "Light Spirit              holy     70          5      1.2\n"
        "Dark Spirit               dusk     70          5      1.2\n";
}
static std::string named_lower(std::string s) { for (char &c:s) c=char(tolower(uint8_t(c))); return s; }
static bool named_colour(const std::string &word,float (&rgb)[3]) {
    if (word.size()==7 && word[0]=='#') {
        char *end=nullptr; const unsigned long v=strtoul(word.c_str()+1,&end,16);
        if (*end) return false;
        rgb[0]=float((v>>16)&255)/255.f, rgb[1]=float((v>>8)&255)/255.f, rgb[2]=float(v&255)/255.f;
        return true;
    }
    for (const auto &p:kNamedPalette) if (word==p.name) { memcpy(rgb,p.rgb,sizeof rgb); return true; }
    return false;
}
// Read the list again when it has changed (checked every 2 seconds); write A's first list when there is none.
void named_load(ULONGLONG now) {
    if (named_checked_ && now-named_checked_<2000) return;
    named_checked_=now;
    const auto path=named_path();
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&info)) {
        CreateDirectoryW((dll_dir()+L"\\xiris").c_str(),nullptr);
        if (FILE *f=_wfopen(path.c_str(),L"w")) { fputs(named_first_list(),f); fclose(f); }
        if (!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&info)) return;
    }
    if (CompareFileTime(&info.ftLastWriteTime,&named_written_)==0 && !named_rules_.empty()) return;
    named_written_=info.ftLastWriteTime;
    FILE *f=_wfopen(path.c_str(),L"r");
    if (!f) return;
    std::vector<NamedRule> rules;
    char line[256];
    unsigned bad=0;
    while (fgets(line,sizeof line,f)) {
        std::vector<std::string> words;
        for (char *w=strtok(line," \t\r\n"); w; w=strtok(nullptr," \t\r\n")) words.push_back(w);
        if (words.empty() || words[0][0]=='#') continue;
        if (words.size()<5) { ++bad; continue; }
        NamedRule r;
        const size_t n=words.size();
        char *e1=nullptr,*e2=nullptr,*e3=nullptr;
        const float strength=strtof(words[n-3].c_str(),&e1),reach=strtof(words[n-2].c_str(),&e2),height=strtof(words[n-1].c_str(),&e3);
        if (*e1 || *e2 || *e3 || !named_colour(named_lower(words[n-4]),r.colour)) { ++bad; continue; }
        r.strength=(std::min)(3.f,(std::max)(0.f,strength/100.f));
        r.reach=(std::min)(20.f,(std::max)(1.f,reach));
        r.height=(std::min)(6.f,(std::max)(-1.f,height));
        for (size_t i=0; i+4<n; ++i) r.name+=(i ? " " : "")+words[i];
        r.name=named_lower(r.name);
        if (!r.name.empty() && r.name.back()=='*') r.prefix=true, r.name.pop_back();
        if (!r.name.empty() && rules.size()<0xFFFF) rules.push_back(std::move(r));
    }
    fclose(f);
    named_rules_=std::move(rules);
    named_lit_.clear();
    log("native: named lights: %u names read from xiris\\named-lights.txt%s",unsigned(named_rules_.size()),bad ? " (some lines not understood)" : "");
}
// An entity's name and feet, guarded (the roster changes as things come and go).
static bool named_entity(uintptr_t entity,uint32_t position,uint32_t invisible,char (&name)[25],float (&at)[3]) {
    __try {
        if (invisible && (*reinterpret_cast<const uint32_t *>(entity+invisible)&64)) return false;
        memcpy(name,reinterpret_cast<const void *>(entity+kEntityName),24);
        name[24]=0;
        memcpy(at,reinterpret_cast<const void *>(entity+position),sizeof at);
        return name[0]>32 && name[0]<127 && std::isfinite(at[0]) && std::isfinite(at[1]) && std::isfinite(at[2]);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static bool named_entity_pos(uintptr_t entity,uint32_t position,float (&at)[3]) {
    __try { memcpy(at,reinterpret_cast<const void *>(entity+position),sizeof at); } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    return std::isfinite(at[0]) && std::isfinite(at[1]) && std::isfinite(at[2]);
}
// An entity's feet by its index and server id (the Windower add-on's "who"), false when it is not there (any more).
bool entity_feet(uint32_t index,uint32_t id,DirectX::XMFLOAT3 &at) const {
    if (!scenery_ || !id) return false;
    const auto &reg=scenery_->registry;
    const auto &p=reg.presence;
    if (!p.entries || index>=p.limit || !reg.entity_layout.position) return false;
    const uintptr_t e=reinterpret_cast<const uintptr_t *>(p.entries)[index];
    float v[3];
    if (!e || !named_entity_alive(e,p.entity_id,p.entity_flags,p.valid_bit,id) || !named_entity_pos(e,reg.entity_layout.position,v)) return false;
    at={v[0],v[1],v[2]};
    return true;
}
static uint32_t named_entity_id(uintptr_t entity,uint32_t id_at) {
    __try { return *reinterpret_cast<const uint32_t *>(entity+id_at); } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
static bool named_entity_alive(uintptr_t entity,uint32_t id_at,uint32_t flags_at,uint32_t valid_bit,uint32_t id) {
    __try {
        return *reinterpret_cast<const uint32_t *>(entity+id_at)==id && (*reinterpret_cast<const uint32_t *>(entity+flags_at)&valid_bit);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void named_lights_slot(look::Slot &slot) {
    const bool lamps=slot.lamp_gain>0 || slot.lamp_direct>0;
    if (!look_used_.named || !lamps || !scenery_) { named_lit_.clear(); return; }
    named_load(GetTickCount64());
    const auto &reg=scenery_->registry;
    const auto &p=reg.presence;
    if (named_rules_.empty() || !p.entries || !p.limit || !reg.entity_layout.position) { named_lit_.clear(); return; }
    DirectX::XMFLOAT3 me{};
    const bool placed=self_at(me) || (light_centre_player_ && (me=light_centre_,true));
    const auto *entries=reinterpret_cast<const uintptr_t *>(p.entries);
    if (named_scanned_<0 || light_clock_>=named_scanned_+kNamedScanEvery || light_clock_<named_scanned_) {
        named_scanned_=light_clock_;
        struct Found { uintptr_t entity; uint32_t id; uint16_t rule; float d; };
        std::vector<Found> found;
        for (uint32_t i=0; i<p.limit; ++i) {
            const uintptr_t e=entries[i];
            if (!e) continue;
            const uint32_t id=named_entity_id(e,p.entity_id);
            if (!id || !named_entity_alive(e,p.entity_id,p.entity_flags,p.valid_bit,id)) continue;
            char name[25]; float at[3];
            if (!named_entity(e,reg.entity_layout.position,reg.entity_layout.invisible,name,at)) continue;
            const std::string lower=named_lower(name);
            for (size_t r=0; r<named_rules_.size(); ++r) {
                const auto &rule=named_rules_[r];
                if (rule.prefix ? lower.compare(0,rule.name.size(),rule.name)!=0 : lower!=rule.name) continue;
                const float dx=at[0]-me.x,dy=at[1]-me.y,dz=at[2]-me.z,d=dx*dx+dy*dy+dz*dz;
                if (!placed || d<kNamedNear*kNamedNear) found.push_back({e,id,uint16_t(r),d});
                break;
            }
        }
        std::sort(found.begin(),found.end(),[](const Found &a,const Found &b) { return a.d<b.d; });
        if (found.size()>kNamedMost) found.resize(kNamedMost);
        for (auto &l:named_lit_) l.wanted=false;
        for (const auto &f:found) {
            auto it=std::find_if(named_lit_.begin(),named_lit_.end(),[&](const NamedLit &l) { return l.entity==f.entity && l.id==f.id; });
            if (it==named_lit_.end()) named_lit_.push_back({f.entity,f.id,f.rule,0.f,true});
            else it->wanted=true, it->rule=f.rule;
        }
    }
    for (auto &l:named_lit_) {
        char name[25]; float at[3];
        const bool alive=named_entity_alive(l.entity,p.entity_id,p.entity_flags,p.valid_bit,l.id) &&
            named_entity(l.entity,reg.entity_layout.position,reg.entity_layout.invisible,name,at);
        // Gone (released, despawned, out of sight: Test 5, Live, an avatar's light hung on, then stopped at once): it fades
        // out where it was last seen, as one no longer wanted does. (A released avatar's entity often stays a moment.)
        if (alive && look_gone(l.id)) l.wanted=false;   // (the add-on saw your pet go: fade at once, where it stands)
        if (alive) memcpy(l.at,at,sizeof at), l.placed=true;
        else { l.wanted=false; if (!l.placed) { l.gain=0.f; continue; } memcpy(at,l.at,sizeof at); name[0]=0; }
        l.gain+=((l.wanted ? 1.f : 0.f)-l.gain)*(l.wanted ? kNamedEase : kNamedFade);
        if (l.gain<0.01f) continue;
        const auto &rule=named_rules_[l.rule<named_rules_.size() ? l.rule : 0];
        const DirectX::XMFLOAT3 light{at[0],at[1]-rule.height,at[2]};   // (+y is down: above its feet)
        put_light(slot,light,rule.reach,rule.colour,3.f*rule.strength*l.gain,0.3f);
        if (!named_said_) {
            named_said_=true;
            log("native: named lights: lit '%s' from frame %llu at (%.2f %.2f %.2f)",name,static_cast<unsigned long long>(r_.frame),light.x,light.y,light.z);
        }
    }
    named_lit_.erase(std::remove_if(named_lit_.begin(),named_lit_.end(),[](const NamedLit &l) { return !l.wanted && l.gain<0.01f; }),named_lit_.end());
}

// A's fork: seasons by the Vana'diel calendar (LookOptions::seasons). Vana'diel time runs 25 times ours from 2002-06-23
// 15:00 UTC, then Vana'diel 0898/02/01 00:00 (the widely used clock conversion, Inferred: vana_said_ logs it once beside
// the game's own minute so the two can be compared). A year is 360 days of 24 hours. With seasons on, the sun's path
// leans south by season_tilt/2 x (1 - cos(2 pi (day - kMidsummer) / 360)): 0 at midsummer, season_tilt at midwinter;
// the moon's (the light from 18:00 to 06:00, by the game's clock) by season_tilt less that.
static constexpr double kMidsummer = 170.0;   // day of the year (from 0: 1/1) of midsummer, 6/21; midwinter 12/21 is 180 on
bool vana_said_=false;
void vana_now(double &day_of_year,double &minute) {
    const double unix_ms=std::chrono::duration<double,std::milli>(std::chrono::system_clock::now().time_since_epoch()).count();
    const double day=86400000.0,vana=(unix_ms-1024844400000.0)*25.0+(898.0*360.0+30.0)*day;
    day_of_year=std::fmod(vana,360.0*day)/day;
    minute=std::fmod(vana,day)/60000.0;
    if (!vana_said_) {
        vana_said_=true;
        const int doy=int(day_of_year);
        log("native: seasons: Vana'diel %d/%02d/%02d %02d:%02d by the clock (the game's own: %s)",int(vana/(360.0*day)),doy/30+1,doy%30+1,
            int(minute)/60,int(minute)%60,night_clock_>=0 ? (std::to_string(night_clock_%5184000/3600/60)+":"+std::to_string(night_clock_%5184000/3600%60)).c_str() : "not read yet");
    }
}
float look_tilt_now() {
    if (!look_used_.seasons) return look_used_.sun_tilt;
    double doy=0,minute=0;
    vana_now(doy,minute);
    if (night_clock_>=0) minute=double(night_clock_%5184000)/3600.0;   // (the game's own clock decides sun or moon)
    const float sun=look_used_.season_tilt*0.5f*float(1.0-std::cos(2.0*3.14159265358979*(doy-kMidsummer)/360.0));
    const float m=moon_share(float(minute));
    return sun*(1.f-m)+(look_used_.season_tilt-sun)*m;   // (eased from one to the other over 05:00-07:00 and 17:00-19:00)
}
// How much the light is the moon's by the game's clock (minutes): 1 from 19:00 to 05:00, 0 from 07:00 to 17:00, easing
// between, so nothing of the fork's jumps at 06:00 or 18:00 when the game hands the light from moon to sun.
static float moon_share(float minute) {
    if (minute<300.f) return 1.f;
    if (minute<420.f) return (420.f-minute)/120.f;
    if (minute<1020.f) return 0.f;
    if (minute<1140.f) return (minute-1020.f)/120.f;
    return 1.f;
}
// The moon's phase in its light (LookOptions::moon_phase): from the full moon's whole light down to 1 - moon_phase at the
// new, by the add-on's moon percent; only while the moon is the light (18:00 to 06:00). Without the add-on's word, whole.
float look_moon_gain(float minute) const {
    float moon=0; uint32_t weekday=0;
    if (look_used_.moon_phase<=0.f || !look_sky(moon,weekday)) return 1.f;
    return 1.f-look_used_.moon_phase*(1.f-moon/100.f)*moon_share(minute);
}

// A's fork: a glow while someone casts (LookOptions::cast_light). The Windower add-on says who begins casting what (its
// type) and when it ends; the glow sits kCastHeight units over the caster's feet in the type's colour (kCastColours, one
// for each type's own casting circle), easing in and out (kCastEase a frame).
static constexpr float kCastHeight = 1.2f;   // units over the caster's feet
static constexpr float kCastEase = 0.12f;    // share of the way to its new strength a frame
static constexpr float kCastColours[8][3] = {   // white, black, summoning, ninjutsu, song, blue, geomancy, trust
    {1.00f, 0.95f, 0.80f}, {0.60f, 0.45f, 1.00f}, {0.45f, 1.00f, 0.80f}, {0.55f, 0.90f, 0.85f},
    {1.00f, 0.80f, 0.50f}, {0.35f, 0.65f, 1.00f}, {0.90f, 0.60f, 1.00f}, {0.60f, 0.85f, 1.00f},
};
struct CastLit { uint32_t id=0,index=0,type=0; float gain=0.f; bool live=false; };
std::vector<CastLit> cast_lit_;
void casting_lights_slot(look::Slot &slot) {
    const bool lamps=slot.lamp_gain>0 || slot.lamp_direct>0;
    if (!lamps || look_used_.cast_light<=0.f) { cast_lit_.clear(); return; }
    const uint32_t allowed[5]={look_used_.cast_self,look_used_.cast_party,look_used_.cast_others,look_used_.cast_mobs_ours,look_used_.cast_mobs_others};
    for (auto &l:cast_lit_) l.live=false;
    for (const auto &c:look_casts()) {
        if (!allowed[c.whose<5 ? c.whose : 4]) continue;
        auto it=std::find_if(cast_lit_.begin(),cast_lit_.end(),[&](const CastLit &l) { return l.id==c.id; });
        if (it==cast_lit_.end()) cast_lit_.push_back({c.id,c.index,c.type,0.f,true});
        else it->live=true, it->index=c.index, it->type=c.type;
    }
    for (auto &l:cast_lit_) {
        l.gain+=((l.live ? 1.f : 0.f)-l.gain)*kCastEase;
        DirectX::XMFLOAT3 feet{};
        if (l.gain<0.01f || !entity_feet(l.index,l.id,feet)) continue;
        put_light(slot,toward_eye({feet.x,feet.y-kCastHeight,feet.z},look_used_.cast_toward),look_used_.cast_reach,kCastColours[l.type&7],
                  3.f*look_used_.cast_light*l.gain,0.3f);
    }
    cast_lit_.erase(std::remove_if(cast_lit_.begin(),cast_lit_.end(),[](const CastLit &l) { return !l.live && l.gain<0.01f; }),cast_lit_.end());
}
