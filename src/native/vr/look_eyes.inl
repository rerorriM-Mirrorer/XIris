// The look in the headset. Included inside Device after
// look_helper.inl. With VR eyes configured (native.vr_stereo) the flat cut is never installed (the eye recipes own the
// game's final copy); while the presenter is connected and our scenery draws the eyes (vr_lean), the look is drawn in
// each eye instead: our scenery writes each eye's sun pictures beside its colour, and at the game's final copy
// (screen_copy, effect_screen.inl) both eyes go to the look helper in one hand-off (look_protocol.hpp version 28: a
// generation of two views, the right eye's camera in the slot) and its results are drawn back into the eyes, before the
// game's screen tint is mirrored onto them. The helper's world work (lamps, meters, bodies) runs once for both eyes;
// path tracing (version 39) traces each eye, with its own Ray Reconstruction.
LookSunTargets eye_sun_;   // both eyes' sun pictures: a slice each (the game's draws into both eyes write both at once)
LookMotion eye_motion_[2];
bool eye_motion_tried_=false, eye_motion_broken_=false;
struct EyeView { uint64_t frame=UINT64_MAX; D3DMATRIX view{}, projection{}; DirectX::XMFLOAT4X4 vp{}; };
EyeView eye_now_[2], eye_before_[2];
VrProducer::Warp vr_warp_{};   // this frame's spacewarp inputs (eyes_cut_look), handed to the producer at Present
uint64_t vr_warp_frame_=UINT64_MAX;
uint64_t eyes_frame_=UINT64_MAX;     // our scenery drew both eyes this frame with the look's pictures
uint64_t eyes_sun_frame_=UINT64_MAX; // ... and its sun pictures were begun for them (look_sun_frame for the eyes)
uint64_t eye_motion_epoch_=UINT64_MAX;
D3D12_CPU_DESCRIPTOR_HANDLE eye_sun_rtv_[2][4]{};
SceneryRenderer::Bounce eye_bounce_{};
bool eye_bounce_on_=false;
// Each eye's depth, copied out at the cut for the camera pass (the eyes' own depth is one two-slice array).
Microsoft::WRL::ComPtr<ID3D12Resource> eye_depth_copy_[2];
D3D12_RESOURCE_STATES eye_depth_state_[2]{D3D12_RESOURCE_STATE_COMMON,D3D12_RESOURCE_STATE_COMMON};
UINT eye_depth_srv_[2]{UINT_MAX,UINT_MAX};
UINT helper_result_srv_right_=UINT_MAX;
// The motion pass's check views in the eyes (motion, depth, kind: look_.view), as in flat: drawn over each eye's colour
// copy (its view below), shown at the cut in the picture's place. (The error view needs last frame's picture: flat's.)
UINT eye_colour_srv_[2]{UINT_MAX,UINT_MAX};
D3D12_CPU_DESCRIPTOR_HANDLE eye_view_[2]{};
uint64_t eye_view_frame_[2]{UINT64_MAX,UINT64_MAX};
bool eyes_check_view() const {
    const uint32_t v=look_used_.view;
    return (v==ViewMotion || v==ViewDepth || v==ViewKind) && eye_colour_srv_[0]!=UINT_MAX && eye_colour_srv_[1]!=UINT_MAX;
}
// Names and the target arrow in the eyes: while the look is drawn there, into a layer of their own per
// eye (its depth a copy of the eye's), laid over the eye's lit picture at the cut, as flat's names after its copy: no
// light, shadow or DLSS on them.
Microsoft::WRL::ComPtr<IDirect3DTexture8> eye_names_[2];
Microsoft::WRL::ComPtr<ID3D12Resource> eye_names_depth_[2];
D3D12_RESOURCE_STATES eye_names_depth_state_[2]{D3D12_RESOURCE_STATE_COMMON,D3D12_RESOURCE_STATE_COMMON};
UINT eye_names_dsv_[2]{UINT_MAX,UINT_MAX};
uint64_t eye_names_frame_[2]{UINT64_MAX,UINT64_MAX};
const char *eyes_gate_="off";
uint64_t eyes_cut_frame_=UINT64_MAX;
bool eyes_said_=false, eye_passes_tried_=false, eyes_format_said_=false;
// DLSS's camera shift in the eyes (pixels, x right, y down): the same for both eyes, a Halton(2,3) point a frame while
// DLSS runs for the eyes' pictures, put into the eye projections by StereoViews from the next frame on.
float eye_jitter_[2]{};
uint32_t eye_jitter_index_=0;
float eye_mip_bias_=0;   // ... and its texture bias (DLSS's rule for the eyes' drawn size against the headset's), 0 without

// The look is drawn in the eyes: VR eyes are configured for this session (the flat window then shows the game's own
// picture, as before).
bool look_in_eyes() const { return look_used_.look && (stereo_.mode || stereo_.producer.configured()); }

void eyes_drop_depth() {
    for (unsigned i=0;i<2;++i) {
        if (eye_depth_copy_[i]) r_.release_later(eye_depth_copy_[i].Detach());
        if (eye_depth_srv_[i]!=UINT_MAX) r_.srv_cpu.release(eye_depth_srv_[i]);
        eye_depth_srv_[i]=UINT_MAX; eye_depth_state_[i]=D3D12_RESOURCE_STATE_COMMON;
    }
}
// The eyes' depth copies at the eyes' size and depth family, with their views (remade on a change).
bool eyes_depth_ready() {
    DXGI_FORMAT family,read;
    if (!eye_depth_formats(stereo_.depth_format(),family,read)) return false;
    if (eye_depth_copy_[0]) {
        const auto d=eye_depth_copy_[0]->GetDesc();
        if (d.Width==stereo_.width && d.Height==stereo_.height && d.Format==family) return true;
        eyes_drop_depth();
    }
    for (unsigned i=0;i<2;++i) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width=stereo_.width; d.Height=stereo_.height;
        d.DepthOrArraySize=d.MipLevels=1; d.Format=family; d.SampleDesc.Count=1; d.Flags=D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
        if (FAILED(r_.dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&d,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&eye_depth_copy_[i])))) {
            eyes_drop_depth(); return false;
        }
        eye_depth_state_[i]=D3D12_RESOURCE_STATE_COMMON;
        D3D12_SHADER_RESOURCE_VIEW_DESC s{};
        s.Format=read; s.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D; s.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        s.Texture2D.MipLevels=1;
        eye_depth_srv_[i]=r_.srv_cpu.alloc();
        if (eye_depth_srv_[i]==UINT_MAX) { eyes_drop_depth(); return false; }
        r_.dev->CreateShaderResourceView(eye_depth_copy_[i].Get(),&s,r_.srv_cpu.at(eye_depth_srv_[i]));
    }
    return true;
}

