// One owner for native effect dispatch and flash call sites. The ordered +2c callback
// encloses common/MMB/LFD drawing; its inner +48 call encloses subclass geometry only.
// Keeping those ABI boundaries preserves the original placement and update work once.
DistortionPatch effect_order_dispatch_patch_{},effect_class_dispatch_patch_{},effect_flash_patch_{};
uintptr_t effect_flash_original_=0;
static void __fastcall effect_class_dispatch(uintptr_t element,void *) {
    const auto fn=*reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(element)+0x48);
    auto *self=active_scenery_device;
    if(self && (fn==distortion_kind || fn==distortion_vu_kind) && !self->distortion_math_checked_) {
        const auto math=*reinterpret_cast<const uintptr_t *>(distortion_math_global);
        if(math) {
            const auto loaded=*reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(math)+0x80);
            self->distortion_math_valid_=loaded && (loaded==distortion_projector || loaded==distortion_projector_x87);
            self->distortion_math_checked_=true;
            log("native: distortion loaded projector contract=%u (%s)",unsigned(self->distortion_math_valid_),loaded==distortion_projector_x87?"x87":"SSE");
        }
    }
    bool own=self && self->distortion_math_valid_ && self->stereo_.mode && (fn==distortion_kind || fn==distortion_vu_kind) && !self->independent_view_target_;
#ifdef XI12_SCENE_DEBUG
    if(own && self->scenery_ && self->scenery_->inspection.effect_distortion==0) own=false;
#endif
    if(own) { self->distortion_element_=element; self->distortion_ready_=false; }
    const bool old_scope=self && self->effect_specular_scope_;
    const uint8_t old_flags=self?self->effect_specular_flags_:0;
    if(self) {
        self->effect_specular_scope_=fn==effect_specular_kind;
        if(self->effect_specular_scope_) self->effect_specular_flags_=*reinterpret_cast<const uint8_t *>(element+0x198);
    }
    const bool batch=self && self->stereo_.mode && fn==effect_batch_kind;
    if(batch) self->effect_batch_begin(element);
    const bool full=self && self->full_distortion_begin(element,fn);
    reinterpret_cast<void(__thiscall *)(uintptr_t)>(fn)(element);
    if(full) self->full_distortion_end();
    if(batch) self->effect_batch_end();
    if(self) { self->effect_specular_scope_=old_scope;self->effect_specular_flags_=old_flags; }
    if(own) { self->distortion_element_=0; self->distortion_ready_=false; self->distortion_original_crop_=nullptr; }
}

