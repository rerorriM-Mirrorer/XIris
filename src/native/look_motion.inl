// the motion picture, the "start fresh" signal and the check
// views, made at Stage 1's cut. Included inside Device after look_frame.inl. With the look or motion off nothing here runs
// beyond a flag test, and the game's drawing is never changed.
LookMotion motion_;
MotionSink motion_sink_;
struct MotionCamera { uint64_t frame=UINT64_MAX; D3DMATRIX view{}, projection{}; DirectX::XMFLOAT4X4 vp{}; };
MotionCamera motion_now_, motion_before_;      // this frame's main camera and the one before (zone-light frame entry)
bool motion_recording_=false;                  // our main view is drawing a body into the world picture
bool motion_tried_=false, motion_broken_=false;
bool motion_in_place_=false;                   // as last logged: drawn into the helper's shared pair, not pictures of our own
const char *motion_fresh_=nullptr;             // the next motion picture starts fresh, and why (settings, size, Reset)
char motion_jump_[160]{};                      // the camera's jump, when that is why
uint64_t motion_made_frame_=UINT64_MAX, motion_epoch_=UINT64_MAX;
bool motion_fresh_now_=false;                  // this frame's motion is zero: what is drawn starts fresh (Stage 4: DLSS reset)
double motion_step_[3]{};                      // last frame's camera step: turn (degrees), travel (units), field of view change
D3D12_CPU_DESCRIPTOR_HANDLE motion_view_srv_{};   // this frame's check view, at the world picture's size
uint64_t motion_kind_frame_=UINT64_MAX;
uint64_t rings_frame_=UINT64_MAX;              // other programs' outlines: the frame the rings' mask was drawn in
float ring_pixels_=0; uint32_t ring_samples_=0;   // and the largest ring asked for in it
uint64_t motion_frames_=0, motion_fresh_frames_=0, motion_replayed_[MotionKinds]{};
uint64_t motion_bodies_=0, motion_bodies_moved_=0, motion_bodies_unseen_=0, motion_bodies_cpu_=0;
// "motion stats N": the next N frames measured; with them the camera's largest steps and the fresh frames.
uint32_t motion_stats_left_=0;
bool motion_stats_primed_=false;               // the run's first frame kept last frame's picture
uint64_t motion_stats_unmeasured_=0, motion_stats_fresh_=0, motion_stats_bodies_[4]{}, motion_stats_replayed_[MotionKinds]{};
double motion_stats_steps_[3]{}, motion_stats_moving_=0;   // and the moving zone's largest travel in a frame
bool motion_stats_open_=false;
MotionStats motion_stats_{};

bool motion_on() const { return look_used_.look && look_used_.motion; }
MotionSink *motion_sink_now() { return motion_recording_ ? &motion_sink_ : nullptr; }
// Recording happens only for our main view's draws into the world picture and its depth, in a frame whose camera was
// captured.
bool motion_records() const {
    return motion_on() && motion_now_.frame==r_.frame && world_picture_ && world_depth_ && rt_ && rt_->img==world_picture_ &&
        ds_ && ds_->img==world_depth_;
}