// Before our scenery draws the eyes (begin_owned_scenery, vr_lean): the frame's sun and light work once, from between
// the eyes, and both eyes' sun pictures begun at the eyes' size. False: the eyes are drawn as before this frame.
bool eyes_scenery_begin(const SceneRegistry &scene,const ZoneLight &light) {
    eye_bounce_on_=false;
    if (!stereo_.width || !stereo_.height || eyes_gate()) return false;
    DirectX::XMFLOAT3 centres[2];
    stereo_.scenery_eye_centers(xf_[0],centres);
    const DirectX::XMFLOAT3 head{(centres[0].x+centres[1].x)*.5f,(centres[0].y+centres[1].y)*.5f,(centres[0].z+centres[1].z)*.5f};
    eye_sun_.init(r_,2);
    if (!look_sun_frame(scene,head,light,stereo_.width,stereo_.height,eye_sun_,eye_sun_rtv_[0])) return true;   // (no sun: the copy)
    eye_sun_.slice_targets(0,eye_sun_rtv_[0]);
    eye_sun_.slice_targets(1,eye_sun_rtv_[1]);
    if (const SceneryRenderer::Bounce *b=scenery_->color.bounce_now()) { eye_bounce_=*b; eye_bounce_on_=true; }
    eyes_sun_frame_=r_.frame;
    return true;
}
// Around our scenery's draw of eye `i` (before: true, then false): that eye's sun pictures, the frame's sun shape, lamps
// and meters; the first eye also records what moved (its draws are replayed into both eyes' motion).
void eyes_scenery_eye(SceneryRenderer &color,unsigned i,bool before) {
    if (!before) {
        color.sun_targets(nullptr); color.sun_shape(1.f,nullptr); color.bounce(nullptr); color.motion(nullptr);
        return;
    }
    if (i==0 && motion_on() && motion_now_.frame==r_.frame) {
        motion_sink_.moving(scenery_->registry.moving_world);
        color.motion(&motion_sink_);
    }
    if (eyes_sun_frame_!=r_.frame) return;
    color.rock_soft(look_used_.rock_soft); color.night(night_ambient_,night_moon_);   // (as flat's draw takes them: device.cpp)
    color.material_maps(look_used_.material_maps,material_pack_dir(),look_used_.material_check!=0,
        look_traced_wanted() && look_used_.traced_surfaces && look_used_.traced_shine>0);
    color.sun_targets(eye_sun_rtv_[i],look_used_.sun_cutouts!=0,look_used_.view==ViewSunOnly,look_used_.sun_rock==RockFlat,look_used_.sun_darkness,
        look_used_.game_light!=0,1.f-look_used_.paint_shade,sun_all_on_,sun_fixed_kept_,sun_fixed_kept_ ? look_used_.cave_light : 1.f,sun_areas_);
    color.sun_shape(sun_fade_,sun_ray_shaped_ ? sun_ray_ : nullptr);
    color.sun_lamp_points(&frame_lamp_lookup_,lamps_marked_);
    color.water_on(look_used_.water!=0);
    color.sun_paint(eye_sun_.paint(r_.frame) ? eye_sun_.paint_view(i) : D3D12_CPU_DESCRIPTOR_HANDLE{});   // (this eye's slice)
    if (eye_bounce_on_) color.bounce(&eye_bounce_);
}
// The sun pictures a draw into this target takes: an eye's in VR (view 1 or 2), else the flat view's.
const LookSunTargets &sun_targets_for(const SceneryTarget &target) const {
    return (target.view_id==1 || target.view_id==2) && look_in_eyes() ? eye_sun_ : sun_targets_;
}
// ... and its slice there (an eye's; 0 for the flat view).
unsigned sun_slice_for(const SceneryTarget &target) const {
    return (target.view_id==1 || target.view_id==2) && look_in_eyes() ? target.view_id-1 : 0u;
}
// Our body drawn into an eye whose sun pictures are open this frame: its passes take their sun share there (L4a in VR).
bool eyes_body_view(const SceneryTarget &target) const {
    if ((target.view_id!=1 && target.view_id!=2) || !look_in_eyes() || eyes_sun_frame_!=r_.frame) return false;
    return eye_sun_.drawable(r_.frame) && eye_sun_.width()==target.width && eye_sun_.height()==target.height;
}
// Eye `i`'s camera this frame (as our scenery drew it).
// (Its projection without DLSS's shift: the motion and the helper take the shift on its own.)
void eyes_camera(unsigned i,const DirectX::XMFLOAT4X4 &view) {
    if (eye_now_[i].frame==r_.frame) return;
    eye_before_[i]=eye_now_[i];
    eye_now_[i].frame=r_.frame;
    memcpy(&eye_now_[i].view,&view,64); eye_now_[i].projection=stereo_.plain_projection(i);
    DirectX::XMFLOAT4X4 projection; memcpy(&projection,&eye_now_[i].projection,64);
    DirectX::XMStoreFloat4x4(&eye_now_[i].vp,DirectX::XMLoadFloat4x4(&view)*DirectX::XMLoadFloat4x4(&projection));
}
static float eye_halton(uint32_t i,uint32_t base) { float f=1,r=0; while (i) { f/=float(base); r+=f*float(i%base); i/=base; } return r; }
// At Present, in VR: the next frame's camera shift for the eyes (DLSS made and asked for), or none.
void eyes_shift_frame(const LookOptions &want) {
    // DLSS upscaling: the eyes drawn at the mode's share of the headset's size (as flat's world picture is of the window).
    // Only eyes the cut can take (our passes' format, our scenery drawing the eyes: native.vr_lean_scenery) are drawn
    // smaller; others stay at the headset's size, as before.
    static const bool lean_allowed=cfg_int("native.vr_lean_scenery",1)!=0;
    float scale=1.f;
    if (want.look && lean_allowed && stereo_.format==DXGI_FORMAT_B8G8R8A8_UNORM && look_dlss_upscales(want.dlss) && stereo_.out_width && stereo_.out_height) {
        uint32_t rw=0,rh=0;
        look_dlss_render_size(want.dlss,stereo_.out_width,stereo_.out_height,rw,rh);
        if (rw && rw<stereo_.out_width) scale=float(rw)/float(stereo_.out_width);
    }
    stereo_.set_render_scale(scale);
    const bool on=want.look && want.dlss && !want.view && helper_tex_.right && helper_dlss_made(helper_sr_mode_) && !strcmp(eyes_gate_,"in use");
    eye_mip_bias_=on ? look_mip_bias(uint64_t(stereo_.width)*stereo_.height,
                                     uint64_t(stereo_.out_width ? stereo_.out_width : stereo_.width)*(stereo_.out_height ? stereo_.out_height : stereo_.height)) : 0.f;
    if (!on) eye_jitter_[0]=eye_jitter_[1]=0.f;
    else {
        // DLSS's guide: 8 points times the area ratio (8 at DLAA, 18 at Quality, 32 at Performance).
        const float ratio=stereo_.width && stereo_.out_width ? float(stereo_.out_width)/float(stereo_.width) : 1.f;
        const uint32_t points=(std::max)(8u,uint32_t(ceilf(8.f*ratio*ratio)));
        eye_jitter_index_=eye_jitter_index_%points+1;
        eye_jitter_[0]=eye_halton(eye_jitter_index_,2)-.5f; eye_jitter_[1]=eye_halton(eye_jitter_index_,3)-.5f;
    }
    stereo_.set_jitter(eye_jitter_[0],eye_jitter_[1]);
}