static void __cdecl effect_order_dispatch(uintptr_t element) {
    const auto methods=*reinterpret_cast<const uintptr_t *>(element);
    const auto method=*reinterpret_cast<const uintptr_t *>(methods+0x2c);
    if(!active_scenery_device) { reinterpret_cast<void(__thiscall *)(uintptr_t)>(method)(element); return; }   // (no device)
    auto &self=*active_scenery_device;
    const auto prior_element=self.effect_space_element_;
    const auto prior_flags=self.effect_space_flags_;
    if(method==self.effect_space_common) {
        self.effect_space_element_=element;
        self.effect_space_flags_=*reinterpret_cast<const uint32_t *>(element+effect_element.flags);
        ++self.effect_space_calls_;
    }
    const auto found=self.halo_sources_.find(element);
    const auto saved_halo=self.native_halo_drawing_;
    self.native_halo_drawing_=self.halo_consumer_enabled() && found!=self.halo_sources_.end() && found->second==self.r_.frame;
    const bool flare=method==self.flare_draw_ && self.flare_enabled();
    if(flare)self.begin_eye_flare();
    self.native_flare_drawing_=flare;
    ++self.effect_scope_;   // (DLSS's effects mask: an effect draws)
    const auto prior_light=self.effect_light_enter(element);   // (light from spells and abilities)
    const int32_t prior_crystal=self.effect_crystal_enter(element);   // (a glowing crystal's colour, for its light)
    const int32_t prior_flame=self.effect_flame_enter(element);   // (a flame or lamp as the game draws it, for its light: lamps_flames)
    const uintptr_t prior_sea=self.effect_sea_enter(element);   // (the sea the game draws past the water it marks)
    const bool prior_halo=self.lamp_halo_hidden_;
    self.lamp_halo_hidden_=self.lamp_halo_card(element);   // (a lamp's glow card, lamp_halos off: its draws are dropped in prepare)
    const auto *prior_copies=self.flame_copies_now_;   // (a lit lantern's flame: its draws drawn again in the lantern's dark copies)
    self.flame_copies_now_=self.flame_copies_.empty() ? nullptr : self.flame_copies_of(LampRegistry::flame_of(effect_generator(element)));
    const auto prior_card=self.flame_card_; self.flame_card_.kind=0;   // (its card, as the matrix builder leaves it: note_flame_card)
    reinterpret_cast<void(__thiscall *)(uintptr_t)>(method)(element);
    self.flame_card_=prior_card;
    self.flame_copies_now_=prior_copies;
    self.lamp_halo_hidden_=prior_halo;
    self.effect_flame_=prior_flame;
    self.effect_sea_=prior_sea;
    self.effect_crystal_=prior_crystal;
    self.effect_light_leave(prior_light);
    --self.effect_scope_;
    self.native_flare_drawing_=false;
    if(flare)self.draw_eye_flare(element);
    self.native_halo_drawing_=saved_halo;
    self.effect_space_element_=prior_element;self.effect_space_flags_=prior_flags;
}
bool install_effect_dispatch(const ClientText &t,bool subclasses) {
    // (flat play too: DLSS's effects mask counts the effect scope; native.dlss_effects_hook 0 leaves it to VR's needs)
    bool ordered=effect_space_common!=0 || cfg_int("native.dlss_effects_hook",1)!=0;
    ordered=ordered || halo_position_site_ || flare_draw_;
    if(ordered) {
        const auto site=t.find("8B 4C 24 04 8B 01 FF 60 2C");
        auto &p=effect_order_dispatch_patch_;
        if(site) {
            p.site=site;p.size=5;memcpy(p.saved.data(),reinterpret_cast<const void *>(site),5);
            uint8_t patch[5]{0xe9};const uint32_t rel=uint32_t(uintptr_t(&effect_order_dispatch)-site-5);memcpy(patch+1,&rel,4);
            if(!game::write_code(site,patch,5))p={};
        }
        if(!p.site) {
            remove_effect_viewspace();
            remove_eye_flares();remove_eye_halos();
            log("native: ordered effect dispatch unavailable; original paths retained");
        } else log("native: shared ordered effect dispatch enabled");
    }
    if(!subclasses)return true;
    const auto site=t.find("8B 55 00 8B CD FF 52 48 8A 44 24 13 5F 84 C0 5E");
    if(!site) {log("native: effect class dispatch missing; original path retained");return false;}
    auto &p=effect_class_dispatch_patch_;p.site=site;p.size=8;memcpy(p.saved.data(),reinterpret_cast<const void *>(site),8);
    uint8_t patch[8]{0x8b,0xcd,0xe8,0,0,0,0,0x90};const uint32_t rel=uint32_t(uintptr_t(&effect_class_dispatch)-site-7);memcpy(patch+3,&rel,4);
    if(!game::write_code(site,patch,8)) {p={};return false;}
    return true;
}
void remove_effect_dispatch() {
    for(auto *p:{&effect_class_dispatch_patch_,&effect_order_dispatch_patch_}) {
        if(p->site)game::write_code(p->site,p->saved.data(),p->size);
        *p={};
    }
}
static void __fastcall effect_flash_draw(uintptr_t stream,void *,unsigned type,unsigned count,const void *vertices,unsigned stride) {
    auto &d=*active_scenery_device;
    const bool prior=d.screen_flash_scope_;d.screen_flash_scope_=d.screen_copy_patch_.site!=0;
    d.native_flash_drawing_=d.flare_frame_==d.r_.frame && d.flare_enabled();
    d.look_flash_scope(true);
    reinterpret_cast<void(__thiscall *)(uintptr_t,unsigned,unsigned,const void *,unsigned)>(d.effect_flash_original_)(stream,type,count,vertices,stride);
    d.look_flash_scope(false);
    d.native_flash_drawing_=false;
    d.screen_flash_scope_=prior;
}
void install_effect_flash(const ClientText &t) {   // (always: the flat view's look lays the screen flash over its light too)
    const auto flash=t.find("6A 14 68 ?? ?? ?? ?? 6A 02 6A 05 E8 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 84 C0");
    const auto site=flash?flash+11:0,original=t.branch(site);
    bool valid=site && original && t.matches(original,"83 EC 08 8D 44 24 00 56 8B F1 8D 4C 24 08");
    valid=valid && (!flare_draw_ || flare_flash_site_==site);
    if(valid) {
        auto &p=effect_flash_patch_;p.site=site;p.size=5;memcpy(p.saved.data(),reinterpret_cast<const void *>(site),5);
        effect_flash_original_=original;const uint32_t rel=uint32_t(uintptr_t(&effect_flash_draw)-site-5);
        if(game::write_code(site+1,&rel,4)) {log("native: shared flare/screen flash dispatch enabled");return;}
        p={};effect_flash_original_=0;
    }
    remove_eye_flares();
    remove_effect_screen();log("native: shared flash contract unavailable; original paths retained");
}
void remove_effect_flash() {
    auto &p=effect_flash_patch_;if(p.site)game::write_code(p.site,p.saved.data(),p.size);
    p={};effect_flash_original_=0;
}