// At the zone-light frame entry (after the sky, before any scenery): xf_[0]/xf_[1] are this frame's main camera, the
// one our scenery and characters draw with.
void motion_capture() {
    if (!motion_on() || motion_now_.frame==r_.frame) return;
    motion_before_=motion_now_;
    motion_now_.frame=r_.frame; motion_now_.view=xf_[0]; motion_now_.projection=xf_[1];
    DirectX::XMFLOAT4X4 v,p; memcpy(&v,&xf_[0],64); memcpy(&p,&xf_[1],64);
    DirectX::XMStoreFloat4x4(&motion_now_.vp,DirectX::XMLoadFloat4x4(&v)*DirectX::XMLoadFloat4x4(&p));
    motion_sink_.begin(r_.frame);
}
static void motion_load(const D3DMATRIX &m, double out[16]) { const float *f=&m._11; for (int i=0;i<16;++i) out[i]=f[i]; }
static void motion_multiply(const double a[16], const double b[16], double out[16]) {
    for (int r=0;r<4;++r) for (int c=0;c<4;++c) { double s=0; for (int k=0;k<4;++k) s+=a[r*4+k]*b[k*4+c]; out[r*4+c]=s; }
}
static bool motion_invert(const double m[16], double out[16]) {   // Gauss-Jordan with partial pivoting
    double a[4][8];
    for (int r=0;r<4;++r) for (int c=0;c<8;++c) a[r][c]=c<4 ? m[r*4+c] : (c-4==r ? 1 : 0);
    for (int c=0;c<4;++c) {
        int pivot=c;
        for (int r=c+1;r<4;++r) if (fabs(a[r][c])>fabs(a[pivot][c])) pivot=r;
        if (fabs(a[pivot][c])<1e-300) return false;
        if (pivot!=c) for (int k=0;k<8;++k) std::swap(a[c][k],a[pivot][k]);
        const double d=a[c][c];
        for (int k=0;k<8;++k) a[c][k]/=d;
        for (int r=0;r<4;++r) if (r!=c && a[r][c]!=0) { const double f=a[r][c]; for (int k=0;k<8;++k) a[r][k]-=f*a[c][k]; }
    }
    for (int r=0;r<4;++r) for (int c=0;c<4;++c) out[r*4+c]=a[r][c+4];
    return true;
}
// A perspective projection the camera pass can rebuild (FFXI's: right-handed, no skew, w from z alone).
static bool motion_projection(const D3DMATRIX &m) {
    return m._11!=0 && m._22!=0 && m._43!=0 && m._12==0 && m._13==0 && m._14==0 && m._21==0 && m._23==0 && m._24==0 &&
        m._41==0 && m._42==0 && m._44==0 && (m._34==1.f || m._34==-1.f);
}