// Eye `i`'s motion and depth (the camera pass on its copied depth, our scenery's moving pieces replayed with its camera)
// drawn into the helper's shared pair in place (no copy). `fresh_asked`: a look change or a Reset since (motion_fresh_). `reset`: the motion
// starts fresh this frame.
bool eyes_motion(unsigned i,ID3D12Resource *motion_out,ID3D12Resource *depth_out,bool fresh_asked,bool &reset) {
    reset=true;
    if (!eye_motion_tried_) {
        eye_motion_tried_=true;
        eye_motion_broken_=!eye_motion_[0].init(r_) || !eye_motion_[1].init(r_);
        log(eye_motion_broken_ ? "native: look in the eyes: the motion passes could not be built" : "native: look in the eyes: motion passes ready");
    }
    if (eye_motion_broken_ || eye_now_[i].frame!=r_.frame) return false;
    LookMotion &m=eye_motion_[i];
    const D3DMATRIX &P=eye_now_[i].projection, &Q=eye_before_[i].projection;
    if (!motion_projection(P)) return false;
    const UINT w=stereo_.width,h=stereo_.height;
    bool made=false;
    if (!m.size(w,h,made,motion_out,depth_out)) return false;   // (drawn in place: the helper's pair)
    double now[16],before[16],from_now[16],from_before[16],relative[16];
    motion_load(eye_now_[i].view,now); motion_load(eye_before_[i].view,before);
    const bool invertible=motion_invert(now,from_now) && motion_invert(before,from_before);
    bool fresh=made || eye_before_[i].frame+1!=r_.frame || !motion_projection(Q) || !invertible ||
        scenery_->registry.epoch!=eye_motion_epoch_ || fresh_asked;
    if (!fresh) {   // a jump (a teleport, a zone-in, a recentre): more than 10 units at once
        const double dx=from_now[12]-from_before[12],dy=from_now[13]-from_before[13],dz=from_now[14]-from_before[14];
        fresh=dx*dx+dy*dy+dz*dz>100.0;
    }
    if (invertible) motion_multiply(from_now,before,relative);
    MotionFrame f{};
    const float size[4]{float(w),float(h),1.f/w,1.f/h}, projection[4]{P._11,P._22,P._31,P._32};
    memcpy(f.size,size,sizeof size); memcpy(f.projection,projection,sizeof projection);
    f.depth_map[0]=P._43; f.depth_map[1]=P._34*P._33; f.depth_map[2]=P._34; f.depth_map[3]=fresh ? 1.f : 0.f;
    for (int k=0;k<16;++k) (&f.relative._11)[k]=fresh || !invertible ? (k%5==0 ? 1.f : 0.f) : float(relative[k]);
    memcpy(&f.previous_projection,fresh ? &P : &Q,64);
    f.view[0]=eyes_check_view() ? float(look_used_.view) : 0.f; f.view[1]=1; f.view[2]=0;
    f.jitter[0]=eye_jitter_[0]; f.jitter[1]=eye_jitter_[1];   // the shift this frame's eye draws took
    const DXGI_FORMAT df=stereo_.depth_format();
    f.view[3]=df==DXGI_FORMAT_D16_UNORM ? 1.f/65535 : 1.f/16777216;
    static const std::vector<MotionDraw> none;
    const std::vector<MotionDraw> &draws=fresh ? none : motion_sink_.draws;
    flush_ui();
    if (!m.prepare(f,draws,eye_now_[i].vp,eye_before_[i].vp,motion_sink_.cut_samplers)) return false;
    r_.ensure_open();
    r_.transition(eye_depth_copy_[i].Get(),eye_depth_state_[i],D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    m.camera(r_.srv_cpu.at(eye_depth_srv_[i]));
    m.replay(draws);
    if (eyes_check_view()) {   // the check view over the eye's colour copy
        LookLink::Textures *set=i ? helper_tex_.right.get() : &helper_tex_;
        D3D12_RESOURCE_STATES colour=D3D12_RESOURCE_STATE_COMMON;
        r_.transition(set->colour.Get(),colour,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        eye_view_[i]=m.view(f,r_.srv_cpu.at(eye_colour_srv_[i]));
        r_.transition(set->colour.Get(),colour,D3D12_RESOURCE_STATE_COMMON);
        eye_view_frame_[i]=r_.frame;
    }
    invalidate_owned_state();
    reset=fresh;
    return m.hand_over();
}

// Whether this frame's cut can go through the helper (nullptr), or why not.
const char *eyes_gate() {
    const char *why=nullptr;
    if (!helper_tex_.generation || !helper_tex_.right) return "the helper has no pictures for the eyes yet";
    if (helper_size_[0]!=stereo_.width || helper_size_[1]!=stereo_.height || helper_result_[0]!=(stereo_.scaled() ? stereo_.out_width : stereo_.width) ||
        helper_result_[1]!=(stereo_.scaled() ? stereo_.out_height : stereo_.height)) return "the helper is opening new pictures";
    if (stereo_.format!=DXGI_FORMAT_B8G8R8A8_UNORM || helper_format_!=stereo_.format) return "the eyes' format is not one our passes draw";
    if (!look_passes_.ready() && (eye_passes_tried_ || (eye_passes_tried_=true,!look_passes_.init(r_)))) return "our copy passes could not be built (see the log)";
    if (!eyes_depth_ready()) return "the eyes' depth could not be copied (its format)";
    // (As flat's: in a mode that upscales, DLSS made first; until then the eyes resized, eyes_resize_out.)
    if (!helper_usable(why)) return why;
    return nullptr;
}
void eyes_drop_names() {
    for (unsigned i=0;i<2;++i) {
        eye_names_[i].Reset();
        if (eye_names_depth_[i]) r_.release_later(eye_names_depth_[i].Detach());
        if (eye_names_dsv_[i]!=UINT_MAX) r_.dsv_cpu.release(eye_names_dsv_[i]);
        eye_names_dsv_[i]=UINT_MAX; eye_names_depth_state_[i]=D3D12_RESOURCE_STATE_COMMON; eye_names_frame_[i]=UINT64_MAX;
    }
}
// For eye `i`: its names layer as the target its name draws take, cleared and its depth copied
// from the eye's at the frame's first call. False (the target untouched): names go into the eye as before, because the
// look is not drawn there this frame.
bool eyes_names_target(unsigned i,SceneryTarget &target) {
    if (i>1 || !look_in_eyes() || eyes_frame_!=r_.frame || eyes_cut_frame_==r_.frame || eyes_gate()) return false;
    // (Scaled: the names at the headset's size, their depth the eye's resampled by our depth pass, which is D24S8's.)
    const bool scaled=stereo_.scaled();
    if (scaled && stereo_.depth_format()!=DXGI_FORMAT_D24_UNORM_S8_UINT) return false;
    const UINT w=scaled ? stereo_.out_width : stereo_.width,h=scaled ? stereo_.out_height : stereo_.height;
    DXGI_FORMAT family,read;
    if (!eye_depth_formats(stereo_.depth_format(),family,read)) return false;
    if (eye_names_depth_[i]) {
        const auto d=eye_names_depth_[i]->GetDesc();
        if (d.Width!=w || d.Height!=h || d.Format!=family) eyes_drop_names();
    }
    if (!distortion_texture(eye_names_[i],w,h,D3DFMT_A8R8G8B8)) return false;
    if (!eye_names_depth_[i]) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width=w; d.Height=h; d.DepthOrArraySize=d.MipLevels=1;
        d.Format=family; d.SampleDesc.Count=1; d.Flags=D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
        if (FAILED(r_.dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&d,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&eye_names_depth_[i]))))
            return false;
        eye_names_depth_state_[i]=D3D12_RESOURCE_STATE_COMMON;
        eye_names_dsv_[i]=r_.dsv_cpu.alloc();
        if (eye_names_dsv_[i]==UINT_MAX) { eye_names_depth_[i].Reset(); return false; }
        D3D12_DEPTH_STENCIL_VIEW_DESC v{};
        v.Format=stereo_.depth_format(); v.ViewDimension=D3D12_DSV_DIMENSION_TEXTURE2D;
        r_.dev->CreateDepthStencilView(eye_names_depth_[i].Get(),&v,r_.dsv_cpu.at(eye_names_dsv_[i]));
    }
    Image &layer=static_cast<Texture8 *>(eye_names_[i].Get())->img;
    if (eye_names_frame_[i]!=r_.frame) {   // the frame's first names in this eye: the layer cleared, the eye's depth copied
        flush_ui();
        r_.ensure_open();
        D3D12_RESOURCE_STATES none=D3D12_RESOURCE_STATE_COMMON;
        if (!scaled) {
            if (!stereo_.copy_eye(i,nullptr,none,eye_names_depth_[i].Get(),eye_names_depth_state_[i])) return false;
            r_.transition(eye_names_depth_[i].Get(),eye_names_depth_state_[i],D3D12_RESOURCE_STATE_DEPTH_WRITE);
        } else {   // the eye's depth copied out, then resampled to the headset's size
            if (!eyes_depth_ready() || !stereo_.copy_eye(i,nullptr,none,eye_depth_copy_[i].Get(),eye_depth_state_[i])) return false;
            r_.transition(eye_depth_copy_[i].Get(),eye_depth_state_[i],D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            r_.transition(eye_names_depth_[i].Get(),eye_names_depth_state_[i],D3D12_RESOURCE_STATE_DEPTH_WRITE);
            look_passes_.depth(r_.dsv_cpu.at(eye_names_dsv_[i]),w,h,r_.srv_cpu.at(eye_depth_srv_[i]),stereo_.width,stereo_.height);
        }
        if (stereo_.depth_format()==DXGI_FORMAT_D24_UNORM_S8_UINT || stereo_.depth_format()==DXGI_FORMAT_D32_FLOAT_S8X24_UINT)
            r_.list->ClearDepthStencilView(r_.dsv_cpu.at(eye_names_dsv_[i]),D3D12_CLEAR_FLAG_STENCIL,1,0,0,nullptr);   // (depth alone was copied)
        r_.transition(layer.res,layer.state,D3D12_RESOURCE_STATE_RENDER_TARGET);
        const float clear[4]{};
        r_.list->ClearRenderTargetView(layer.rtv_handle(this,0),clear,0,nullptr);
        invalidate_owned_state();
        eye_names_frame_[i]=r_.frame;
    }
    r_.transition(layer.res,layer.state,D3D12_RESOURCE_STATE_RENDER_TARGET);
    r_.transition(eye_names_depth_[i].Get(),eye_names_depth_state_[i],D3D12_RESOURCE_STATE_DEPTH_WRITE);
    target.rtv=layer.rtv_handle(this,0); target.dsv=r_.dsv_cpu.at(eye_names_dsv_[i]);
    target.color=DXGI_FORMAT_B8G8R8A8_UNORM; target.depth=stereo_.depth_format();
    target.width=w; target.height=h;
    return true;
}