// At the cut (the game's first final copy of the frame), before W is made: the motion picture of this frame, its check
// view, its statistics, and this frame's world picture kept for the next frame's error.
void motion_frame() {
    replay_flush();   // (spells' haze steps held: distort_replay.inl)
    motion_view_srv_={}; motion_fresh_now_=false;
    if (!motion_on()) return;
    if (!scenery_) return;   // (our scenery is off: native.m1_scenery)
    if (!motion_tried_) {
        motion_tried_=true; motion_broken_=!motion_.init(r_);
        log(motion_broken_ ? "native: motion: passes could not be built; no motion picture" : "native: motion: passes ready");
    }
    if (motion_broken_) return;
    if (motion_now_.frame!=r_.frame) return;   // (waiting for the game's camera)
    const D3DMATRIX &P=motion_now_.projection, &Q=motion_before_.projection;
    if (!motion_projection(P)) {   // (not a projection it can rebuild)
        motion_sink_.draws.clear(); return;
    }
    const UINT w=world_picture_->real_width(), h=world_picture_->real_height();
    bool made=false;
    // Motion and depth are drawn straight into the helper's shared pair once it has pictures open at this size (its last
    // job, and frame generation's evaluate, are behind our queue by then: the hand-off's wait, framegen_between_wait);
    // until then, and without the helper, into pictures of our own. Every pixel is drawn each frame, so a change of
    // pictures carries nothing over.
    const bool shared=r_.look_link.opened(helper_tex_.generation) && helper_size_[0]==w && helper_size_[1]==h;
    if (!motion_.size(w,h,made,shared ? helper_tex_.motion.Get() : nullptr,shared ? helper_tex_.depth.Get() : nullptr)) {
        motion_sink_.draws.clear(); return;
    }
    if (motion_.in_place()!=motion_in_place_) {
        motion_in_place_=!motion_in_place_;
        log("native: motion: drawn into %s from frame %llu",motion_in_place_ ? "the helper's shared pictures" : "pictures of our own",
            static_cast<unsigned long long>(r_.frame));
    }
    // Start fresh: no usable last frame, or a cut. A cut is a jump: a step far beyond the camera's step the frame before
    // (a continuous fast turn, pan or zoom is not one: the previous camera is kept, so its vectors are right).
    double now[16],before[16],from_now[16],from_before[16],relative[16];
    motion_load(motion_now_.view,now); motion_load(motion_before_.view,before);
    const bool invertible=motion_invert(now,from_now) && motion_invert(before,from_before);
    const char *fresh=motion_fresh_;
    if (!fresh && made) fresh="its pictures were made at a new size";
    if (!fresh && motion_before_.frame+1!=r_.frame) fresh="the camera was not seen last frame";
    if (!fresh && motion_made_frame_+1!=r_.frame) fresh="there was no motion picture last frame";
    if (!fresh && scenery_->registry.epoch!=motion_epoch_) fresh="a new zone";
    if (!fresh && (!motion_projection(Q) || !invertible)) fresh="last frame's camera cannot be rebuilt";
    double step[3]{};   // this frame's camera step, measured only against the frame just before in the same zone
    const bool consecutive=motion_before_.frame+1==r_.frame && scenery_->registry.epoch==motion_epoch_;
    if (invertible && motion_projection(Q)) motion_multiply(from_now,before,relative);
    if (invertible && motion_projection(Q) && consecutive) {
        const double dx=from_now[12]-from_before[12],dy=from_now[13]-from_before[13],dz=from_now[14]-from_before[14];
        step[0]=acos((std::max)(-1.0,(std::min)(1.0,(relative[0]+relative[5]+relative[10]-1)/2)))*57.29577951308232;
        step[1]=sqrt(dx*dx+dy*dy+dz*dz);
        step[2]=(std::max)(fabs(double(P._11)/Q._11-1),fabs(double(P._22)/Q._22-1));
        const double *last=motion_step_;
        if (!fresh && step[0]>15 && step[0]>3*last[0]+5)
            fresh=(snprintf(motion_jump_,sizeof motion_jump_,"the camera turned %.0f degrees at once (%.1f the frame before)",step[0],last[0]),motion_jump_);
        // Travel: more than 10 units at once. The game's camera pulls in by about 5 units in one frame when it meets a wall
        // while walking (an ordinary move the depth reprojection handles); teleports and zone-ins jump 20 units or more.
        else if (!fresh && step[1]>10 && step[1]>3*last[1]+1)
            fresh=(snprintf(motion_jump_,sizeof motion_jump_,"the camera moved %.1f units at once (%.2f the frame before)",step[1],last[1]),motion_jump_);
        else if (!fresh && step[2]>0.25 && step[2]>3*last[2]+0.05)
            fresh=(snprintf(motion_jump_,sizeof motion_jump_,"the field of view changed %.0f %% at once",100*step[2]),motion_jump_);
    }
    memcpy(motion_step_,step,sizeof step);
    motion_fresh_=nullptr;
    MotionFrame f{};
    const float size[4]{float(w),float(h),1.f/w,1.f/h}, projection[4]{P._11,P._22,P._31,P._32};
    memcpy(f.size,size,sizeof size); memcpy(f.projection,projection,sizeof projection);
    f.depth_map[0]=P._43; f.depth_map[1]=P._34*P._33; f.depth_map[2]=P._34; f.depth_map[3]=fresh ? 1.f : 0.f;
    for (int i=0;i<16;++i) (&f.relative._11)[i]=fresh || !invertible ? (i%5==0 ? 1.f : 0.f) : float(relative[i]);
    memcpy(&f.previous_projection,fresh ? &P : &Q,64);
    f.view[0]=float(look_used_.view); f.view[1]=1; f.view[2]=motion_.kept() ? 1.f : 0.f;
    // One step of the world depth (bias and tolerance are counted in them): 16-bit or 24-bit (and 32-bit float near 1).
    f.view[3]=world_depth_->format==D3DFMT_D16 || world_depth_->format==D3DFMT_D16_LOCKABLE ? 1.f/65535 : 1.f/16777216;
    // the camera shift this frame's world draws took, and the one the kept picture was drawn with.
    f.jitter[0]=jitter_now_[0]; f.jitter[1]=jitter_now_[1];
    f.jitter[2]=motion_.kept() ? motion_.kept_jitter()[0] : 0.f; f.jitter[3]=motion_.kept() ? motion_.kept_jitter()[1] : 0.f;
    if (fresh) motion_sink_.draws.clear();
    flush_ui();
    if (!motion_.prepare(f,motion_sink_.draws,motion_now_.vp,motion_before_.vp,motion_sink_.cut_samplers)) {   // uploads first: one may submit the list
        motion_sink_.draws.clear(); return;
    }
    r_.ensure_open();
    if (r_.frame_times) r_.frame_times->gpu_mark(r_.list,FrameTimes::MotionBegin);
    const auto reading=D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    r_.transition(world_depth_->res,world_depth_->state,reading);
    r_.transition(world_picture_->res,world_picture_->state,reading);
    const auto world=r_.srv_cpu.at(world_picture_->srv);
    motion_.camera(r_.srv_cpu.at(world_depth_->srv));
    size_t replayed[MotionKinds]{};
    for (const auto &d:motion_sink_.draws) ++replayed[d.kind];
    motion_.replay(motion_sink_.draws);
    motion_kind_frame_=r_.frame;   // (the kind picture is this frame's: the outlines read it)
    // Other programs' outlines (actor_outlines.hpp): the bodies they asked for, into the rings' mask; W draws the rings.
    if (motion_.rings(motion_sink_.rings,motion_now_.vp,r_.srv_cpu.at(world_depth_->srv),backbuffer_->width(),backbuffer_->height())) {
        rings_frame_=r_.frame; ring_pixels_=motion_sink_.ring_pixels; ring_samples_=motion_sink_.ring_samples;
    }
    motion_sink_.rings.clear();
    for (unsigned k=0;k<MotionKinds;++k) motion_replayed_[k]+=replayed[k];
    const bool priming=motion_stats_left_ && !motion_stats_primed_ && !motion_.kept() && !fresh;   // nothing to compare with yet
    motion_stats_primed_=motion_stats_primed_ || priming;
    if (motion_stats_left_ && !priming) {
        --motion_stats_left_;
        if (fresh || !motion_.kept() || !motion_.measure(f,world)) ++motion_stats_unmeasured_;
        for (unsigned k=0;k<MotionKinds;++k) motion_stats_replayed_[k]+=replayed[k];
        motion_stats_fresh_+=fresh!=nullptr;
        for (int i=0;i<3;++i) motion_stats_steps_[i]=(std::max)(motion_stats_steps_[i],step[i]);
        if (motion_sink_.moving_frame==r_.frame) motion_stats_moving_=(std::max)(motion_stats_moving_,double(motion_sink_.moving_travel));
        const uint64_t bodies[4]{motion_sink_.bodies,motion_sink_.bodies_moved,motion_sink_.bodies_unseen,motion_sink_.bodies_cpu};
        for (int i=0;i<4;++i) motion_stats_bodies_[i]+=bodies[i];
    }
    if (look_used_.view && !look_helper_view(look_used_.view)) motion_view_srv_=motion_.view(f,world);   // the sun's are the helper's
    if (look_used_.view==ViewError || motion_stats_left_) motion_.keep(world_picture_->res,world_picture_->state,world_picture_->wide() ? DXGI_FORMAT_R16G16B16A16_FLOAT : format_info(world_picture_->format).srv,jitter_now_);
    else motion_.forget_kept();
    if (r_.frame_times) r_.frame_times->gpu_mark(r_.list,FrameTimes::MotionEnd);
    invalidate_owned_state();
    motion_bodies_+=motion_sink_.bodies; motion_bodies_moved_+=motion_sink_.bodies_moved;
    motion_bodies_unseen_+=motion_sink_.bodies_unseen; motion_bodies_cpu_+=motion_sink_.bodies_cpu;
    motion_sink_.draws.clear();
    ++motion_frames_;
    if (fresh) {
        motion_fresh_now_=true;
        if (motion_fresh_frames_<64 || motion_fresh_frames_%256==0 || motion_stats_left_)
            log("native: motion: frame %llu starts fresh: %s",static_cast<unsigned long long>(r_.frame),fresh);
        ++motion_fresh_frames_;
    }
    motion_made_frame_=r_.frame; motion_epoch_=scenery_->registry.epoch;
}
// "motion stats N": the error per kind over the next N frames, logged when the last one has been read back.
void motion_stats_request(uint32_t frames) {
    if (!look_.look || !look_.motion || !scenery_ || motion_broken_) {
        log("native: motion stats: not measured: %s",!look_.look ? "the look is off" : !look_.motion ? "motion is off"
            : !scenery_ ? "our scenery is off" : "the motion passes could not be built");
        return;
    }
    motion_.drop_measures(); motion_stats_primed_=false;
    motion_stats_={}; motion_stats_left_=frames; motion_stats_open_=true; motion_stats_unmeasured_=motion_stats_fresh_=0;
    memset(motion_stats_bodies_,0,sizeof motion_stats_bodies_); memset(motion_stats_replayed_,0,sizeof motion_stats_replayed_);
    memset(motion_stats_steps_,0,sizeof motion_stats_steps_); motion_stats_moving_=0;
    log("native: motion stats: measuring the next %u frames",frames);
}
void motion_stats_report() {
    const auto &t=motion_stats_;
    static const char *names[MotionKinds]{"camera only","characters","moving scenery","wind"};
    static const char *classes[MotionStats::classes]{"no own motion","own motion under 0.25 pixels","own motion 0.25 to 0.5 pixels",
        "own motion 0.5 to 1 pixel","own motion 1 pixel or more"};
    const double frames=t.frames ? double(t.frames) : 1;
    log("native: motion stats: %llu frames measured, %llu not (%llu starting fresh); largest colour channel difference to last"
        " frame's picture, in 8-bit steps, average (99th percentile, root mean square), at the place our motion / the camera's"
        " motion alone / no motion / our motion with its own part reversed says each pixel came from:",static_cast<unsigned long long>(t.frames),
        static_cast<unsigned long long>(motion_stats_unmeasured_),static_cast<unsigned long long>(motion_stats_fresh_));
    if (t.skipped)   // only with the camera shift on: its edge has no history in last frame's picture
        log("native: motion stats: left out: %.0f pixels a frame whose place in last frame's picture was outside it (the camera shift's edge)",
            4.0*double(t.skipped)/frames);
    // One line per kind (all its pixels), then for what moves on its own one line per class of its own motion.
    const auto line=[&](unsigned k,int from,int to,const char *label) {
        uint64_t pixels=0,sums[MotionStats::measures]{},bins[MotionStats::measures][MotionStats::bins]{};
        for (int c=from;c<to;++c) {
            pixels+=t.pixels[k][c];
            for (unsigned m=0;m<MotionStats::measures;++m) {
                sums[m]+=t.sum[m][k][c];
                for (unsigned b=0;b<MotionStats::bins;++b) bins[m][b]+=t.histogram[m][k][c][b];
            }
        }
        if (!pixels) return;
        const uint64_t all=[&]{ uint64_t a=0; for (int c=0;c<int(MotionStats::classes);++c) a+=t.pixels[k][c]; return a; }();
        char text[700]; int at=snprintf(text,sizeof text,"native: motion stats: %s%s%s: %.0f pixels a frame (%.0f %%):",names[k],label?", ":"",label?label:"",
            4.0*pixels/frames,100.0*pixels/(all ? all : 1));
        for (unsigned m=0;m<MotionStats::measures && at<int(sizeof text)-60;++m) {
            uint64_t seen=0; unsigned p99=MotionStats::bin_top(MotionStats::bins-1); double squares=0;
            for (unsigned b=0;b<MotionStats::bins;++b) {
                if (seen*100<pixels*99 && (seen+bins[m][b])*100>=pixels*99) p99=MotionStats::bin_top(b);
                seen+=bins[m][b]; squares+=double(bins[m][b])*MotionStats::bin_middle(b)*MotionStats::bin_middle(b);
            }
            at+=snprintf(text+at,sizeof text-at,"%s %.2f (%u, %.1f)",m ? " /" : "",double(sums[m])/pixels,p99,sqrt(squares/pixels));
        }
        log("%s",text);
    };
    for (unsigned k=0;k<MotionKinds;++k) {
        line(k,0,MotionStats::classes,nullptr);
        if (k) for (unsigned c=0;c<MotionStats::classes;++c) line(k,c,c+1,classes[c]);
    }
    const double all=double(t.frames+motion_stats_unmeasured_ ? t.frames+motion_stats_unmeasured_ : 1);
    log("native: motion stats: a frame on average: surfaces drawn again %.1f characters, %.1f moving scenery, %.1f wind; bodies %.1f shown,"
        " %.1f moved, %.1f not shown the frame before, %.1f skinned on the CPU (camera only); the camera's largest step in a frame:"
        " %.1f degrees, %.2f units, field of view %.1f %%; the moving zone's largest travel in a frame %.3f units",motion_stats_replayed_[MotionCharacter]/all,motion_stats_replayed_[MotionScenery]/all,
        motion_stats_replayed_[MotionWind]/all,motion_stats_bodies_[0]/all,motion_stats_bodies_[1]/all,motion_stats_bodies_[2]/all,
        motion_stats_bodies_[3]/all,motion_stats_steps_[0],motion_stats_steps_[1],100*motion_stats_steps_[2],motion_stats_moving_);
}
// At Present: read back finished statistics; the motion pictures go when motion is switched off.
void motion_frame_end(const LookOptions &want) {
    if (!look_same_picture(want,look_used_)) motion_fresh_="the look changed";
    if (!(want.look && want.motion) && motion_now_.frame!=UINT64_MAX) {   // switched off: its pictures go
        motion_.release(); motion_now_=motion_before_={}; motion_sink_.shown.clear();
    }
    if (motion_stats_open_ && motion_stats_left_ && !(want.look && want.motion)) {
        log("native: motion stats: %u frames not measured: motion was switched off",motion_stats_left_);
        motion_stats_left_=0;
    }
    if (motion_stats_open_) {
        motion_.collect(motion_stats_);
        if (!motion_stats_left_ && !motion_.measuring()) { motion_stats_open_=false; motion_stats_report(); }
    }
    motion_sink_.draws.clear();
}
void motion_reset() {
    motion_fresh_="the game reset its device";
    motion_.release(); motion_now_=motion_before_={}; motion_sink_.shown.clear(); motion_sink_.draws.clear();
}
void motion_teardown() {
    if (motion_frames_) log("native: motion: %llu frames made, %llu starting fresh; surfaces drawn again: %llu characters, %llu moving scenery,"
        " %llu wind; bodies shown %llu, moved %llu, not shown the frame before %llu, skinned on the CPU %llu",
        static_cast<unsigned long long>(motion_frames_),static_cast<unsigned long long>(motion_fresh_frames_),
        static_cast<unsigned long long>(motion_replayed_[MotionCharacter]),static_cast<unsigned long long>(motion_replayed_[MotionScenery]),
        static_cast<unsigned long long>(motion_replayed_[MotionWind]),static_cast<unsigned long long>(motion_bodies_),
        static_cast<unsigned long long>(motion_bodies_moved_),static_cast<unsigned long long>(motion_bodies_unseen_),
        static_cast<unsigned long long>(motion_bodies_cpu_));
    motion_.shutdown();
}