// A label (a name, a damage number, the target arrow: VrLabels, VrCursor) while the look is drawn in the eyes: into the
// flat picture as the game draws it, and as a card into each eye's names layer. Into the eyes' own pictures it would be
// lit, shadowed and upscaled with the world.
bool label_flat_=false, label_layer_=false;
D3DMATRIX label_layer_clip_{};
// The eyes' copies of the labels wait and go into each eye's names layer together (eyes_label_flush: at the cut, or first
// when a texture a waiting label reads is about to change): one target for each eye's run of labels. Drawn one by one,
// each label switched targets three times (the flat window, then each eye's layer), which cost the card about 16 us a
// label draw: 9.5 ms a frame among 21 names in the headset.
struct EyeLabel {
    DWORD rs[256], tss[8][32]; IDirect3DBaseTexture8 *tex[8]; DWORD vs, ps; D3DVIEWPORT8 vp; D3DMATRIX from_screen;
    D3DPRIMITIVETYPE type; UINT prims, stride; size_t offset;
};
std::vector<EyeLabel> eye_labels_;
std::vector<uint8_t> eye_label_bytes_;
bool eye_labels_flushing_=false;
uint64_t eye_label_flushes_=0, eye_labels_drawn_=0;
bool eyes_label_draw(D3DPRIMITIVETYPE type,UINT prims,const void *data,UINT stride) {
    if (label_flat_ || label_layer_ || independent_view_target_ || recording_ || (!vr_cursor_draw_ && !vr_labels_.active()) ||
        (vs_ & D3DFVF_POSITION_MASK)!=D3DFVF_XYZRHW || !look_in_eyes() || !prepare_stereo_label()) return false;
    // The frame's first: what the eyes still have to draw comes before their depth is copied.
    if (eye_names_frame_[0]!=r_.frame || eye_names_frame_[1]!=r_.frame) { if (r_.eye_commands) r_.submit(); r_.ensure_open(); }
    // Once both layers are ready this frame, the later labels skip the two checks (each asks whether the helper is still
    // running: 2 to 3 us); eyes_label_flush checks again before they are drawn.
    const bool ready=eye_names_frame_[0]==r_.frame && eye_names_frame_[1]==r_.frame && eyes_frame_==r_.frame && eyes_cut_frame_!=r_.frame;
    SceneryTarget target[2];
    if (!ready && (!eyes_names_target(0,target[0]) || !eyes_names_target(1,target[1]))) return false;
    label_flat_=true; draw_up(type,prims,data,stride); label_flat_=false;
    EyeLabel l;
    memcpy(l.rs,rs_,sizeof l.rs); memcpy(l.tss,tss_,sizeof l.tss);
    for (unsigned k=0;k<8;++k) { l.tex[k]=tex_[k]; if (l.tex[k]) l.tex[k]->AddRef(); }
    l.vs=vs_; l.ps=ps_; l.vp=vp_; l.from_screen=stereo_label_from_screen_;
    l.type=type; l.prims=prims; l.stride=stride; l.offset=eye_label_bytes_.size();
    const auto *bytes=static_cast<const uint8_t *>(data);
    eye_label_bytes_.insert(eye_label_bytes_.end(),bytes,bytes+size_t(index_count(type,prims))*stride);
    eye_labels_.push_back(l);
    return true;
}
// Whether a waiting label reads this image (a texture about to be written, or drawn into): then they go first.
void eyes_label_hazard(const Image *image) {
    if (eye_labels_.empty() || eye_labels_flushing_ || !image) return;
    for (const auto &l:eye_labels_) for (auto *t:l.tex) if (t && image_of(t)==image) { eyes_label_flush(); return; }
}
void eyes_label_drop() {
    for (auto &l:eye_labels_) for (auto *t:l.tex) if (t) t->Release();
    eye_labels_.clear(); eye_label_bytes_.clear();
}
void eyes_label_flush() {
    if (eye_labels_.empty() || eye_labels_flushing_) return;
    eye_labels_flushing_=true;
    flush_ui();
    SceneryTarget target[2];
    if (eyes_names_target(0,target[0]) && eyes_names_target(1,target[1])) {
        DWORD saved_rs[256],saved_tss[8][32]; memcpy(saved_rs,rs_,sizeof rs_); memcpy(saved_tss,tss_,sizeof tss_);
        IDirect3DBaseTexture8 *saved_tex[8]; memcpy(saved_tex,tex_,sizeof tex_);
        for (auto *t:saved_tex) if (t) t->AddRef();
        const DWORD saved_vs=vs_,saved_ps=ps_; const D3DVIEWPORT8 saved_vp=vp_;
        label_layer_=true;
        for (unsigned i=0;i<2;++i) {
            bool first=true;
            for (const auto &l:eye_labels_) {
                memcpy(rs_,l.rs,sizeof rs_); memcpy(tss_,l.tss,sizeof tss_);
                for (unsigned k=0;k<8;++k) SetTexture(k,l.tex[k]);
                vs_=l.vs; ps_=l.ps; vp_=l.vp;
                // (At the eyes' size its picture is enlarged, and no DLSS smooths it here: never by whole texels.)
                if (tss_[0][D3DTSS_MAGFILTER]<D3DTEXF_LINEAR) tss_[0][D3DTSS_MAGFILTER]=D3DTEXF_LINEAR;
                using namespace DirectX;
                XMStoreFloat4x4(reinterpret_cast<XMFLOAT4X4 *>(&label_layer_clip_),
                    XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&l.from_screen))*XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&stereo_.plain_clip(i))));
                independent_view_target_=&target[i];
                dirty_|=first ? DIRTY_ALL : (DIRTY_ALL & ~DIRTY_RT);   // (the eye's layer bound once)
                first=false;
                draw_up(l.type,l.prims,eye_label_bytes_.data()+l.offset,l.stride);
                ++stereo_.label_commands; ++eye_labels_drawn_;
            }
        }
        label_layer_=false; independent_view_target_=nullptr;
        memcpy(rs_,saved_rs,sizeof rs_); memcpy(tss_,saved_tss,sizeof tss_);
        for (unsigned k=0;k<8;++k) { SetTexture(k,saved_tex[k]); if (saved_tex[k]) saved_tex[k]->Release(); }
        vs_=saved_vs; ps_=saved_ps; vp_=saved_vp;
        invalidate_owned_state();
        ++eye_label_flushes_;
    }
    eyes_label_drop();
    eye_labels_flushing_=false;
}

// At the game's final copy (screen_copy): the eyes' screen tint (fades) is kept for this frame's cut instead of mirrored
// onto them now, when the cut can go through; false: mirror it now (as before).
DWORD eyes_tint_=0x808080;
uint64_t eyes_tint_frame_=UINT64_MAX;
bool eyes_defer_tint(DWORD color) {
    if (!look_in_eyes() || eyes_frame_!=r_.frame || eyes_gate()) return false;
    eyes_tint_=color; eyes_tint_frame_=r_.frame;
    return true;
}
// At Present, before the eyes go to the presenter: both eyes through the helper and back, the names laid over and the
// game's tint applied after (as flat's window: names, then the game's colour multiply). Nothing happens unless our
// scenery drew both eyes for the look this frame and the helper has the eyes' pictures.
void eyes_cut() {
    eyes_cut_look();
    // DLSS upscaling: the headset gets this frame's eyes resized whenever the look did not fill its picture (off, not
    // drawn for it this frame, or the helper not taking it).
    if (stereo_.scaled() && stereo_.out_frame()!=r_.frame) eyes_resize_out();
}
void eyes_cut_look() {
    if (!look_in_eyes() || eyes_frame_!=r_.frame || eyes_cut_frame_==r_.frame) return;   // (once a frame)
    eyes_cut_frame_=r_.frame;
    const char *why=nullptr;
    const UINT w=stereo_.width,h=stereo_.height;
    if (!(why=eyes_gate())) {
        flush_ui();
        // The cut's GPU work starts here, after the eyes' pending game draws: gpu_mark submits them first, as the first
        // copy_eye transition below would (they run after the main list in a submission). So VR gpu_handoff_ms no
        // longer includes them; they are in gpu_precut_ms.
        if (r_.frame_times) { r_.gpu_mark(FrameTimes::CutBegin); r_.frame_times->gpu_mark(r_.list,FrameTimes::HandoffBegin); }
        r_.ensure_open();
        LookLink::Textures *sets[2]{&helper_tex_,helper_tex_.right.get()};
        bool copied=true;
        for (unsigned i=0;i<2 && copied;++i) {
            D3D12_RESOURCE_STATES colour=D3D12_RESOURCE_STATE_COMMON;
            copied=stereo_.copy_eye(i,sets[i]->colour.Get(),colour,eye_depth_copy_[i].Get(),eye_depth_state_[i]);
            r_.transition(sets[i]->colour.Get(),colour,D3D12_RESOURCE_STATE_COMMON);
        }
        // Path tracing, no effect this frame: no copies, the colours are the pictures (look::TracedBefore unset). One eye's
        // taken alone (a glowing body's ring in that eye only): the other's too, so the pair is this frame's.
        if (copied && (eye_before_frame_[0]==r_.frame || eye_before_frame_[1]==r_.frame)) eyes_copy_before();
        if (copied) eyes_effects_mask();  // DLSS's effects mask in each eye (clear without effects)
        if (!copied) why="the eyes could not be copied out";
        else {
            look::Slot slot{};
            bool reset[2]{true,true}, motion[2]{false,false}, sun[2]{false,false}, own[2]{false,false};
            float lamps[2]{0,0};
            const bool fresh_asked=motion_fresh_!=nullptr;   // (the flat cut, which takes it there, never runs in VR)
            motion_fresh_=nullptr;
            // (VR's gpu_motion_ms: both eyes' motion passes and their sun pictures' copies out; the eyes' copies before)
            if (r_.frame_times) { r_.ensure_open(); r_.frame_times->gpu_mark(r_.list,FrameTimes::MotionBegin); }
            // (Both eyes' sun pictures are the helper's own, a slice each, handed over at once.)
            const bool handed_sun=look_used_.sun && helper_tex_.sun_term && eyes_sun_frame_==r_.frame && sun_light_frame_==r_.frame &&
                eye_sun_.hand_over(helper_tex_.generation,w,h,r_.frame);
            for (unsigned i=0;i<2;++i) {
                motion[i]=eyes_motion(i,sets[i]->motion.Get(),sets[i]->depth.Get(),fresh_asked,reset[i]);
                sun[i]=handed_sun && motion[i];
                own[i]=sun[i] && eye_sun_.own(r_.frame);
                lamps[i]=own[i] && eye_sun_.lamps(r_.frame) ? look_lamp_direct(look_used_.lamp_strength) : 0.f;
            }
            if (r_.frame_times) { r_.ensure_open(); r_.frame_times->gpu_mark(r_.list,FrameTimes::MotionEnd); }
            eye_motion_epoch_=scenery_->registry.epoch;
            if (motion[0] && motion[1]) {   // spacewarp's inputs (Present hands them to the producer): the pair DLSS is given
                for (unsigned i=0;i<2;++i) {
                    vr_warp_.depth[i]=sets[i]->depth.Get(); vr_warp_.motion[i]=sets[i]->motion.Get();
                    vr_warp_.valid[i]=!reset[i];
                    const D3DMATRIX &P=eye_now_[i].projection;
                    const float p[8]{P._11,P._22,P._31,P._32,P._33,P._34,P._43,0};
                    memcpy(vr_warp_.projection[i],p,sizeof p);
                }
                vr_warp_.width=w; vr_warp_.height=h; vr_warp_frame_=r_.frame;
            }
            vr_warp_.names[0]=vr_warp_.names[1]=nullptr;
            motion_sink_.draws.clear();
            // Back into each eye through our window pass (at the headset's size when scaled), the names over it, then the
            // game's tint (MODULATE2X: twice its colour; the neutral grey is exactly none, as the mirror skips it).
            const DWORD tint=eyes_tint_frame_==r_.frame ? eyes_tint_ : 0x808080;
            const float tint_rgb[3]{float((tint>>16)&255)*2/255,float((tint>>8)&255)*2/255,float(tint&255)*2/255};
            const bool tinted=(tint&0xffffff)!=0x808080;
            // Spacewarp: the names go to the headset program as a layer of their own, laid over each eye after the world in it is
            // moved (they have no depth or motion of their own in the eyes); not under a tint (a fade's, over both).
            const bool names_apart=look_.vr_spacewarp && motion[0] && motion[1] && !tinted && stereo_.producer.warp_fits(w,h);
            const auto back=[&](unsigned i,D3D12_CPU_DESCRIPTOR_HANDLE source,UINT sw,UINT sh) {
                const UINT ow=stereo_.scaled() ? stereo_.out_width : w, oh=stereo_.scaled() ? stereo_.out_height : h;
                D3D12_CPU_DESCRIPTOR_HANDLE target{}, names{};
                const bool named=eye_names_frame_[i]==r_.frame && eye_names_[i];
                if (named) {   // this frame's names over the lit picture
                    Image &layer=static_cast<Texture8 *>(eye_names_[i].Get())->img;
                    r_.transition(layer.res,layer.state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                    names=r_.srv_cpu.at(layer.srv);
                    if (names_apart) { vr_warp_.names[i]=layer.res; vr_warp_.names_state[i]=&layer.state; }
                }
                if (stereo_.out_target(i,target))
                    look_passes_.window(target,ow,oh,source,sw,sh,named && !names_apart ? &names : nullptr,sw!=ow || sh!=oh,tinted ? tint_rgb : nullptr,
                        eye_view_frame_[i]==r_.frame ? 0.f : look_used_.sharpen);   // (sharpened as flat's, after DLSS; not a check view)
            };
            if (eye_view_frame_[0]==r_.frame && eye_view_frame_[1]==r_.frame) {
                // A check view of the motion pass in the picture's place (as flat's: no hand-off meanwhile).
                for (unsigned i=0;i<2;++i) back(i,eye_view_[i],w,h);
                invalidate_owned_state();
                stereo_.mark_out(r_.frame);
                sun_body_pool_.idle(r_.frame);
                bounce_ff_frame_=UINT64_MAX;
                why="in use";
            } else {
                const auto camera=[&](unsigned i,float *view,float *projection,float *previous_view,float *previous_projection) {
                    memcpy(view,&eye_now_[i].view,64); memcpy(projection,&eye_now_[i].projection,64);
                    const bool had=eye_before_[i].frame!=UINT64_MAX;
                    memcpy(previous_view,had ? &eye_before_[i].view : &eye_now_[i].view,64);
                    memcpy(previous_projection,had ? &eye_before_[i].projection : &eye_now_[i].projection,64);
                };
                camera(0,slot.view,slot.projection,slot.previous_view,slot.previous_projection);
                slot.motion_valid=motion[0]; slot.sun=sun[0]; slot.sun_own=own[0]; slot.lamp_direct=lamps[0];
                helper_slot_fill(slot,w,h,eye_jitter_,stereo_.depth_format()==DXGI_FORMAT_D16_UNORM,reset[0],eye_sun_);   // (both eyes' shift the same)
                auto &e=slot.right;
                camera(1,e.view,e.projection,e.previous_view,e.previous_projection);
                e.motion_valid=motion[1]; e.reset=reset[1] || !motion[1] || helper_last_frame_+1!=r_.frame;
                e.sun=sun[1]; e.sun_own=own[1]; e.lamp_direct=lamps[1]; e.present=1;
                memcpy(e.jitter,slot.jitter,sizeof e.jitter); memcpy(e.sun_jitter,slot.sun_jitter,sizeof e.sun_jitter);
                const bool handed=r_.hand_off(slot);
                r_.ensure_open();
                if (handed) {
                    helper_after_hand_off(slot);
                    const UINT srvs[2]{helper_result_srv_,helper_result_srv_right_};   // (the headset's size when scaled)
                    for (unsigned i=0;i<2;++i) {
                        D3D12_RESOURCE_STATES state=D3D12_RESOURCE_STATE_COMMON;
                        r_.transition(sets[i]->result.Get(),state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                        back(i,r_.srv_cpu.at(srvs[i]),helper_result_[0],helper_result_[1]);
                        r_.transition(sets[i]->result.Get(),state,D3D12_RESOURCE_STATE_COMMON);
                    }
                    if (r_.frame_times) { r_.ensure_open(); r_.frame_times->gpu_mark(r_.list,FrameTimes::WindowEnd); }   // (then the export, the present copy)
                    invalidate_owned_state();
                    stereo_.mark_out(r_.frame);
                }
                why=handed ? "in use" : "stopped after a failure";
            }
        }
    }
    // A tint kept for a cut that did not go through: mirrored now, as the final copy would have.
    if (strcmp(why,"in use") && eyes_tint_frame_==r_.frame) mirror_screen_copy(eyes_tint_);
    if (strcmp(why,eyes_gate_)) {
        eyes_gate_=why;
        log("native: look in the eyes: %s from frame %llu (%ux%u each)",why,static_cast<unsigned long long>(r_.frame),w,h);
    }
}

// Path tracing in the eyes, and DLSS's effects mask there: each eye's picture into its set's own "before" (look_link.cpp),
// once a frame, at the game's first effect draw into the eyes (Device::prepare, as flat's look_effects_before; `effect`);
// a frame without effects takes none (the cut only finishes a pair one eye of which was taken alone). The helper lays
// what the effects added over its traced light, as in flat; the mask is where the finished eye differs from it
// (eyes_effects_mask).
// `only` (0 or 1): that eye alone, now, before a glowing body's ring goes into it (look_glow_before). Our scenery draws
// the eyes' characters one eye after the other, before eyes_frame_ is marked, so a copy of both waited past the ring: the
// ring was in the picture before effects, and path tracing took it off wherever it traced (all but the sky).
// (Flat's twin: look_effects_before, look_helper.inl. A change to when the copy is taken goes into both.)
uint64_t eye_before_frame_[2]{UINT64_MAX,UINT64_MAX};
bool eyes_effects_wanted() const {
    return look_used_.dlss_effects && helper_tex_.effects && helper_tex_.right && helper_tex_.right->effects;
}
void eyes_copy_before(bool effect=false, unsigned only=2) {
    if (effect) effects_seen_frame_=r_.frame;
    if (effects_before_frame_==r_.frame || !look_in_eyes() || (only>1 && eyes_frame_!=r_.frame) || !(look_traced_wanted() || eyes_effects_wanted()) ||
        !helper_tex_.before || !helper_tex_.right || !helper_tex_.right->before || eyes_gate()) return;
    if (r_.eye_commands) r_.submit();   // (what the eyes still have to draw comes before the copies)
    r_.ensure_open();
    LookLink::Textures *sets[2]{&helper_tex_,helper_tex_.right.get()};
    for (unsigned i=0;i<2;++i) {
        if ((only<2 && i!=only) || eye_before_frame_[i]==r_.frame) continue;
        D3D12_RESOURCE_STATES before=D3D12_RESOURCE_STATE_COMMON, none=D3D12_RESOURCE_STATE_COMMON;
        const bool copied=stereo_.copy_eye(i,sets[i]->before.Get(),before,nullptr,none);
        r_.transition(sets[i]->before.Get(),before,D3D12_RESOURCE_STATE_COMMON);
        if (!copied) return;
        eye_before_frame_[i]=r_.frame;
    }
    invalidate_owned_state();
    if (eye_before_frame_[0]==r_.frame && eye_before_frame_[1]==r_.frame) effects_before_frame_=r_.frame;
}
// DLSS's effects mask in each eye (flat's effects_mask_pass): where the eye as finished (its colour copy, this frame's cut)
// differs from it before the frame's first effect, DLSS follows this frame; no effect this frame, or the mask off: clear.
// (Flat's twin: effects_mask_pass, look_helper.inl. A change to when the mask is drawn goes into both.)
UINT eye_effects_before_srv_[2]{UINT_MAX,UINT_MAX}, eye_effects_rtv_[2]{UINT_MAX,UINT_MAX};
uint64_t eye_effects_generation_=0;
void eyes_effects_mask() {
    LookLink::Textures *sets[2]{&helper_tex_,helper_tex_.right.get()};
    if (!sets[1] || !sets[0]->effects || !sets[1]->effects || !look_passes_.ready()) return;
    if (eye_effects_generation_!=helper_tex_.generation) {
        for (unsigned i=0;i<2;++i) {
            if (eye_effects_before_srv_[i]==UINT_MAX) eye_effects_before_srv_[i]=r_.srv_cpu.alloc();
            if (eye_effects_rtv_[i]==UINT_MAX) eye_effects_rtv_[i]=r_.rtv_cpu.alloc();
            if (eye_effects_before_srv_[i]==UINT_MAX || eye_effects_rtv_[i]==UINT_MAX) return;
            if (sets[i]->before) r_.dev->CreateShaderResourceView(sets[i]->before.Get(),nullptr,r_.srv_cpu.at(eye_effects_before_srv_[i]));
            r_.dev->CreateRenderTargetView(sets[i]->effects.Get(),nullptr,r_.rtv_cpu.at(eye_effects_rtv_[i]));
        }
        eye_effects_generation_=helper_tex_.generation;
    }
    const bool effects=effects_before_frame_==r_.frame && effects_seen_frame_==r_.frame && look_used_.dlss_effects &&
        sets[0]->before && sets[1]->before;
    r_.ensure_open();
    for (unsigned i=0;i<2;++i) {
        D3D12_RESOURCE_STATES mask=D3D12_RESOURCE_STATE_COMMON;
        r_.transition(sets[i]->effects.Get(),mask,D3D12_RESOURCE_STATE_RENDER_TARGET);
        const auto rtv=r_.rtv_cpu.at(eye_effects_rtv_[i]);
        bool drawn=false;
        if (effects) {
            D3D12_RESOURCE_STATES before=D3D12_RESOURCE_STATE_COMMON, colour=D3D12_RESOURCE_STATE_COMMON;
            r_.transition(sets[i]->before.Get(),before,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            r_.transition(sets[i]->colour.Get(),colour,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            // (the eye's own depth copy, taken with its colour: no mask on the sky)
            const bool depth=eye_depth_copy_[i] && eye_depth_srv_[i]!=UINT_MAX;
            D3D12_CPU_DESCRIPTOR_HANDLE depth_view{};
            if (depth) {
                r_.transition(eye_depth_copy_[i].Get(),eye_depth_state_[i],D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                depth_view=r_.srv_cpu.at(eye_depth_srv_[i]);
            }
            drawn=look_passes_.mask(rtv,helper_size_[0],helper_size_[1],r_.srv_cpu.at(eye_colour_srv_[i]),r_.srv_cpu.at(eye_effects_before_srv_[i]),4.f,
                depth ? &depth_view : nullptr,depth ? stereo_.width : 0,depth ? stereo_.height : 0);
            r_.transition(sets[i]->colour.Get(),colour,D3D12_RESOURCE_STATE_COMMON);
            r_.transition(sets[i]->before.Get(),before,D3D12_RESOURCE_STATE_COMMON);
        }
        if (!drawn) { const float zero[4]{}; r_.list->ClearRenderTargetView(rtv,zero,0,nullptr); }
        r_.transition(sets[i]->effects.Get(),mask,D3D12_RESOURCE_STATE_COMMON);
        if (i==0) { effects_masked_+=drawn; ++effects_handoffs_; }
    }
    invalidate_owned_state();
    if (effects_handoffs_>=600) {
        log("native: DLSS effects mask in the eyes: %u of the last 600 hand-offs had effects (a mask drawn)",effects_masked_);
        effects_masked_=effects_handoffs_=0;
    }
}

// DLSS upscaling without this frame's cut (the helper not ready, a frame it did not take): the eyes resized into the
// headset's picture by our window pass (sharp), each eye through a plain copy our pass can read.
Microsoft::WRL::ComPtr<IDirect3DTexture8> eye_plain_[2];
void eyes_resize_out() {
    if (stereo_.format!=DXGI_FORMAT_B8G8R8A8_UNORM) return;   // (our window pass draws B8G8R8A8 alone; such eyes are never drawn smaller)
    if (!look_passes_.ready() && (eye_passes_tried_ || (eye_passes_tried_=true,!look_passes_.init(r_)))) return;
    flush_ui();
    r_.ensure_open();
    bool ok=true;
    for (unsigned i=0;i<2 && ok;++i) {
        if (!distortion_texture(eye_plain_[i],stereo_.width,stereo_.height,D3DFMT_A8R8G8B8)) { ok=false; break; }
        Image &plain=static_cast<Texture8 *>(eye_plain_[i].Get())->img;
        D3D12_RESOURCE_STATES none=D3D12_RESOURCE_STATE_COMMON;
        if (!stereo_.copy_eye(i,plain.res,plain.state,nullptr,none)) { ok=false; break; }
        r_.transition(plain.res,plain.state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        D3D12_CPU_DESCRIPTOR_HANDLE target{};
        if (!stereo_.out_target(i,target)) { ok=false; break; }
        look_passes_.window(target,stereo_.out_width,stereo_.out_height,r_.srv_cpu.at(plain.srv),stereo_.width,stereo_.height,nullptr,true);
    }
    invalidate_owned_state();
    if (ok) stereo_.mark_out(r_.frame);
}

// At Present, in VR (helper_frame_end): the helper's pictures for both eyes at the eyes' size (a generation of two
// views), remade when the eyes' size, format or DLSS's mode change. (Flat's twin: the end of helper_frame_end,
// look_helper.inl. A change to DLSS's mode, the keys or the test for new pictures goes into both.)
void eyes_publish(const LookOptions &want) {
    LookLink &link=r_.look_link;
    if (link.state()!=LookLink::Starting && link.state()!=LookLink::Ready) return;
    const UINT w=stereo_.width,h=stereo_.height;
    const DXGI_FORMAT format=stereo_.format;
    if (!w || !h) return;
    if (format!=DXGI_FORMAT_B8G8R8A8_UNORM) {   // (our window pass draws B8G8R8A8 alone)
        if (helper_tex_.right) helper_drop();
        if (!eyes_format_said_) { eyes_format_said_=true; log("native: look in the eyes: the eyes' format %d is not one our passes draw; the eyes as before",int(format)); }
        return;
    }
    // DLSS in the eyes: the mode chosen (an upscaling one draws the eyes smaller: eyes_shift_frame), or DLAA while it is
    // off once asked for (so switching it back on is instant). The result: the headset's size.
    const uint32_t mode=want.dlss ? want.dlss : helper_sr_armed_ && look_.dlss_last==DlssDlaa ? uint32_t(DlssDlaa) : 0u;
    if (look_dlss_upscales(mode)!=stereo_.scaled()) return;   // (the eyes get their size for this mode first)
    if (stereo_.scaled()) {   // ... the size itself, from one upscaling mode to another (eyes_shift_frame, at the next frame)
        uint32_t rw=0,rh=0;   // (before, DLSS and Ray Reconstruction were made at the eyes' old size, then again a frame later)
        look_dlss_render_size(mode,stereo_.out_width,stereo_.out_height,rw,rh);
        const float scale=float(rw)/float(stereo_.out_width);   // (StereoViews::begin_frame's sizes from it)
        if (w!=UINT(stereo_.out_width*scale+.5f) || h!=UINT(stereo_.out_height*scale+.5f)) return;
    }
    const UINT ow=stereo_.scaled() ? stereo_.out_width : w, oh=stereo_.scaled() ? stereo_.out_height : h;
    // Path tracing in the eyes (version 39): Ray Reconstruction for each eye is made with the pictures, as flat's.
    uint32_t sun=0;   // (the light's parts as flat's: look_helper.inl's helper_light_key)
    const uint32_t traced_key=(want.traced && mode ? 2u | (want.traced_preset&3u)<<4 |
        (want.traced_regen && want.upscaler==UpscalerFsr ? look::GenerationRegen : 0u) : 0u) | helper_light_key(want,sun) |   // (AMD's Ray Regeneration: with FSR)
        (look_rt_mirrors_in(want) ? look::GenerationMirrors : 0u);   // (ray tracing's reflections: their grain remover's pictures)
    if (helper_tex_.generation && helper_tex_.right && helper_size_[0]==w && helper_size_[1]==h && helper_result_[0]==ow &&
        helper_result_[1]==oh && helper_format_==format && helper_sr_mode_==mode && !helper_sr_retry_ && helper_sr_published_==helper_sr_armed_ &&
        helper_traced_key_==traced_key && helper_upscaler_==want.upscaler && helper_sun_==sun) return;
    helper_drop();
    look::Generation g{};
    g.colour_format=format; g.render_width=w; g.render_height=h; g.result_width=ow; g.result_height=oh;
    g.result_format=DXGI_FORMAT_R8G8B8A8_UNORM;
    g.dlss=mode; g.sun=sun; g.views=2; g.before=traced_key | (want.upscaler==UpscalerFsr ? look::GenerationFsr : 0u);
    if (!link.publish(g,helper_tex_) || !helper_tex_.right) return;
    helper_traced_key_=traced_key; helper_sun_=sun; helper_upscaler_=want.upscaler;
    helper_size_[0]=w; helper_size_[1]=h; helper_result_[0]=ow; helper_result_[1]=oh; helper_format_=format; helper_sr_mode_=mode;
    helper_sr_published_=helper_sr_armed_; helper_sr_retry_=false;
    D3D12_SHADER_RESOURCE_VIEW_DESC s{};
    s.Format=DXGI_FORMAT_R8G8B8A8_UNORM; s.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;
    s.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; s.Texture2D.MipLevels=1;
    helper_result_srv_=r_.srv_cpu.alloc();
    helper_result_srv_right_=r_.srv_cpu.alloc();
    r_.dev->CreateShaderResourceView(helper_tex_.result.Get(),&s,r_.srv_cpu.at(helper_result_srv_));
    r_.dev->CreateShaderResourceView(helper_tex_.right->result.Get(),&s,r_.srv_cpu.at(helper_result_srv_right_));
    s.Format=format;   // the eyes' colour copies, for the check views (eyes_motion)
    for (unsigned i=0;i<2;++i) {
        eye_colour_srv_[i]=r_.srv_cpu.alloc();
        r_.dev->CreateShaderResourceView((i ? helper_tex_.right->colour : helper_tex_.colour).Get(),&s,r_.srv_cpu.at(eye_colour_srv_[i]));
    }
    if (!eyes_said_) { eyes_said_=true; log("native: look in the eyes: the look is drawn in the headset's eyes (the flat window shows the game's picture)"); }
    log("native: look in the eyes: shared pictures %ux%u for each eye, result %ux%u, %s mode %u (generation %llu)",w,h,ow,oh,upscaler_name(want.upscaler),mode,
        static_cast<unsigned long long>(helper_tex_.generation));
}
