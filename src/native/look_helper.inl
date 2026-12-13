// the world picture out to the 64-bit look
// helper and its result back, every frame, at Stage 1's cut, before the names and the interface go over it. The helper's
// job at Stage 4 is a plain copy (or the copy with a marked corner), so the round trip is seen and measured before DLSS.
// Included inside Device after look_frame.inl. Off (the default) runs nothing here beyond a flag test; a frame the gate
// refuses takes Stage 1's path. The link itself (start, gate, hand-off, the rescuing wait) is look_link.cpp.
LookLink::Textures helper_tex_;                 // the current generation's shared textures
uint32_t helper_traced_key_=0;                  // ... and what they were published with for path tracing (Generation::before's bits)
uint32_t helper_sun_=0;                         // ... and with the sun pass's inputs (Generation::sun)
// The light's parts this link's looks have wanted (look::EarlySun, EarlyBounce, EarlyTraced) and its check views: kept for
// the link's life once wanted (the helper opens each once, at its first use), so switching one off and on needs no new pictures.
uint64_t helper_light_link_=0;
uint32_t helper_light_used_=0;
bool helper_views_used_=false;
D3D12_RESOURCE_STATES helper_result_state_=D3D12_RESOURCE_STATE_COMMON;
UINT helper_result_srv_=UINT_MAX;
// Frame generation's check (ViewBetween, flat): the generation carries `between` (Generation::before's bit 8), its view,
// and this frame's window pass shows it in the result's place (the helper made it this frame).
D3D12_RESOURCE_STATES helper_between_state_=D3D12_RESOURCE_STATE_COMMON;
UINT helper_between_srv_=UINT_MAX;
bool helper_between_shown_=false;
bool helper_between_made_=false;   // the helper made this frame's `between` (the check view or frame generation shows it)
long helper_between_logged_=look::PartOff;
long helper_traced_logged_=look::PartOff;   // (path tracing's, as the others': one log line at each change)
// Frame generation (LookOptions::framegen, flat): the screen is the presenter's while it is on (frame_presenter.hpp); each
// frame's real picture and the made one finished for the screen, two pairs (one being shown while the next is drawn).
FramePresenter presenter_;
Microsoft::WRL::ComPtr<IDirect3DTexture8> framegen_real_[FramePresenter::kSlots], framegen_made_[FramePresenter::kSlots][look::max_between];
// With an HDR world: each set's made frames' own (window pass) and its real frame's (a copy), the made ones then the real one.
LookPasses::Picture framegen_world_[FramePresenter::kSlots][FramePresenter::kMade+1];
void framegen_worlds_drop() { for (auto &set:framegen_world_) for (auto &p:set) look_passes_.drop(p); }
bool framegen_failed_=false;        // the presenter could not start: not tried again until the setting changes
unsigned framegen_made_frame_=0;    // the made frames the last frame showed (the limit holds the game at 1 / (this + 1) then)
int window_place_=0;                // the game's window at the last Present: 0 in front, 1 behind another, 2 minimised (changes logged: issue 56)
unsigned framegen_count_=0;         // the made frames this frame's hand-off asked for (Slot::between)
bool framegen_cut_=false;           // this frame's hand-off starts its motion afresh: nothing to show between
UINT helper_between_more_srv_[look::max_between-1]{UINT_MAX,UINT_MAX};   // 3x and 4x: the generation's other made frames
D3D12_RESOURCE_STATES helper_between_more_state_[look::max_between-1]{D3D12_RESOURCE_STATE_COMMON,D3D12_RESOURCE_STATE_COMMON};
// NVIDIA's "do not show the made frames" (LookLink::fg_skip), copied each frame into a byte range of ours per picture set
// (mapped for good: the presenter reads it once our queue is past the frame).
Microsoft::WRL::ComPtr<ID3D12Resource> framegen_skip_src_, framegen_skip_readback_;
const volatile uint8_t *framegen_skip_cpu_=nullptr;
const volatile uint8_t *framegen_skip_copy(unsigned k) {
    ID3D12Resource *from=r_.look_link.fg_skip();
    if (framegen_skip_src_.Get()!=from) {   // (our own reference while our frames may copy from it)
        if (framegen_skip_src_) r_.release_later(framegen_skip_src_.Detach());
        framegen_skip_src_=from;
    }
    if (!from) return nullptr;
    if (!framegen_skip_readback_) {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER; desc.Width=FramePresenter::kSlots*look::fg_skip_bytes;
        desc.Height=desc.DepthOrArraySize=desc.MipLevels=1; desc.SampleDesc.Count=1; desc.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_READBACK};
        void *cpu=nullptr;
        if (FAILED(r_.dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,
                                                   IID_PPV_ARGS(&framegen_skip_readback_))) ||
            FAILED(framegen_skip_readback_->Map(0,nullptr,&cpu))) {
            framegen_skip_readback_.Reset();
            return nullptr;
        }
        framegen_skip_cpu_=static_cast<const volatile uint8_t *>(cpu);
    }
    r_.list->CopyBufferRegion(framegen_skip_readback_.Get(),UINT64(k)*look::fg_skip_bytes,from,0,8);
    return framegen_skip_cpu_+UINT64(k)*look::fg_skip_bytes;
}
bool framegen_made_only_=false;     // the check: only made frames on screen (framegen-made.flag)
uint64_t framegen_logged_=0;        // the frame of the last statistics line
bool framegen_on(const LookOptions &want) const { return want.framegen && !(stereo_.mode || stereo_.producer.configured()); }
// A hand-off whose evaluate our queue has not waited for yet (0: none). Whatever comes next on the queue must wait before
// it reads `between` or the next frame's inputs are copied over what the evaluate reads: at the made frame's pass, or at
// Present without one. `submit`: what is recorded so far goes first, without the wait.
uint64_t framegen_between_n_=0;
void framegen_between_wait(bool submit) {
    if (!framegen_between_n_) return;
    r_.wait_between(framegen_between_n_,submit);
    framegen_between_n_=0;
}
// Frame generation's interface layers. From the game's copy of the window image W into the window until Present, every draw
// into the window is drawn twice more: into a layer where W is black, and one where it is white (times the copy's tint).
// For a blend that is linear in what it draws over, the finished frame is black + (white - black) x W, so the made frame
// is the same with its own W (LookPasses::window): see-through windows, fades and edges as the real frame's. The menu
// picture (its own copy of W, the game's windows drawn over it, then laid onto the window) gets a pair of its own, which
// its copy onto the window reads. Half floats, so an additive draw over white is not cut off at 1, nor a subtracting one
// (the windows' shading) at 0 over black. A frame with a draw that is not linear so (or that reads the world some other
// way) takes the difference mask instead (lay_interface).
struct FramegenLayer { Microsoft::WRL::ComPtr<ID3D12Resource> res; D3D12_RESOURCE_STATES state=D3D12_RESOURCE_STATE_RENDER_TARGET;
                       UINT rtv=UINT_MAX, srv=UINT_MAX, width=0, height=0; };
FramegenLayer framegen_layer_[2], framegen_menu_layer_[2];
Image *framegen_menu_=nullptr;               // this frame's menu picture (its copy of W seen)
bool framegen_layers_live_=false;            // this frame's interface goes into the layers too
bool framegen_copying_=false;                // the game's copy of W itself (its layers are cleared to what it leaves)
int framegen_menu_stage_=-1;                 // the prepared draw's texture stage reading the menu picture (-1: none)
const char *framegen_layers_off_="the game's copy was not seen";   // why this frame's layers are not used (nullptr: they are)
std::string framegen_mask_logged_;           // the reason last logged
char framegen_off_text_[160]{};              // (a reason with its numbers)
uint64_t framegen_layer_frames_=0, framegen_mask_frames_=0, framegen_layer_draws_=0;
static constexpr DXGI_FORMAT kFramegenLayerFormat=DXGI_FORMAT_R16G16B16A16_FLOAT;
bool framegen_layer_make(FramegenLayer &l, UINT w, UINT h) {
    if (l.res && l.width==w && l.height==h) return true;
    framegen_layer_free(l);
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D; desc.Width=w; desc.Height=h; desc.DepthOrArraySize=desc.MipLevels=1;
    desc.Format=kFramegenLayerFormat; desc.SampleDesc.Count=1; desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    if (FAILED(r_.dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,D3D12_RESOURCE_STATE_RENDER_TARGET,nullptr,IID_PPV_ARGS(&l.res))))
        return false;
    l.state=D3D12_RESOURCE_STATE_RENDER_TARGET; l.width=w; l.height=h;
    l.rtv=r_.rtv_cpu.alloc(); l.srv=r_.srv_cpu.alloc();
    if (l.rtv==UINT_MAX || l.srv==UINT_MAX) { framegen_layer_free(l); return false; }
    r_.dev->CreateRenderTargetView(l.res.Get(),nullptr,r_.rtv_cpu.at(l.rtv));
    r_.dev->CreateShaderResourceView(l.res.Get(),nullptr,r_.srv_cpu.at(l.srv));
    return true;
}
void framegen_layer_free(FramegenLayer &l) {
    if (l.res) r_.release_later(l.res.Detach());
    if (l.rtv!=UINT_MAX) r_.rtv_cpu.release(l.rtv);
    if (l.srv!=UINT_MAX) r_.srv_cpu.release(l.srv);
    l=FramegenLayer{};
}
void framegen_layers_off(const char *why) { framegen_layers_live_=false; framegen_layers_off_=why; framegen_layer_pso_=nullptr; }
// A pair as the game's copy of W leaves its target: W black, and W white times the copy's colour (MODULATE2X: 0x80 the
// picture as it is); alpha the copy's (no draw over it that the layers take reads it: framegen_layer_pso).
void framegen_layers_clear(FramegenLayer (&pair)[2], DWORD diffuse) {
    const auto channel=[&](unsigned shift) { return (std::min)(2.f*float((diffuse>>shift)&255)/255.f,1.f); };
    const float black[4]{0,0,0,channel(24)}, white[4]{channel(16),channel(8),channel(0),channel(24)};
    r_.ensure_open();
    for (unsigned i=0;i<2;++i) {
        r_.transition(pair[i].res.Get(),pair[i].state,D3D12_RESOURCE_STATE_RENDER_TARGET);
        r_.list->ClearRenderTargetView(r_.rtv_cpu.at(pair[i].rtv),i ? white : black,0,nullptr);
    }
}
// At the game's copy of W into the window (look_copy_draw), while the presenter runs.
void framegen_layers_begin(DWORD diffuse) {
    framegen_layers_live_=false; framegen_menu_=nullptr;
    if (!presenter_.running()) { framegen_layers_off_="frame generation is off"; return; }
    if (rt_->img!=backbuffer_->img) { framegen_layers_off_="the game's copy is not into the window"; return; }
    const UINT w=backbuffer_->width(), h=backbuffer_->height();
    if (!framegen_layer_make(framegen_layer_[0],w,h) || !framegen_layer_make(framegen_layer_[1],w,h)) {
        framegen_layers_off_="its layers could not be made"; return;
    }
    framegen_layers_clear(framegen_layer_,diffuse);
    framegen_layers_live_=true; framegen_layers_off_=nullptr;
}
// At the game's copy of W into its menu picture.
void framegen_menu_begin(DWORD diffuse) {
    if (!framegen_layers_live_) return;
    Image *menu=rt_->img;
    if (framegen_menu_ && framegen_menu_!=menu) return framegen_layers_off("a second menu picture");
    if (menu->real_width()!=menu->width || menu->real_height()!=menu->height) return framegen_layers_off("the menu picture at another size");
    if (!framegen_layer_make(framegen_menu_layer_[0],menu->width,menu->height) || !framegen_layer_make(framegen_menu_layer_[1],menu->width,menu->height))
        return framegen_layers_off("the menu picture's layers could not be made");
    framegen_layers_clear(framegen_menu_layer_,diffuse);
    framegen_menu_=menu;
}
// prepare's part: whether this draw also goes into the layers, and with which pipeline (the game's, at the layers' format).
ID3D12PipelineState *framegen_layer_pso(DrawKey k, const VertexDecl &decl, ShaderObj *vso, ShaderObj *pso) {
    framegen_menu_stage_=-1;
    if (framegen_copying_ || independent_view_target_) return nullptr;
    Image *rt=rt_->img;
    const bool window=rt==backbuffer_->img, menu=framegen_menu_ && rt==framegen_menu_;
    const Image *w=window_image_ ? &static_cast<Texture8 *>(window_image_.Get())->img : nullptr;
    for (UINT s=0;s<4;++s) {
        const Image *img=image_of(tex_[s]);
        if (!img) continue;
        if (img==world_picture_ || img==w) { framegen_layers_off("a draw after the game's copy reads the world itself"); return nullptr; }
        if (framegen_menu_ && img==framegen_menu_) {
            if (!window || framegen_menu_stage_>=0) { framegen_layers_off("the menu picture drawn somewhere else"); return nullptr; }
            framegen_menu_stage_=int(s);
        }
    }
    if (!window && !menu) return nullptr;
    if (k.blend) {
        UINT from=k.src, to=k.dst;
        if (from==D3DBLEND_BOTHSRCALPHA || from==D3DBLEND_BOTHINVSRCALPHA) to=from;   // (as pipeline.cpp maps them: no destination factor)
        const auto reads_alpha=[](UINT f) { return f==D3DBLEND_DESTALPHA || f==D3DBLEND_INVDESTALPHA || f==D3DBLEND_SRCALPHASAT; };
        // (pipeline.cpp's rule: an unset operation adds. Subtracting is linear too: the half-float layers go below 0.)
        const UINT op=k.op>=1 && k.op<=5 ? k.op : D3DBLENDOP_ADD;
        if (op==D3DBLENDOP_MIN || op==D3DBLENDOP_MAX || to==D3DBLEND_DESTCOLOR || to==D3DBLEND_INVDESTCOLOR || reads_alpha(from) || reads_alpha(to)) {
            snprintf(framegen_off_text_,sizeof framegen_off_text_,"a blend that is not linear in what it draws over: source %u, destination %u, operation %u%s",
                unsigned(k.src),unsigned(k.dst),unsigned(k.op),window ? " into the window" : " into the menu picture");
            framegen_layers_off(framegen_off_text_); return nullptr;
        }
    }
    // Depth written by the game's draw is met again by the same draw into the layers: a test that passes on equal depths
    // (or always) passes there too. Stencil written would not be the same.
    const UINT zfunc=k.zfunc>=1 && k.zfunc<=8 ? k.zfunc : D3DCMP_LESSEQUAL;   // (pipeline.cpp's rule)
    const bool depth_again=!k.zenable || !k.zwrite || zfunc==D3DCMP_ALWAYS || zfunc==D3DCMP_LESSEQUAL || zfunc==D3DCMP_EQUAL ||
        zfunc==D3DCMP_GREATEREQUAL || zfunc==D3DCMP_NEVER;
    const bool stencil_kept=!k.stencil || ((k.sfail ? k.sfail : 1)==D3DSTENCILOP_KEEP && (k.szfail ? k.szfail : 1)==D3DSTENCILOP_KEEP &&
        (k.spass ? k.spass : 1)==D3DSTENCILOP_KEEP);
    if (k.dsv!=DXGI_FORMAT_UNKNOWN && (!depth_again || !stencil_kept)) {
        snprintf(framegen_off_text_,sizeof framegen_off_text_,"a draw that writes depth or stencil: depth %u %u %u, stencil %u %u %u %u %u%s%s",
            unsigned(k.zenable),unsigned(k.zwrite),unsigned(k.zfunc),unsigned(k.stencil),unsigned(k.sfunc),unsigned(k.sfail),
            unsigned(k.szfail),unsigned(k.spass),window ? " into the window" : " into the menu picture",framegen_menu_stage_>=0 ? " from the menu picture" : "");
        framegen_layers_off(framegen_off_text_); return nullptr;
    }
    k.rtv=kFramegenLayerFormat;
    ID3D12PipelineState *made=pipe_.get(k,decl,vso,pso);
    if (!made) framegen_layers_off("no pipeline for the layers");
    return made;
}
// After the game's draw (emit_prepared_draw): the same draw into the pair, with the game's depth; its copy of the menu
// picture onto the window reads the menu picture's pair in its place.
template<class Draw> void framegen_layers_draw(Draw &draw) {
    FramegenLayer *pair=rt_->img==backbuffer_->img ? framegen_layer_ : framegen_menu_layer_;
    auto *l=r_.list;
    l->SetPipelineState(framegen_layer_pso_);
    for (unsigned i=0;i<2;++i) {
        r_.transition(pair[i].res.Get(),pair[i].state,D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (framegen_menu_stage_>=0) {
            FramegenLayer &from=framegen_menu_layer_[i];
            r_.transition(from.res.Get(),from.state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            D3D12_CPU_DESCRIPTOR_HANDLE srvs[8];
            memcpy(srvs,last_srvs_,sizeof srvs);
            srvs[framegen_menu_stage_]=r_.srv_cpu.at(from.srv);
            l->SetGraphicsRootDescriptorTable(4,r_.gpu_srv_table(srvs,8));
        }
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv=r_.rtv_cpu.at(pair[i].rtv);
        l->OMSetRenderTargets(1,&rtv,FALSE,bound_dsv_.ptr ? &bound_dsv_ : nullptr);
        draw();
    }
    ++framegen_layer_draws_;
    bound_pso_=nullptr;
    dirty_|=DIRTY_RT;
    if (framegen_menu_stage_>=0) dirty_|=DIRTY_TEX;
}
UINT helper_size_[2]{};                         // the generation's render size and colour format
UINT helper_result_[2]{};                       // its result size (the window's when DLSS upscales)
uint32_t helper_sr_mode_=0;                     // its DLSS mode (0 none)
uint32_t helper_upscaler_=UpscalerDlss;         // ... and the upscaler it names (LookUpscaler: DLSS or FSR)
uint32_t helper_framegen_by_=UpscalerDlss;      // ... and who makes its frame generation's frames (DLSS or FSR)
DXGI_FORMAT helper_format_=DXGI_FORMAT_UNKNOWN;
uint32_t helper_serial_=0;                      // the last "helper on|mark" acted on
// The helper started with the game (helper_start_note.hpp; native.helper_with_game = 0: never): the note as read at the
// first frame and as last written, the look's answer waiting to be written once it has stood for a second, and whether
// this game's helper was started ahead of any look that wants it.
HelperStartNote helper_note_, helper_note_next_;
bool helper_note_read_=false;
ULONGLONG helper_note_since_=0;                 // since when the look's answer has stood (GetTickCount64; 0: no answer yet)
bool helper_wanted_once_=false, helper_ahead_=false, helper_ahead_tried_=false;
ULONGLONG helper_ahead_unwanted_since_=0;       // since when a logged-in character's look has not wanted a helper started ahead
bool helper_rearm_=false;                       // a new try asked for after a failure
unsigned helper_auto_tries_=0;                  // new tries made unasked since the last one asked for (three at most)
ULONGLONG helper_dead_since_=0;                 // when the helper was first seen stopped (GetTickCount64; 0: it is not)
ULONGLONG helper_ready_since_=0;                // ... and since when it has been at work (0: it is not)
bool helper_handed_=false;                      // this frame's window pass reads the helper's result
bool helper_hdr_=false;                         // the helper's pictures are an HDR world's (GenerationHdr: the result float)
const char *helper_gate_="off";                 // the gate's last answer (one log line when it changes)
uint64_t helper_frames_=0, helper_handoffs_=0;  // frames that wanted the helper, and those handed off
uint64_t helper_last_frame_=UINT64_MAX;         // the frame of the last hand-off (a gap means the history starts fresh)
uint64_t traced_frame_=UINT64_MAX;              // the last hand-off whose slot the helper path traces (state_traced)
// DLSS: once asked for in this helper's life, every generation asks the helper to make it (so switching it off
// and on is instant). Asking for it again after a failure publishes a new generation.
bool helper_sr_armed_=false, helper_sr_published_=false, helper_sr_retry_=false;
long helper_sr_logged_=look::PartOff;
// The ray-traced sun: every generation carries its inputs (so switching it on
// never makes new pictures, which would restart DLSS). Its scene goes to the helper through the link's ring
// (sun_service_ hosts it for RtAssets); our scenery writes the sun term and its depth into sun_targets_ (with our own
// sun light also its surface: sun_targets_.own()); the light is this frame's.
long helper_sun_logged_=look::PartOff;
uint64_t sun_epoch_=UINT64_MAX;   // the zone the transport was last filled for
LookSunTargets sun_targets_;
RtService sun_service_;
std::unique_ptr<RtAssets> sun_assets_;
float sun_light_[3]{};
uint64_t sun_light_frame_=UINT64_MAX;
// The zone's sun or moon as we shade and trace with it this frame (look_shape_sun; with our own light, where the game's
// arc gives the light): its colour times sun_fade_ (the horizon fade; with GI, times the share that is no cave's,
// 1-cave_share_), toward sun_ray_ (the game's direction, or
// the shaped path's: look_shape_sun; sun_ray_view_ in the world view's space, sun_ray_shaped_ when it is not the game's).
// sun_light_ and its colour stay the game's: a character's copy of the sun is recognised against them.
float sun_fade_=1.f,sun_ray_[3]{},sun_ray_view_[3]{};
// Darker nights (look_settings.hpp's night): this frame's factors on the outdoor ambient light and on the sun's or moon's
// (1: as the game has them), and the arc's last clock (3600 ticks a game minute; -1 before the first).
float night_ambient_=1.f,night_moon_=1.f; int night_clock_=-1,night_said_hour_=-1;
bool sun_ray_shaped_=false;
uint32_t sun_shape_serial_=0;    // counts every change of the three, for the constants built from them
// The game's light along its path last frame (degrees: 0 and 180 at the horizons, 90 overhead; below 0: none), the frame
// and zone it was shaped in, and whether it is in the hand-over's swing.
float sun_along_=-1.f;
uint64_t sun_along_frame_=0,sun_along_epoch_=0;
bool sun_swinging_=false;
// A weather blend between the sun and a cave's light (the game steps its light's direction through it, about half a
// degree at a time): the sun's last way and fade before it, kept for the zone, are traced through a blend and fade with it;
// toward the sun it goes out and comes back only when the blend ends. sun_up_: how much of the sun is shown, moving at
// most from none to all in 2 s either way (the server can turn a blend back before it ends: the game's marker then jumps),
// never up in a blend toward the cave, down to none in one toward the sun, else up to all.
float sun_kept_ray_[3]{},sun_kept_fade_=0.f,sun_up_=1.f;
bool sun_kept_=false,sun_kept_arc_=false,sun_off_arc_said_=false;   // (... whether that way was on the game's arc)
uint64_t sun_kept_epoch_=UINT64_MAX,sun_up_tick_=0;
RtAssets::SunStats sun_stats_{};   // what was sent to the helper this frame
double sun_publish_ms_=0, sun_publish_most_=0;   // the time choosing them took since the last log line: total, the most
unsigned sun_publish_frames_=0;
unsigned sun_overflow_most_=0, sun_overflow_frames_=0;   // since the last log line: the most cut-outs left out, the frames that left any out
uint64_t sun_missing_frame_=0; LONGLONG sun_missing_tick_=0;   // the frame (and time) casters first went without their shape, 0: none since
uint64_t sun_rays_seen_[3]{}, sun_rays_link_=0;   // the helper's sun passes, rays and cut-out candidates at the last log line
uint64_t sun_scene_frame_=0;   // the scene frame they were sent for (the helper traces each picture with its own)
uint64_t sun_link_=0;          // the link (helper) the transport serves: a new one starts it afresh
uint64_t sun_opened_link_=0;   // the link whose first pictures the helper has opened (until then the game's light stays)
const char *sun_why_="";       // why the last frame had no sun pass (one log line at each change)
uint64_t sun_frames_=0, sun_logged_frame_=0;
// Our own sun light where look_sun_frame last decided it: SunOwnOff (not asked for), SunOwnOn (in use), or refused
// because its shaders failed or its surface picture could not be made (today's sun meanwhile). Logged at each change.
enum : uint32_t { SunOwnOff = 0, SunOwnOn, SunOwnNoShaders, SunOwnNoPicture };
uint32_t sun_own_state_=SunOwnOff;
void sun_state(const char *why) {
    if (strcmp(why,sun_why_)) { sun_why_=why; log("native: sun: %s from frame %llu",why,static_cast<unsigned long long>(r_.frame)); }
}

// Bounce light: the helper keeps light meters on grids around the character in
// the link's two pictures. Each hand-off that asks re-lights them for the grids' places sent with it, and our scenery in
// the frames after reads them there, in place of the game's flat ambient. It draws with them once a hand-off of this
// link, in this zone and at this spacing, has lit them, not long ago; until then, and wherever they know nothing, the
// game's ambient stays. Only with our own light in use and where the zone's light is the sun or moon.
Microsoft::WRL::ComPtr<ID3D12Resource> bounce_pictures_[2];   // the link's, held while our frames may read them
D3D12_RESOURCE_STATES bounce_states_[2]{D3D12_RESOURCE_STATE_COMMON,D3D12_RESOURCE_STATE_COMMON};
UINT bounce_srvs_[2]{UINT_MAX,UINT_MAX};
uint64_t bounce_link_=0;                          // the link they are of (0: none held)
bool bounce_ask_=false;                           // this frame's hand-off re-lights the meters
float bounce_spacing_now_=0;                      // ... at this spacing (the finest grid's, in units)
float bounce_sun_[3]{},bounce_sky_[3]{};          // ... with this sun or moon colour and sky light
float bounce_least_[3]{};                         // ... and the least light anywhere (min_light of the zone's ambient)
std::string look_machine_;                        // what this machine can do, as last logged (look_frame.inl)
// Lamps and torches for the meters: each lamp's power as the meters get it, eased over about a third of a second
// (a torch's flicker would otherwise light each turn's rows differently); how many went with the last hand-off.
std::unordered_map<uint32_t,float> bounce_lamp_power_;
// Each lamp's own record as the lamp registry last had it (look_lamps_frame), and where its light came from last frame
// (1 the registry this frame, 2 that record kept, 3 the game's). Since the last 600-frame line: the fewest and most
// lamps of each kind in a frame, and how often a lamp changed kind.
std::unordered_map<uint32_t,D3DLIGHT8> lamp_kept_;
std::unordered_map<uint32_t,uint8_t> lamp_kind_;
uint32_t lamp_kinds_least_[3]{UINT32_MAX,UINT32_MAX,UINT32_MAX},lamp_kinds_most_[3]{},lamp_kind_changes_=0;
std::unordered_map<uint32_t,std::pair<float,float>> lamp_last_;   // each lamp's strength and reach as taken last frame
float lamp_step_most_[2]{};                                      // the largest step of either from one frame to the next, as a share
uint64_t bounce_lamp_epoch_=UINT64_MAX;
uint32_t bounce_lamps_sent_=0;
bool bounce_lamps_said_=false,own_lamps_said_=false;
// This frame's lamps and torches (look_lamps_frame, before our scenery draws): with "every lamp in view" (lamps_all)
// every lamp whose light comes within kLampsRange of the character, up to look::max_lamps, the nearest first; else the
// 32 nearest, as before. Each as the game lights with it (its own reach), their points for our scenery, and whether
// marked pixels (characters, trees and fences) take our own lamp light this frame. A draw leaves out of the game's
// lighting only the lamps in this list (asked through frame_lamp_lookup_, whatever their number).
static constexpr float kLampsRange=300.f;
look::Lamp frame_lamps_[look::max_lamps]{};
LampPoints frame_lamp_lookup_;   // (where the GAME has each one: its own lighting leaves them out by this; own_lamp, sun_lamp_points)
// Since the last 600-frame line: the most lamps within range in a frame, and the frames that had more than were lit.
uint32_t lamps_in_range_most_=0,lamps_lit_then_=0,lamps_over_frames_=0;
// Each of them: 0 the game's light where the game has it, 1 the game's light lit from the lamp you see,
// 2 a light of our own for a lamp the game gave none. And the lamps' flames behind those two rules:
// since the last 600-frame line, the fewest and most of each in a frame.
uint8_t frame_lamp_kinds_[look::max_lamps]{};
uint32_t lamps_moved_least_=UINT32_MAX,lamps_moved_most_=0,lamps_added_least_=UINT32_MAX,lamps_added_most_=0;
uint32_t lamp_flames_known_=0,lamp_flame_kinds_=0,lamp_flame_lamp_kinds_=0;
bool lamp_list_due_=false;   // the ball check's list is owed to the log (set with the 600-frame line while the balls are shown)
std::unordered_map<uint32_t,float> added_lamp_power_;    // a lamp of our own (by its flame's number): its power, eased
std::unordered_map<uint64_t,float> crystal_npc_power_;   // a Home Point crystal's light (by its scene key): its power, eased
std::unordered_set<uint32_t> added_at_once_;             // flames whose lamp of ours starts at full strength (it takes over from a part's light)
// Every light of the zone the lamp registry has shown, by its key, kept for the whole stay in the zone: where it is,
// whether it is the scenery's, its own strength as last ready, and the flame it belongs to (-1: none). And what
// (`part`: a light of a town's part, which goes when the game swaps the part out.) And what
// follows from those and the registry's flames, worked out anew only when either changes: per flame, bit 0 a light of
// any sort within 2.5 units, bit 1 a scenery light, bit 2 its kind is a light source's, bit 3 its lamp (the flames
// within 2 units of it) has a scenery light; the lights with a flame; the lamps to give a light, each with its twin.
struct LampLight {
    DirectX::XMFLOAT3 at{},paired_at{}; bool scenery=false,lit=false,part=false; D3DLIGHT8 light{}; int32_t flame=-1;
    // The game's own share of its strength now (its schedule: 0 by day, 1 at night; 1 for a light with none), and its
    // power and colour at full strength (the colour from its last reading with any strength). `always`: a light with no
    // schedule (the game fades it by the camera's distance alone), lit by day as at night. And (a part's light) the
    // flames of its lamp, which remember this light.
    float gain=0,full=0,colour[3]{};
    bool always=false;
    uint32_t lamp_flames[4]{}; uint8_t lamp_flame_count=0;
};
// The game's schedule share now for each kind of lamp (what its flame shows, sheet or flat): the newest reading of any
// light of that kind the game ran. A lamp far from the character is not run by the game, and its own reading is as old as
// the last time it was; lamps of a kind share one schedule.
std::unordered_map<uint64_t,float> kind_gain_;
struct AddedLamp { uint32_t flame=0,twin=0; };
std::unordered_map<uint32_t,LampLight> zone_lights_;
std::unordered_set<uint64_t> lamp_kinds_;                // the kinds that are a light source's (once one, it stays one in this zone)
std::vector<uint8_t> flame_by_;
std::vector<const LampLight *> lights_with_flame_;
std::vector<AddedLamp> added_lamps_;
std::vector<uint32_t> crystal_lamps_;   // glowing crystals of a kind the game lights none of: a light of their own (lamps_crystals)
// Flame-first lamps (lamps_flames, a trial beside the rules above). The lamps of the whole game's list (LampFlame::lamp):
// each the listed flames within 2 units of its first (a sheet before a flat picture: the flame before its glow), worked
// out anew when the flames change; and per flame of the zone, whatever it shows, the lamp whose first flame stands
// within 2 units of it (-1: none), so that the rules above give way to a lamp lit this way. A lamp is lit so once the
// game has drawn one of its pictures in this zone (effect_flame_note); until then it stays with the rules above.
// Each kind of such flame (what it shows, sheet or flat, and its folder): the brightest the game has drawn one, and its
// share of that now, which is its lamps' share of full strength (the game dims and hides a lamp's picture by its own
// schedule), as kind_gain_ is for the game's lights; 1 until there is a reading. A frame's reading of a kind, the
// first of these that holds: how bright the game drew one of it within 20 units of the camera (farther off the game
// fades a picture by the camera's distance); none, where one of it within 20 units stands well inside the picture, is
// run by the game and has not been drawn for a second (by day the game goes on running a lamp's picture and draws
// nothing of it: Upper Jeuno's street lamps at a held 12:00; it does the same for a picture behind the camera, which
// is no reading); full, where it drew one farther off at a twentieth of the kind's brightest or more; none, where such
// an undrawn one stands farther off, no farther than it has been drawn from (and half a unit). A frame with none of those leaves the
// share as it was.
// A lamp's light stands where the game draws its flame (`from`: the place of its first picture that has been drawn and
// that picture's drawn offset, FlameDrawn::off; worked out again when it has moved a twentieth of a unit), not at the
// picture's own place: the lamp's glass, as a rule (Lower Jeuno's street lamps).
// Where that is at a face of a small piece of scenery instead (within a tenth of a unit of the face, or outside
// it; the piece at most 3.2 units any way, its middle within a unit: a wall lantern whose pictures the game places on
// the wall it hangs from), it moves to the piece's middle along that way only, and is as wide as the piece (`width`), so
// that its own body never blocks it, as a crystal's: left on the wall, the light skimmed along it (North Gustaberg's
// gate lanterns). The middle every way is wrong: a lamp's piece has its arm in it. A brazier's flame stands more than
// a unit above its stand's middle and keeps its own place.
// A lamp the game has a light of its own for (one within 4 units of where its flame is drawn) keeps that light, its
// colour, reach and strength as the game has them, moved to the flame: the game's lights stand where they look right
// with no shadows (Whitegate's hanging lamps: 1.3 units under the glass), and are a better guide to a lamp's strength
// than its picture's size (Castle Oztroja's torches: reach 9, power 11; by their flame's size reach 5, power 3). The
// same for the light the rules above give a dark copy of a lit lamp, its twin's. A lamp with neither in the frame's
// list gets a light of its own: the game's for its kind where the game lights that kind anywhere, else by its picture.
// `kind_reach`, `kind_power`, `kind_colour`: the light the game gives its first flame's kind where it lights it
// (flame_kind_of; 0: nowhere, and its own light is sized by its picture, or in its picture's colour, `tint`: its first
// picture's as the game draws it, eased; another of its pictures' only until that one is drawn. A lamp's own light in
// the game's colour for its kind matches its lit neighbours: Whitegate's wall lamps, half of them lit by the game).
// A lamp with no light of the game's first takes its nearest neighbour's of its own kind that has one, within 40 units:
// that light as it is in this frame, colour, reach and strength, so the two come on together and look alike (the game
// shows a lamp's picture before it lights the lamp, and brings its lamps of one kind on at different moments: of two
// lamps at one door the one with a light of its own came on first). Without such a neighbour its share of full
// strength is the game's schedule for its kind's lights in this zone where there is a reading (kind_gain_), else its
// picture's.
struct FlameLamp { uint32_t first=0; std::vector<uint32_t> flames; float tint[3]{}; DirectX::XMFLOAT3 at{},from{};
                   float width=0,kind_reach=0,kind_power=0,kind_colour[3]{}; bool placed=false; };
std::vector<FlameLamp> flame_lamps_;
std::vector<int32_t> flame_lamp_of_;
std::vector<uint8_t> flame_glow_;   // (per flame of the zone: a painted glow of the list, not a flame: FlameKindName::glow)
uint32_t flame_lamps_version_=UINT32_MAX;
uint64_t flame_lamps_passes_=UINT64_MAX;   // (the scene's pieces they were placed by: its full pass)
// And what any copy of the kind shows, known once the game has drawn one of it in this zone (`drawn`): how far above
// its own place it is drawn (`rise`; every copy the same, which way it is turned or not: a pillar's fire 10.9 units up),
// its size and its colour. A lamp the game has run and not drawn yet is lit by these, at once: its light is there
// before it comes into view. Not one the server switches, and not a spare at the zone's middle (49 such places in 20
// zones, which the game moves or switches on by event).
struct FlameKind { float most=0,share=1,reading=-1; bool off_near=false,far_on=false,off_far=false; uint64_t read_frame=UINT64_MAX;
                   bool drawn=false; float rise=0,size=0,tint[3]{}; };
std::unordered_map<uint64_t,FlameKind> flame_kinds_;
std::unordered_map<uint32_t,float> flame_lamp_power_;   // each such lamp's power (by its first flame's number), eased
// Since the last 600-frame line: the fewest and most lamps lit this way in a frame, the most that took the place of a
// light of the game's, and the most pictures in view the game ran without drawing them.
uint32_t flame_lamps_least_=UINT32_MAX,flame_lamps_most_=0,flame_lamps_took_most_=0,flame_off_most_=0;
// Lamps the game leaves dark on copies of a lamp's model (model_lamps): each in its scene piece (its key and
// model), where, and its twin (a light of zone_lights_); worked out anew when the lamp pairing or the zone's pieces change.
struct PieceLamp { uint64_t piece=0; uint32_t twin=0; DirectX::XMFLOAT3 at{}; char model[17]{}; };
std::vector<PieceLamp> piece_lamps_;
uint64_t piece_lamps_inputs_=UINT64_MAX;   // (what they were worked out from: the scene's full pass, the flames, the lights)
std::unordered_map<uint64_t,float> piece_lamp_power_;   // each one's power (by its piece's key), eased
std::string piece_lamps_said_="-";   // (what the log last said of them: once a zone, and again when they change)
uint32_t piece_lamps_runs_=0; double piece_lamps_most_ms_=0;   // (since the last 600-frame line: how often worked out, the slowest)
// ... and the game's flame in them: each picture of a lit copy's lamp (the game's flames within 1 unit of it, by their index
// in the lamp registry's list) with, for each dark copy that copies that lamp, the copy's piece and how far the picture
// moves to stand at the same place of the dark copy (lamp_copy_place). While the game draws such a picture, its draws are
// drawn again moved by each (effect_order_dispatch sets flame_copies_now_; the draw calls: flame_copy_draws).
struct FlameCopy { uint64_t piece=0; DirectX::XMFLOAT3 offset{},at{}; };   // (at: where it stands, for the view test)
std::unordered_map<uint32_t,std::vector<FlameCopy>> flame_copies_;
uint32_t flame_copies_version_=0;   // (the lamp registry's list they index: none until it is worked out again once it changes)
const std::vector<FlameCopy> *flame_copies_now_=nullptr;
bool flame_copying_=false;
// (since the last 600-frame line: the copies drawn, the lit pictures' draws they came from, draws not copied: a draw
// whose corners are on the screen already, or through a shader of the game's, does not move with its world matrix, and
// copies left out as out of the camera's view)
uint64_t flame_copy_draws_=0,flame_copy_sources_=0,flame_copy_unmoved_=0,flame_copy_unseen_=0;
// (and the lit pictures' draws whose card the game had pushed out: copied from the card put back, or not copied)
uint64_t flame_copy_put_back_=0,flame_copy_pushed_=0;
// The lit picture's card as its copies take it, noted after the game's matrix builder (effect_element_matrix). The builder
// pushes a card within 0.2 of the camera's plane out to that depth along the eye's line, scaled alike (discover_card_push):
// right for a card in the camera's face, but a lit lantern beside or just behind the camera then put its copies tens of
// units away, as a glow on a wall or the floor that moved as the camera turned. kind 1: put back (unpushed_card); 2: moved
// and the push not known, so no copies; 0: as built. Set again for each element the effect dispatch draws.
struct FlameCard { uint8_t kind=0; DirectX::XMFLOAT4X4 built{},card{}; };
FlameCard flame_card_{};
void note_flame_card(uintptr_t element,uint32_t flags,const float *m) {
    const bool flip=(flags&4) && (flags&8);
    flame_card_.kind=0;
    if (!(((flags&1) && !(flags&0x1c0)) || flip)) return;   // (the builder's other way: placed otherwise, never pushed)
    const auto *c=reinterpret_cast<const float *>(element+0x188);   // (its centre in the camera's space, as the builder reads it)
    const DirectX::XMFLOAT3 centre{c[0],c[1],c[2]};
    if (m[12]==centre.x && m[14]==(flip ? -centre.z : centre.z)) return;   // (at its own place)
    memcpy(&flame_card_.built,m,64);
    flame_card_.kind=unpushed_card(flame_card_.built,centre,flip,card_push_cutoff,flame_card_.card) ? 1 : 2;
}
// The copies of the picture the game is drawing (`flame`: its index in the lamp registry's list), none: nullptr.
const std::vector<FlameCopy> *flame_copies_of(int32_t flame) const {
    if (flame<0 || flame_copies_.empty() || !look_used_.look || !look_used_.lamps_own || !scenery_ || !scenery_->registry.lamps ||
        scenery_->registry.lamps->flames_version()!=flame_copies_version_) return nullptr;
    const auto found=flame_copies_.find(uint32_t(flame));
    return found!=flame_copies_.end() ? &found->second : nullptr;
}
// A glowing crystal's light is a ball this many units across at its pictures' place, nothing in which blocks it (the
// shaders' lamp_stop): the crystal around that place.
static constexpr float kCrystalWidth=3.f;
// A crystal's light colour, its brightest channel 1: its kind's as the game draws it (crystal_kind_colours_), pale blue
// until one is seen.
std::array<float,3> crystal_colour(uint64_t kind) const {
    std::array<float,3> c{0.55f,0.75f,1.f};
    const auto seen=crystal_kind_colours_.find(kind);
    if (seen==crystal_kind_colours_.end()) return c;
    const auto &s=seen->second;
    const float most=(std::max)(s[0],(std::max)(s[1],s[2]));
    if (most>0) for (int i=0;i<3;++i) c[i]=s[i]/most;
    return c;
}
bool lamp_halo_hidden_=false;   // this effect draw is a lamp's glow card, not drawn (lamp_halos off; effect_order_dispatch)
// A lamp's glow card (lamp_halos off): a card kept turned to the screen whose generator is a placed flat picture of a kind
// that is a light source's (flame_by_ bit 4, from the lamp pairing), so a fountain's spray, smoke or a spell keeps its own.
bool lamp_halo_card(uintptr_t element) const {
    if (look_used_.lamp_halos || !look_used_.look || !look_used_.lamps_own || flame_by_.empty() || !scenery_ || !scenery_->registry.lamps) return false;
    const int32_t f=LampRegistry::flame_of(effect_card_generator(element));
    const auto &flames=scenery_->registry.lamps->flames();
    return f>=0 && size_t(f)<flames.size() && size_t(f)<flame_by_.size() && !flames[size_t(f)].sheet && (flame_by_[size_t(f)]&4);
}
uint32_t lamp_pairing_version_=UINT32_MAX;
uint64_t lamp_pairing_frame_=0,lamp_restarts_=0,lamp_keys_restarts_=0;
uint32_t lamps_in_list_last_=0,lamps_moved_last_=0,lamps_added_last_=0;
uint32_t frame_lamp_count_=0;
uint32_t frame_lamps_dimmed_=0;   // of this frame's lamps: those the game had dimmed for the camera's distance (taken at their own strength)
uint64_t frame_lamps_frame_=UINT64_MAX;
bool lamps_marked_=false,lamps_marked_said_=false,lamp_soft_said_=false,ao_said_=false,shafts_said_=false;
unsigned water_said_=0;   // how many pieces of the water's surface the log last told of
bool rt_mirrors_said_=false;   // ray tracing's reflections wanted (look_rt_mirrors), as the log last told
bool sun_celestial_=false;       // this frame's zone light is the sun or moon (its direction's z exactly 0: the game's arc),
                                 // or a fixed light under the game's own sky (sun_sky_seen_): ours to trace either way
// A fixed light under an open sky (Al'Taieu: its zone file's light, with the game's sky dome drawn): every piece's own
// directional light is taken as that sun's share (its area's colour kept, shadowed along the zone's light). Caves and
// indoor zones draw no dome. Latched for the zone (scene epoch), so a hitch's frame without the dome changes nothing.
bool sun_areas_=false,sun_sky_seen_=false,sun_areas_said_=false;
uint64_t sun_sky_epoch_=UINT64_MAX;
// How much of this frame's zone light is a cave's fixed light: 0 the sun or moon, 1 a cave's or indoor zone's, between
// while the game's weather blend moves from one to the other (the game's own marker, ZoneEnvironment::zone_kind; where it
// was not found, judged as before: the arc or the game's sky 0, else 1). Toward 1: every spot counts as closed in (Cave
// Brightness lights it through the meters), and with GI the fixed light is no sun; no darker nights, shafts, mist or
// streaks come of it. One log line at each change of kind and at each quarter of a blend between kinds. The marker jumps
// when the server turns a blend back before it ends: within a zone, the marker's share is followed at most from none to
// all in 2 s (the game's own blends move under a tenth of that). Through a blend toward the sun it never falls: there is no
// sun until that blend ends (sun_up_), so the cave's light stays until then and hands over to the sun in those 2 s.
float cave_share_=0.f;
uint64_t cave_share_epoch_=UINT64_MAX,cave_share_tick_=0;
ZoneLightKind cave_kind_{};   // ... and the game's word it came from (the panel's line)
int cave_said_=-1;
// Al'Taieu (zone 33): the game marks its light fixed, but it is open ground under the game's sky. It keeps the rule from
// before the marker: its fixed light traced as its sun, held where the zone puts it (sun_areas_), no darker nights.
static constexpr int cave_open_zone_=33;
// ... and where it is (half or more), without GI (shadow maps, or rays with GI off) and our own light in use: that light
// is kept as the game draws it, at Cave Brightness. Our scenery, trees and the game's lit layers do not take it as our
// sun, nor do characters (they keep the game's fixed light); our lamps light everything, characters too
// (sun_lamps_only_), with the game's lamps of our list left out of the characters' own lighting. One log line at each change.
bool sun_fixed_kept_=false,sun_fixed_said_=false;
// A character's draw under our own light on everything (prepare; device.cpp): which of its game lights that are no copy
// of the zone's are left out: bit 0 the covered light (straight down), bit 1 any other directional light (a lamp's, a
// copy caught mid-swing); and what the bound constants were built with. Counted for the 600-frame line.
uint32_t ff_body_rule_bound_=0;
uint64_t body_roof_out_=0,body_other_out_=0,body_kept_=0;
float body_out_sample_[6]{},body_kept_sample_[6]{};   // the last one left out, and kept: direction (world), colour
LARGE_INTEGER lamp_eased_at_{};   // when the lamps' power was last eased (look_lamps_frame)
bool sun_draw_lamps_=false;      // prepare: this character draw writes the lamp surface as a fourth target
bool sun_lamps_only_=false;      // ... and takes no other share (sun_body_draw: a zone whose fixed light the game keeps)
uint64_t ff_lamps_bound_=0;      // the frame (plus 1) whose lamps the bound fixed-function constants left out; 0: none
uint64_t lamp_ff_out_=0,lamp_ff_kept_=0;   // a character's game lamps left out, and kept (not in the list), since the last 600-frame line
bool own_lamp(const D3DVECTOR &at) const { return frame_lamp_count_ && frame_lamp_lookup_.contains(at.x,at.y,at.z); }
int32_t bounce_first_[look::bounce_grids][3]{};   // the grids' first cells at the last hand-off that did,
float bounce_middle_[4]{};                        // ... and the point they were centred on (Slot::bounce_middle)
// The point the light's grids and lamps are chosen around this frame (look_sun_frame): the character, as the game's own
// position reader gives it (found once, on our light's first frame), while the eye is near it; else the eye (the
// reader not found; a cutscene, whose camera leaves the character behind).
DirectX::XMFLOAT3 light_centre_{};
bool light_centre_player_=false,light_centre_tried_=false,light_centre_said_=false;
float light_centre_eye_far_=-1;                              // the eye's distance from the character (-1: not known)
uint32_t light_centre_switches_=0,bounce_cells_moved_=0;     // since the last 600-frame line: the centre changed kind; the finest grid's steps
float bounce_spacing_=0;                          // its spacing, zone and frame (frame 0: none on this link)
uint64_t bounce_epoch_=UINT64_MAX,bounce_frame_=0;
uint32_t bounce_since_=0;   // the first hand-off (Slot::n, low 32 bits) of the meters' zone and spacing: read once the helper says all are lit from it on
const char *bounce_why_="off";                    // what bounce light is doing (one log line at each change)
// For the game's own lit draws that read the meters (pipeline.cpp's FFBounce, b4): the main view's space to the world's,
// on / strength / least light, the grids; the frame they are for, and where this list's copy of them is.
struct BounceFF { float view_to_world[16]; float bounce[4]; float grid[look::bounce_grids][4]; float middle[4]; float closed[4]; float least[4]; };
BounceFF bounce_ff_{};
uint64_t bounce_ff_frame_=UINT64_MAX;
D3D12_GPU_VIRTUAL_ADDRESS bounce_ff_addr_=0;
void bounce_state(const char *why) {
    if (strcmp(why,bounce_why_)) { bounce_why_=why; log("native: bounce light: %s from frame %llu",why,static_cast<unsigned long long>(r_.frame)); }
}
void bounce_release() {
    for (auto &p:bounce_pictures_) if (p) r_.release_later(p.Detach());
    for (UINT &s:bounce_srvs_) { if (s!=UINT_MAX) r_.srv_cpu.release(s); s=UINT_MAX; }
    bounce_states_[0]=bounce_states_[1]=D3D12_RESOURCE_STATE_COMMON;
    bounce_link_=0; bounce_frame_=0; bounce_ff_frame_=UINT64_MAX;
}
// The game's own light made ours: the share of open sky round a closed-in surface or meter at which it takes none of
// the game's light (native.rt_bounce_fill_sky, 0.01 to 1).
static float look_fill_edge() {
    static const float edge=[] {
        const std::string text=cfg("native.rt_bounce_fill_sky","0.2");
        char *end=nullptr;
        const float v=std::strtof(text.c_str(),&end);
        if (!text.empty() && end && !*end && v>=0.01f && v<=1.f) return v;
        log("native: native.rt_bounce_fill_sky = %s not understood (0.01 to 1); 0.2",text.c_str());
        return 0.2f;
    }();
    return edge;
}
// Right before our scenery draws (look_sun_frame, the light known): whether this frame's hand-off re-lights the meters,
// and what our scenery reads meanwhile. `own`: our own sun light draws this frame; `celestial`: the zone's light is the
// sun or moon.
void look_bounce_frame(const SceneRegistry &scene,const ZoneLight &light,bool own,bool celestial) {
    LookLink &link=r_.look_link;
    bounce_ask_=false;
    scenery_->color.bounce(nullptr);
    if (!look_used_.sun_bounce) { bounce_state("off"); return; }
    if (!own) { bounce_state("waiting for Enhanced Sun & Moon Lighting"); return; }
    if (!celestial && !look_used_.bounce_caves) { bounce_state("not in this zone (its light is not the sun or moon)"); return; }
    long state; unsigned result;
    link.bounce_status(state,result);
    if (state!=look::PartReady || !link.bounce_light() || !link.bounce_reach()) {   // (made at its first use: helper_light_key)
        bounce_state(state==look::PartFailed || link.bounce_unmade() ? "unavailable in the helper (xiris-helper.log says why)" : "waiting for the helper");
        return;
    }
    if (bounce_link_!=link.serial()) {   // a new helper: its pictures are new, and nothing is lit yet
        bounce_release();
        bounce_pictures_[0]=link.bounce_light(); bounce_pictures_[1]=link.bounce_reach();
        for (unsigned i=0;i<2;++i) {
            D3D12_SHADER_RESOURCE_VIEW_DESC s{};
            s.Format=i ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT; s.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;
            s.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; s.Texture2D.MipLevels=1;
            bounce_srvs_[i]=r_.srv_cpu.alloc();
            if (bounce_srvs_[i]!=UINT_MAX) r_.dev->CreateShaderResourceView(bounce_pictures_[i].Get(),&s,r_.srv_cpu.at(bounce_srvs_[i]));
        }
        bounce_link_=link.serial();
    }
    if (bounce_srvs_[0]==UINT_MAX || bounce_srvs_[1]==UINT_MAX) { bounce_state("unavailable (no room for its pictures' views)"); return; }
    // The finest grid's meter spacing in units (native.rt_bounce_spacing, 0.5 to 4; each next grid four times coarser).
    static const float spacing=[] {
        const std::string text=cfg("native.rt_bounce_spacing","2");
        char *end=nullptr;
        const float v=std::strtof(text.c_str(),&end);
        if (!text.empty() && end && !*end && v>=0.5f && v<=4.f) return v;
        log("native: native.rt_bounce_spacing = %s not understood (0.5 to 4 units); 2",text.c_str());
        return 2.f;
    }();
    bounce_ask_=true;
    bounce_spacing_now_=spacing;
    // The sun's or moon's colour and the ambient colour as our scenery is lit with them (the tuning tab's balance too);
    // the ambient colour, times the sky dial, is the open sky's light.
    bounce_sun_[0]=light.light.Diffuse.r*sun_fade_; bounce_sun_[1]=light.light.Diffuse.g*sun_fade_; bounce_sun_[2]=light.light.Diffuse.b*sun_fade_;
    bounce_sky_[0]=float((light.ambient>>16)&255)/255; bounce_sky_[1]=float((light.ambient>>8)&255)/255; bounce_sky_[2]=float(light.ambient&255)/255;
    // Minimum brightness: that share of the zone's own ambient colour, in caves too (before the balance and the dial).
    for (unsigned i=0;i<3;++i) bounce_sun_[i]*=night_moon_, bounce_sky_[i]*=night_ambient_;   // darker nights (the floor too)
    for (unsigned i=0;i<3;++i) bounce_least_[i]=bounce_sky_[i]*look_used_.min_light;
    if (look_used_.sun_darkness) look_move_light(bounce_sky_,bounce_sun_,look_used_.sun_darkness);
    for (float &c:bounce_sky_) c*=look_used_.bounce_sky;
    // A cave's fixed light is no sun for the meters (sun_fade_ took it out) and there is no sky over it: the game's light
    // (Cave Brightness) and lamps light them there.
    for (float &c:bounce_sky_) c*=1.f-cave_share_;
    // (On arriving the helper measures every meter over sixteen jobs: read them once it says all are lit, in this zone.)
    const uint32_t ready=link.bounce_ready();
    const bool lit=bounce_frame_ && r_.frame-bounce_frame_<=30 && bounce_epoch_==scene.epoch && bounce_spacing_==spacing &&
                   ready && int32_t(ready-bounce_since_)>=0;
    if (lit) {
        // The two pictures are read from here to the cut (our scenery's pixels, the game's own lit draws' vertices).
        r_.ensure_open();
        for (unsigned i=0;i<2;++i)
            r_.transition(bounce_pictures_[i].Get(),bounce_states_[i],D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        SceneryRenderer::Bounce b{};
        for (unsigned i=0;i<2;++i) b.pictures[i]=r_.srv_cpu.at(bounce_srvs_[i]);
        float grid=spacing;
        for (unsigned g=0;g<look::bounce_grids;++g,grid*=float(look::bounce_step))
            b.grid[g]={float(bounce_first_[g][0]),float(bounce_first_[g][1]),float(bounce_first_[g][2]),grid};
        b.middle={bounce_middle_[0],bounce_middle_[1],bounce_middle_[2],bounce_middle_[3]};
        b.strength=look_used_.bounce_strength; b.floor=look_used_.bounce_floor; b.alone=look_used_.view==ViewBounce;
        memcpy(b.least,bounce_least_,sizeof b.least);
        // Closed-in places (lamps_enclosed), where the zone's light is traced (in a cave whose light is kept, nothing is):
        // where the meters see no more open sky than native.rt_lamps_enclosed_sky (a share, 0.005 to 0.5; 0.01: at 0.05 a
        // part-covered passage took it in patches, Bastok Markets by the Metalworks) fades to none.
        static const float closed_edge=[] {
            const std::string text=cfg("native.rt_lamps_enclosed_sky","0.01");
            char *end=nullptr;
            const float v=std::strtof(text.c_str(),&end);
            if (!text.empty() && end && !*end && v>=0.005f && v<=0.5f) return v;
            log("native: native.rt_lamps_enclosed_sky = %s not understood (0.005 to 0.5); 0.01",text.c_str());
            return 0.01f;
        }();
        const bool closed=look_used_.lamps_enclosed && !sun_fixed_kept_;
        b.closed_edge=closed ? closed_edge : 0.f; b.closed_light=look_used_.cave_light;
        b.relief=look_used_.traced!=0;
        // Its check view: violet where no sky is seen, by the rule's edge or, with the game's own light made ours, the
        // edge at which that light (Cave Brightness) fades out.
        b.closed_view=look_used_.view!=ViewClosed ? 0.f : closed ? closed_edge : look_used_.bounce_ours ? look_fill_edge() : 0.f;
        scenery_->color.bounce(&b);
        // The same for the game's own lit draws, by the main view our scenery is about to be drawn with. Not in the
        // "meters' light alone" view, which shows our scenery's reading.
        DirectX::XMFLOAT4X4 back;
        DirectX::XMStoreFloat4x4(&back,DirectX::XMMatrixInverse(nullptr,DirectX::XMLoadFloat4x4(reinterpret_cast<const DirectX::XMFLOAT4X4 *>(&xf_[0]))));
        memcpy(bounce_ff_.view_to_world,&back,64);
        bounce_ff_.bounce[0]=1; bounce_ff_.bounce[1]=b.strength; bounce_ff_.bounce[2]=b.floor; bounce_ff_.bounce[3]=0;
        memcpy(bounce_ff_.grid,b.grid,sizeof bounce_ff_.grid);
        memcpy(bounce_ff_.middle,bounce_middle_,sizeof bounce_ff_.middle);
        bounce_ff_.closed[0]=b.closed_edge; bounce_ff_.closed[1]=1; bounce_ff_.closed[2]=0; bounce_ff_.closed[3]=0;
        bounce_ff_.least[0]=b.least[0]; bounce_ff_.least[1]=b.least[1]; bounce_ff_.least[2]=b.least[2]; bounce_ff_.least[3]=0;
        bounce_ff_addr_=0;
        if (!b.alone) bounce_ff_frame_=r_.frame;
    }
    bounce_state(lit ? "on" : "its light probes are being lit");
}
// At the cut, for a hand-off that traces our own light: the meters are re-lit around the character (light_centre_), not
// the eye: in third person the eye circles the character, and grids that followed it slid with every turn of the
// camera. Each grid's middle sits one cell above the character's feet (two below the eye, where the eye is the centre:
// the camera floats above what it shows; +y is down), and the grid follows a whole cell at a time once the point has
// moved a quarter of a cell past the middle, so it does not step back and forth.
void look_bounce_slot(look::Slot &slot) {
    slot.bounce=1; slot.bounce_spacing=bounce_spacing_now_;
    const bool kept=bounce_frame_ && bounce_epoch_==sun_epoch_ && bounce_spacing_==bounce_spacing_now_;
    const float lift=light_centre_player_ ? -1.0f : 0.125f*float(look::bounce_count[1][1]);   // cells from the point to a grid's middle
    slot.bounce_middle[0]=light_centre_.x; slot.bounce_middle[1]=light_centre_.y; slot.bounce_middle[2]=light_centre_.z;
    slot.bounce_middle[3]=lift;
    float grid=bounce_spacing_now_;
    for (unsigned g=0;g<look::bounce_grids;++g,grid*=float(look::bounce_step)) {
        const float eye[3]{light_centre_.x,light_centre_.y+lift*grid,light_centre_.z};
        const int count[3]{int(look::bounce_count[g][0]),int(look::bounce_count[g][1]),int(look::bounce_count[g][2])};
        for (unsigned k=0;k<3;++k) {
            const float q=eye[k]/grid-look::bounce_at[k];   // the point in cells; a meter at each whole number
            int first=int(floorf(q))-count[k]/2+1;
            if (kept) {
                const float in=q-float(bounce_first_[g][k]);
                if (in>=float(count[k]/2)-1.25f && in<=float(count[k]/2)+0.25f) first=bounce_first_[g][k];
            }
            slot.bounce_first[g][k]=first;
        }
    }
    memcpy(slot.bounce_sun,bounce_sun_,sizeof slot.bounce_sun); memcpy(slot.bounce_sky,bounce_sky_,sizeof slot.bounce_sky);
    slot.bounce_back=look_used_.bounce_back; slot.bounce_colour=look_used_.bounce_colour;
    // The game's own light made ours: how much of each piece's game light a closed-in surface takes (Cave Brightness, in
    // caves only: open zones are lit as before it), the share of open sky round it at which it takes none, and how much of a
    // cave the zone is (every spot closed in there).
    slot.bounce_fill=look_used_.bounce_ours ? look_used_.cave_light*cave_share_ : 0.f; slot.bounce_fill_edge=look_fill_edge();
    slot.cave=look_used_.bounce_ours ? cave_share_ : 0.f;
    slot.bounce_view=look_used_.view==ViewBounceMeters ? uint32_t(look::BounceViewMeters) : look_used_.view==ViewBounceRays ? uint32_t(look::BounceViewRays) :
                     look_used_.view==ViewTruth ? uint32_t(look::BounceViewTrue) : 0u;
    slot.lamp_gain=look_used_.bounce_lamp_strength;   // lamps and torches in the meters (0: none)
}
// Far glow cards. The game draws its glows as cards kept flat to the screen
// (effect elements with flag word bit 0 set and bits 0x1c0 clear: its matrix builder writes the card's own scale and
// rotation at its centre in the camera's space). A big one that stands in the scenery (Lower Jeuno's: 12 units wide, 47
// tall, 60 to 70 units off) pivots about its middle with every tilt of the camera, and its ends swing through the
// buildings around it: the lit patches slide (the same
// with the game's own renderer). With `glows_still`, a big card found standing still in the world
// is turned toward the character on the level (the eye where the character's place is not known) and leant back by 20
// degrees, the lean the game's own card has from the usual camera height, instead: it looks as it did from there and
// turns only as one walks around it. (Stood fully upright, the whole card shows in front of the wall behind it, a tall
// column of light the game never shows.) With `glows` off it is given no size, so nothing of it is drawn. Done where the game
// hands the card's matrix to us (SetTransform of the world matrix), on our copy: nothing of the game's is changed. The
// card is known by the game's own matrix builder for it (the call the headset's eyes already take, effect_element_matrix:
// look_glow_note keeps each big card's scale as built this frame; the game builds several before it draws them, and
// changing the element's own matrix there does not reach the draw: both found by testing). Small cards (flames, sparks,
// spells) and the sky's are left alone.
D3DMATRIX glow_view_{},glow_projection_{};    // this frame's main camera and its projection (look_glow_view)
uint64_t glow_view_frame_=UINT64_MAX,glow_logged_frame_=0;
struct GlowCard { float at[3]{},wide=0,tall=0; uint32_t still=0; uint64_t seen=0; };
std::vector<GlowCard> glow_cards_;            // the big cards seen lately, by their place in the world
uint64_t glow_upright_=0,glow_hidden_=0,glow_waiting_=0;   // since the last 600-frame line: cards held still, hidden, not yet known to stand still
float glow_last_[5]{};                        // the last one changed: its place, its width and height
struct GlowScale { float x,y,z; uint64_t noted; };
std::vector<GlowScale> glow_scales_;          // the big flat cards' own scales as the game's builder made them, lately (kept over
                                              // frames: some cards are drawn before the frame's first card passes the call we take)
// From the game's element matrix call, for a card the game keeps flat to the screen, after the game has built its matrix.
void look_glow_note(const float *m) {
    // (VR: only to hide them; holding them still stays flat's: each eye turns them toward itself.)
    if (!look_used_.look || (stereo_.mode && (look_used_.glows || !look_in_eyes()))) return;
    const float size=(std::max)(fabsf(m[0]),fabsf(m[5]));
    if (!(size>=2.f) || !std::isfinite(size)) return;
    const float slack=1e-3f*size;
    if (fabsf(m[1])>slack || fabsf(m[2])>slack || fabsf(m[4])>slack || fabsf(m[6])>slack || fabsf(m[8])>slack || fabsf(m[9])>slack) return;
    for (GlowScale &g:glow_scales_) if (g.x==m[0] && g.y==m[5] && g.z==m[10]) { g.noted=r_.frame; return; }
    if (glow_scales_.size()<64) glow_scales_.push_back({m[0],m[5],m[10],r_.frame});
    else   // full (a card that pulses is a new scale every frame): the one not noted for longest goes, a still glow's is noted every frame
        *std::min_element(glow_scales_.begin(),glow_scales_.end(),[](const GlowScale &a,const GlowScale &b) { return a.noted<b.noted; })={m[0],m[5],m[10],r_.frame};
}
// At the zone-light frame entry (motion_capture's place): the main camera, and every 600 frames what was done.
void look_glow_view() {
    if (!look_used_.look) return;
    glow_view_=xf_[0]; glow_projection_=xf_[1]; glow_view_frame_=r_.frame;
    if (r_.frame<glow_logged_frame_+600) return;
    glow_logged_frame_=r_.frame;
    if (glow_upright_ || glow_hidden_ || glow_waiting_)
        log("native: far glows: since the last line %llu big glow cards were held still (%.1f a frame), %llu given no size (hidden), "
            "%llu left as the game turns them (not yet seen standing still); the last one changed stands at %.1f %.1f %.1f, %.1f units "
            "wide and %.1f tall",static_cast<unsigned long long>(glow_upright_),double(glow_upright_)/600,
            static_cast<unsigned long long>(glow_hidden_),static_cast<unsigned long long>(glow_waiting_),glow_last_[0],glow_last_[1],
            glow_last_[2],glow_last_[3],glow_last_[4]);
    glow_upright_=glow_hidden_=glow_waiting_=0;
    glow_cards_.erase(std::remove_if(glow_cards_.begin(),glow_cards_.end(),[&](const GlowCard &c) { return c.seen+600<r_.frame; }),glow_cards_.end());
    glow_scales_.erase(std::remove_if(glow_scales_.begin(),glow_scales_.end(),[&](const GlowScale &g) { return g.noted+600<r_.frame; }),glow_scales_.end());
}
// From SetTransform, the world matrix just taken: when it carries a scale the game's builder made for a card this frame.
void look_glow_world() {
    if (!look_used_.look || glow_view_frame_!=r_.frame || (stereo_.mode && (look_used_.glows || !look_in_eyes())) || glow_scales_.empty()) return;
    float *m=&xf_[10]._11;
    {
        bool card=false;
        for (const GlowScale &g:glow_scales_) card=card || (g.x==m[0] && g.y==m[5] && g.z==m[10]);
        if (!card) return;
    }
    // Big (its quad is 4 of its own units across), near enough to be scenery's (the sky's glows are hundreds of units
    // off), and flat to the screen with no turn of its own.
    const float wide=fabsf(m[0]),tall=fabsf(m[5]),size=(std::max)(wide,tall);
    if (!(size>=2.f) || !std::isfinite(size)) return;
    const float slack=1e-3f*size;
    if (fabsf(m[1])>slack || fabsf(m[2])>slack || fabsf(m[4])>slack || fabsf(m[6])>slack || fabsf(m[8])>slack || fabsf(m[9])>slack) return;
    if (!(m[12]*m[12]+m[13]*m[13]+m[14]*m[14]<250.f*250.f)) return;
    // Its place in the world: its centre in the camera's space, back through the main view (rows are the view's axes).
    const float *v=&glow_view_._11;
    const float d[3]{m[12]-v[12],m[13]-v[13],m[14]-v[14]};
    float at[3],eye[3];
    for (unsigned i=0;i<3;++i) { at[i]=d[0]*v[i*4]+d[1]*v[i*4+1]+d[2]*v[i*4+2]; eye[i]=-(v[12]*v[i*4]+v[13]*v[i*4+1]+v[14]*v[i*4+2]); }
    // Known to stand still: seen at this place (to 0.05 units) for 12 frames; once known, it stays so while it is seen
    // within 1.5 units (so nothing flips back if a frame's camera and the card's disagree by a little while one turns).
    // VR (hiding only): the game draws a card again for each eye; a draw of a known card already met this frame is that
    // card again, hidden the same way.
    GlowCard *card=nullptr, *again=nullptr;
    for (GlowCard &c:glow_cards_) {
        const float x=c.at[0]-at[0],y=c.at[1]-at[1],z=c.at[2]-at[2],apart=x*x+y*y+z*z;   // (`far` is a macro of windows.h)
        const bool here=apart<(c.still>=12 ? 1.5f*1.5f : 0.05f*0.05f) && fabsf(c.wide-wide)<=0.02f*size && fabsf(c.tall-tall)<=0.02f*size;
        if (here && c.seen!=r_.frame) { card=&c; break; }
        if (here && stereo_.mode && c.still>=12 && !again) again=&c;
    }
    if (!card && again) {
        glow_last_[0]=again->at[0]; glow_last_[1]=again->at[1]; glow_last_[2]=again->at[2]; glow_last_[3]=4*wide; glow_last_[4]=4*tall;
        for (unsigned i=0;i<12;++i) if (i%4!=3) m[i]=0.f;
        ++glow_hidden_;
        return;
    }
    if (!card) {
        if (glow_cards_.size()>=256) {   // full (a card that moves is a new place every frame): the unsettled one not seen for longest goes
            GlowCard *oldest=nullptr;
            for (GlowCard &c:glow_cards_) if (c.still<12 && (!oldest || c.seen<oldest->seen)) oldest=&c;
            if (!oldest) return;
            *oldest={{at[0],at[1],at[2]},wide,tall,0,r_.frame};
        } else glow_cards_.push_back({{at[0],at[1],at[2]},wide,tall,0,r_.frame});
        ++glow_waiting_;
        return;
    }
    const bool next=card->seen+1==r_.frame;
    card->seen=r_.frame;
    if (card->still<12) {
        card->still=next ? card->still+1 : 1;
        if (card->still<12) { ++glow_waiting_; return; }
    } else if (card->still==12) { card->at[0]=at[0]; card->at[1]=at[1]; card->at[2]=at[2]; card->still=13; }   // (its place as first known)
    if (look_used_.glows && !look_used_.glows_still) return;   // as the game turns them (known all the same, so a switch takes at once)
    glow_last_[0]=card->at[0]; glow_last_[1]=card->at[1]; glow_last_[2]=card->at[2]; glow_last_[3]=4*wide; glow_last_[4]=4*tall;
    if (!look_used_.glows) {   // not drawn: no size
        for (unsigned i=0;i<12;++i) if (i%4!=3) m[i]=0.f;
        ++glow_hidden_;
        return;
    }
    // Turned toward the character (else the eye) on the level, then leant back 20 degrees (its top away from the viewer), as the game's
    // own card leans from the usual camera height. The view's axes in the world are the columns of its turn; the card
    // keeps its own scale and signs on each (its matrix was diagonal), so its texture stays the way round it was.
    const float xw[3]{v[0],v[4],v[8]},yw[3]{v[1],v[5],v[9]},zw[3]{v[2],v[6],v[10]};
    const float *anchor=light_centre_player_ && sun_light_frame_+2>=r_.frame ? &light_centre_.x : eye;
    float n[3]{anchor[0]-card->at[0],0.f,anchor[2]-card->at[2]};
    const float flat=sqrtf(n[0]*n[0]+n[2]*n[2]);
    if (!(flat>1e-3f)) return;   // (standing in it: the game's)
    n[0]/=flat; n[2]/=flat;
    if (n[0]*zw[0]+n[2]*zw[2]<0) { n[0]=-n[0]; n[2]=-n[2]; }   // the side the game's card shows the screen
    float up[3]{0.f,yw[1]<0 ? -1.f : 1.f,0.f};                   // the world's up, as the view's up points
    {
        static const float lean_cos=cosf(20.f*3.14159265f/180),lean_sin=sinf(20.f*3.14159265f/180);
        const float toward[3]{n[0],n[1],n[2]},level_up=up[1];
        for (unsigned i=0;i<3;++i) n[i]=lean_cos*toward[i]+lean_sin*(i==1 ? level_up : 0.f);
        for (unsigned i=0;i<3;++i) up[i]=lean_cos*(i==1 ? level_up : 0.f)-lean_sin*toward[i];
    }
    const float det=xw[0]*(yw[1]*zw[2]-yw[2]*zw[1])-xw[1]*(yw[0]*zw[2]-yw[2]*zw[0])+xw[2]*(yw[0]*zw[1]-yw[1]*zw[0]);
    const float hand=det<0 ? -1.f : 1.f;                         // right = up x toward in a right-handed view, the other way round in a left-handed one
    const float right[3]{hand*(up[1]*n[2]-up[2]*n[1]),hand*(up[2]*n[0]-up[0]*n[2]),hand*(up[0]*n[1]-up[1]*n[0])};
    const float scale[3]{m[0],m[5],m[10]};
    const float *axis[3]{right,up,n};
    for (unsigned r=0;r<3;++r) {
        m[r*4]=scale[r]*(axis[r][0]*xw[0]+axis[r][1]*xw[1]+axis[r][2]*xw[2]);
        m[r*4+1]=scale[r]*(axis[r][0]*yw[0]+axis[r][1]*yw[1]+axis[r][2]*yw[2]);
        m[r*4+2]=scale[r]*(axis[r][0]*zw[0]+axis[r][1]*zw[1]+axis[r][2]*zw[2]);
    }
    ++glow_upright_;
}
// Lamps and torches for the helper (the light meters', and the picture's when they are our own lights): the nearest to
// the character (by distance less reach), each at its own strength. Chosen once a frame, before our scenery
// draws, while lamps are our own lights or light the meters. `own`: this frame's sun pictures (flat's, or VR's eyes')
// have the lamp surface.
void look_lamps_frame(bool own) {
    frame_lamp_count_=0; frame_lamps_frame_=r_.frame; frame_lamp_lookup_.clear();
    lamps_marked_=own && scenery_ && scenery_->color.cut_ready();
    if ((own || (look_used_.sun_bounce && look_used_.bounce_lamp_strength>0.f)) && scenery_) {
        if (bounce_lamp_epoch_!=sun_epoch_) {
            bounce_lamp_power_.clear(); lamp_kept_.clear(); lamp_kind_.clear(); lamp_last_.clear(); added_lamp_power_.clear(); added_at_once_.clear(); crystal_npc_power_.clear();
            zone_lights_.clear(); lamp_kinds_.clear(); flame_by_.clear(); lights_with_flame_.clear(); added_lamps_.clear(); lamp_pairing_version_=UINT32_MAX;
            kind_gain_.clear(); crystal_kind_colours_.clear();
            flame_drawn_.clear(); flame_kinds_.clear(); flame_lamp_power_.clear(); flame_lamps_.clear(); flame_lamp_of_.clear(); flame_lamps_version_=UINT32_MAX;
            piece_lamps_.clear(); piece_lamp_power_.clear(); piece_lamps_inputs_=UINT64_MAX; piece_lamps_said_="-"; flame_copies_.clear();
            scenery_->registry.set_model_lamp_places({});
            bounce_lamp_epoch_=sun_epoch_;
        }
        // A town's part swapped: the second pool's light references now stand for the new part's lights, and a record
        // kept under one of them is the old part's (it would light the old place for the frame or two the registry
        // takes to hold the new light). The old part's lights leave the zone's lights at once: its lamps still stand
        // (their flames stay listed), and from this frame they count as lamps without a light and get their twin's,
        // at the twin's full strength at once (`added_at_once_`: no fade from dark). Not from the strength the game's
        // light had: that number belongs with that light's own colour and reach, and with the twin's it started a lamp
        // several times too bright, a flash across the place that took a second to settle.
        if (const auto *lamps=scenery_->registry.lamps; lamps && lamp_keys_restarts_!=lamps->restarts()) {
            lamp_keys_restarts_=lamps->restarts();
            const auto drop_second=[](auto &map) { for (auto i=map.begin();i!=map.end();) i=(i->first>>16) ? map.erase(i) : std::next(i); };
            drop_second(bounce_lamp_power_); drop_second(lamp_kept_); drop_second(lamp_kind_); drop_second(lamp_last_);
            const auto &flames=lamps->flames();
            const bool paired=lamp_pairing_version_==lamps->flames_version() && flame_by_.size()==flames.size();
            for (auto i=zone_lights_.begin();i!=zone_lights_.end();) {
                const LampLight &z=i->second;
                if (!z.part) { ++i; continue; }
                if (paired && z.flame>=0 && z.lit) {
                    const float power=z.light.Attenuation2>0 ? 1.f/z.light.Attenuation2 : z.light.Theta;
                    log("native: lamps you see: a part's light leaves with its part (reach %.1f, power %.2f, colour %.2f %.2f %.2f, at %.1f %.1f %.1f): "
                        "its lamp is lit on as a lamp without a light",z.light.Range,power,z.light.Diffuse.r,z.light.Diffuse.g,z.light.Diffuse.b,
                        z.at.x,z.at.y,z.at.z);
                    for (size_t f=0;f<flames.size();++f) {   // (its lamp's flames: whichever of them is given the light)
                        const float x=flames[f].at.x-flames[size_t(z.flame)].at.x,y=flames[f].at.y-flames[size_t(z.flame)].at.y,w=flames[f].at.z-flames[size_t(z.flame)].at.z;
                        if (x*x+y*y+w*w<=4.f) { added_lamp_power_.erase(flames[f].id); added_at_once_.insert(flames[f].id); }
                    }
                }
                i=zone_lights_.erase(i);
            }
            lights_with_flame_.clear(); added_lamps_.clear(); flame_by_.clear(); lamp_pairing_version_=UINT32_MAX;   // (worked out anew below)
        }
        uint32_t kinds[3]{};
        // Each lamp's power is eased over about a third of a second of real time, whatever the frame rate.
        LARGE_INTEGER now,rate;
        QueryPerformanceCounter(&now); QueryPerformanceFrequency(&rate);
        const double passed=lamp_eased_at_.QuadPart ? double(now.QuadPart-lamp_eased_at_.QuadPart)/double(rate.QuadPart) : 1.0;
        lamp_eased_at_=now;
        const float ease=1.f-expf(-float((std::min)((std::max)(passed,0.0),1.0))/0.3f);
        struct Near { float score; look::Lamp lamp; DirectX::XMFLOAT3 point; uint8_t kind; };   // point: where the game has it
        static thread_local std::vector<Near> nearest;   // (`near` is a macro of windows.h)
        nearest.clear();
        frame_lamps_dimmed_=0;
        bool taken[2][257]{};   // (the slots the pieces drawn this frame refer to)
        const auto take=[&](uint32_t key,const D3DLIGHT8 &seen) {
            // The lamp at its own strength, not as the game hands it to the flat picture: the game dims a lamp by the
            // camera's distance from it (its lamp program's rule, lamps.cpp's camera_fade), and taken that way a lamp's
            // light grew and shrank as the camera moved in, out, up or down. The lamp registry holds it undimmed (the
            // headset's eyes use that record); where it has none, the game's.
            // The registry has a lamp's record only on frames in which the game ran that lamp's program, and the game
            // runs it by its own view of the scene: a lamp the game skipped fell back to the game's dimmed (or stale)
            // record, so its light changed as the camera tipped
            // (a far tower's lamp light climbed a window higher with the camera low).
            // So the registry's record is kept from the last frame that had it.
            D3DLIGHT8 l=seen;
            const auto power_of=[](const D3DLIGHT8 &x) { return x.Attenuation2>0 ? 1.f/x.Attenuation2 : x.Theta; };
            D3DLIGHT8 own_strength{};
            uint8_t kind=3;
            if (scenery_->registry.lamps && scenery_->registry.lamps->light(key>>16,key&0xFFFF,own_strength) &&
                own_strength.Type==D3DLIGHT_POINT && own_strength.Range>0) { kind=1; lamp_kept_[key]=own_strength; }
            else if (const auto kept=lamp_kept_.find(key); kept!=lamp_kept_.end()) { kind=2; own_strength=kept->second; }
            ++kinds[kind-1];
            if (uint8_t &was=lamp_kind_[key]; was!=kind) { if (was) ++lamp_kind_changes_; was=kind; }
            if (kind!=3) {
                // (Dimmed: by its whole light, colour times power; the game dims some lamps by their colour alone.)
                const auto whole=[&](const D3DLIGHT8 &x) { return (std::max)(x.Diffuse.r,(std::max)(x.Diffuse.g,x.Diffuse.b))*power_of(x); };
                if (seen.Type!=D3DLIGHT_POINT || whole(seen)<0.98f*whole(own_strength)) ++frame_lamps_dimmed_;
                l=own_strength;
            }
            // Its power as the game's plain lighting takes it (one over the distance-squared factor); the packed
            // path's copy of it otherwise.
            const float raw=power_of(l);
            if (l.Type!=D3DLIGHT_POINT || !(l.Range>0) || !std::isfinite(raw)) return;
            if (auto &last=lamp_last_[key]; last.second>0) {   // (the largest step from one frame to the next, for the log)
                lamp_step_most_[0]=(std::max)(lamp_step_most_[0],fabsf(raw-last.first)/(std::max)((std::max)(raw,last.first),1e-6f));
                lamp_step_most_[1]=(std::max)(lamp_step_most_[1],fabsf(l.Range-last.second)/(std::max)(l.Range,last.second));
                last={raw,l.Range};
            } else last={raw,l.Range};
            const auto found=bounce_lamp_power_.find(key);
            float &power=found!=bounce_lamp_power_.end() ? found->second : (bounce_lamp_power_[key]=raw);
            power+=(raw-power)*ease;
            if (!(power>0)) return;
            nearest.push_back({0.f,{{l.Position.x,l.Position.y,l.Position.z},l.Range,{l.Diffuse.r*power,l.Diffuse.g*power,l.Diffuse.b*power},0.f},
                {l.Position.x,l.Position.y,l.Position.z},0});
        };
        scenery_->registry.each_local_light([&](uint32_t key,const D3DLIGHT8 &seen) {
            if ((key>>16)<2 && (key&0xFFFF)<=256) taken[key>>16][key&0xFFFF]=true;
            take(key,seen);
        });
        // Every lamp in view: also the zone's lamps no piece drawn this frame refers to. The lists above are the game's
        // for the pieces it draws, and a big zone (a cave, a field) holds lights far from them (Korroloka Tunnel: 1 of
        // its 95); the lamp registry has a record for every light the game's pools refer to, at its own strength, or
        // the one kept from the last frame that had it. Not a light for characters only (its generator's name: 'c').
        if (look_used_.lamps_all && scenery_->registry.lamps) for (unsigned pool=0;pool<2;++pool) for (unsigned id=1;id<=256;++id) {
            if (taken[pool][id]) continue;
            const uint32_t key=(pool<<16)|id;
            D3DLIGHT8 own_strength{}; uint32_t source=0;
            if (scenery_->registry.lamps->light(pool,id,own_strength,&source)) {
                if ((source&255)=='c' || own_strength.Type!=D3DLIGHT_POINT || !(own_strength.Range>0)) continue;
            } else if (const auto kept=lamp_kept_.find(key); kept!=lamp_kept_.end()) own_strength=kept->second;
            else continue;
            take(key,own_strength);
        }
        for (unsigned k=0;k<3;++k) { lamp_kinds_least_[k]=(std::min)(lamp_kinds_least_[k],kinds[k]); lamp_kinds_most_[k]=(std::max)(lamp_kinds_most_[k],kinds[k]); }
        const size_t game_lights=nearest.size();   // (the list so far: the game's lights, each at the game's own place)
        // The lamps you can see, with lamps as our own lights. The game's
        // data names every lamp's flame and glow (the lamp registry's flames: the placed pictures of the zone's scenery
        // data files, read whole when a file is loaded), and the game's authors hung each lamp's light a unit or two
        // under its flame, or gave the lamp none. A KIND of picture (what it shows, sheet or flat) is a light source's
        // once one of its flames stands within 2.5 units of a point light in this zone. Flames within 2 units of each
        // other are one lamp (a lantern's flame and its halo).
        //   At its flame: a scenery light of the game's with such a flame within 2.5 units is lit from the flame's place
        //     (a sheet before a flat picture, then the nearer).
        //   Added: a lamp none of whose flames stands by a scenery light gets the light of its nearest lit twin (the
        //     nearest scenery light that stands by a flame, at its own strength as last read, so it is dark by day when
        //     its twin is); one the server switches, once the game has shown it lit.
        // The zone's lights and what follows from them are kept from frame to frame: the registry is without its lights
        // for a frame or more whenever the game swaps a part of a town (its records start anew), and lamps must not blink.
        uint32_t moved=0,added=0;
        auto *registry=scenery_->registry.lamps;
        if (own && registry && registry->flames_confirmed()) {
            const auto &flames=registry->flames();
            constexpr float kBy=2.5f*2.5f,kSame=2.f*2.f,kMoved=0.05f*0.05f;
            const auto d2=[](const DirectX::XMFLOAT3 &a,const DirectX::XMFLOAT3 &b) { const float x=a.x-b.x,y=a.y-b.y,z=a.z-b.z; return x*x+y*y+z*z; };
            const auto kind_of=[](const LampFlame &f) { return uint64_t(f.shown)|(uint64_t(f.sheet)<<32); };
            bool new_light=false,light_moved=false;
            registry->each_light([&](uint32_t key,const LampSource &s,const D3DLIGHT8 &light,bool ready) {
                if (!s.position_supported || !std::isfinite(s.world.x+s.world.y+s.world.z)) return;
                const auto [i,fresh]=zone_lights_.try_emplace(key);
                LampLight &z=i->second;
                const bool scenery=(s.tag&0xFF)!='c';
                if (fresh || z.scenery!=scenery) new_light=true;
                else if (d2(z.paired_at,s.world)>kMoved) light_moved=true;
                z.at=s.world; z.scenery=scenery; z.part=s.pools==2;
                if (ready && light.Type==D3DLIGHT_POINT && light.Range>0) {
                    if (!z.lit && scenery && !z.part) new_light=true;   // (a town light known for the first time: the twins anew)
                    z.light=light; z.lit=true; z.always=s.camera_fade_only;
                    if (light.Diffuse.r+light.Diffuse.g+light.Diffuse.b>0) { z.colour[0]=light.Diffuse.r; z.colour[1]=light.Diffuse.g; z.colour[2]=light.Diffuse.b; }
                    const float gain=s.camera_fade_only ? 1.f : s.schedule_gain,full=(std::max)(0.f,s.base_power)*s.power_ratio;
                    if (std::isfinite(gain) && std::isfinite(full)) { z.gain=(std::min)((std::max)(gain,0.f),1.f); z.full=full; }
                    // (Its flame's kind from the pairing in force, while the flames are the ones it was made from.)
                    if (!z.always && z.flame>=0 && size_t(z.flame)<flames.size() && lamp_pairing_version_==registry->flames_version())
                        kind_gain_[kind_of(flames[size_t(z.flame)])]=z.gain;
                }
            });
            // (A light that moves, a ship's, asks for this at most twice a second.)
            // Which glowing things are lamps (lamps_plants, lamps_crystals, lamps_windows): a flame painted
            // as one whose switch is off is not a light source's, gives no light of ours and takes none of the game's.
            const uint32_t glows=(look_used_.lamps_plants ? 1u : 0u)|(look_used_.lamps_crystals ? 2u : 0u)|(look_used_.lamps_windows ? 4u : 0u);
            const auto lights_up=[glows](const LampFlame &f) {
                return f.glow==GlowPlant ? (glows&1)!=0 : f.glow==GlowCrystal ? (glows&2)!=0 : f.glow==GlowWindow ? (glows&4)!=0 : true;
            };
            static uint32_t glows_was=UINT32_MAX;
            const bool glows_changed=glows_was!=glows;
            if (glows_changed) lamp_kinds_.clear();   // (a kind once a light source's stays one: not across this switch)
            glows_was=glows;
            if (new_light || glows_changed || lamp_pairing_version_!=registry->flames_version() || flame_by_.size()!=flames.size() ||
                (light_moved && r_.frame>=lamp_pairing_frame_+30)) {
                lamp_pairing_version_=registry->flames_version(); lamp_pairing_frame_=r_.frame;
                const size_t n=flames.size();
                flame_by_.assign(n,0);
                for (auto &[key,z]:zone_lights_) {
                    z.paired_at=z.at;
                    for (size_t i=0;i<n;++i) if (d2(flames[i].at,z.at)<=kBy) flame_by_[i]|=z.scenery ? 3 : 1;
                }
                for (size_t i=0;i<n;++i) if ((flame_by_[i]&1) && lights_up(flames[i])) lamp_kinds_.insert(kind_of(flames[i]));
                for (size_t i=0;i<n;++i) if (lamp_kinds_.count(kind_of(flames[i])) && lights_up(flames[i])) flame_by_[i]|=4;
                for (size_t i=0;i<n;++i) if (flame_by_[i]&4) for (size_t j=0;j<n;++j)
                    if ((flame_by_[j]&6)==6 && d2(flames[i].at,flames[j].at)<=kSame) { flame_by_[i]|=8; break; }
                lights_with_flame_.clear();
                for (auto &[key,z]:zone_lights_) {
                    z.flame=-1;
                    if (!z.scenery) continue;
                    float best_d=kBy; bool best_sheet=false;
                    for (size_t i=0;i<n;++i) {
                        if (!(flame_by_[i]&4)) continue;
                        const float d=d2(flames[i].at,z.at);
                        if (d>kBy) continue;
                        if (z.flame<0 || (flames[i].sheet && !best_sheet) || (flames[i].sheet==best_sheet && d<best_d)) { z.flame=int32_t(i); best_d=d; best_sheet=flames[i].sheet; }
                    }
                    if (z.flame>=0) lights_with_flame_.push_back(&z);   // (the map's entries stay where they are; when a part's are taken out, this list is made anew)
                    z.lamp_flame_count=0;
                    if (z.flame>=0 && z.part) for (size_t i=0;i<n && z.lamp_flame_count<4;++i)   // its lamp: the flames within 2 units of its own
                        if ((flame_by_[i]&4) && d2(flames[i].at,flames[size_t(z.flame)].at)<=kSame) z.lamp_flames[z.lamp_flame_count++]=uint32_t(i);
                }
                added_lamps_.clear();
                for (int pass=0;pass<2;++pass) for (size_t i=0;i<n;++i) {
                    const LampFlame &f=flames[i];
                    if (f.sheet!=(pass==0) || (flame_by_[i]&12)!=4) continue;
                    bool taken=false;
                    for (const AddedLamp &a:added_lamps_) if (d2(flames[a.flame].at,f.at)<=kSame) { taken=true; break; }
                    if (taken) continue;
                    // Its twin: a light the game has run (its light is known), of the town's own (always loaded, so the
                    // twin stays the same as the game's parts come and go: the lamp by Neptune's
                    // Spire door took the inn's light, lit by day and stronger, once its part was loaded, and a street
                    // lamp's otherwise), by a flame of its own kind, the nearest; each only where none better exists.
                    uint32_t twin=0; float twin_d=0; int best=-1;   // (best: 4 known, 2 the town's own, 1 its kind)
                    for (const auto &[key,z]:zone_lights_) if (z.scenery && z.flame>=0 && size_t(z.flame)<n) {
                        const int rank=(z.lit ? 4 : 0)+(z.part ? 0 : 2)+(kind_of(flames[size_t(z.flame)])==kind_of(f) ? 1 : 0);
                        const float d=d2(z.at,f.at);
                        if (rank>best || (rank==best && d<twin_d)) { best=rank; twin=key; twin_d=d; }
                    }
                    if (best>=0) added_lamps_.push_back({uint32_t(i),twin});
                }
                // One light a lamp: a lamp with a scenery light of the game's within 4 units of its flame
                // has its own light, hung farther than the 2.5 units that light it from the flame; it gets no second one.
                // A light another lamp's flame took is that lamp's, not this one's (Port Jeuno's airship arches: the lamp
                // above the arch outside took its light, 4.2 units from the lamp in the arch, which went dark).
                constexpr float kOwnNear=4.f*4.f;
                added_lamps_.erase(std::remove_if(added_lamps_.begin(),added_lamps_.end(),[&](const AddedLamp &a) {
                    for (const auto &[key,z]:zone_lights_) if (z.scenery && d2(z.at,flames[a.flame].at)<=kOwnNear &&
                        (z.flame<0 || size_t(z.flame)>=n || d2(flames[size_t(z.flame)].at,flames[a.flame].at)<=kSame)) return true;
                    return false;
                }),added_lamps_.end());
                // Glowing crystals (lamps_crystals) whose kind has no light of the game's by any of them, so no twin to
                // borrow from: one light each (a crystal's pictures within 2 units are one crystal). Not those that look
                // wrong lit, chosen by eye in each zone: by what they show, and where a kind of that name lights well
                // elsewhere, also their generator's folder. Cermet Headstones and their like (lig1; ligh in zcry), Pso'Xja's
                // and the Shrouded Maw's small crystals, the Chamber of Oracles' (cry1 and cry2 in evnt), Provenance's.
                struct NoLight { char shown[5],folder[5]; };
                static constexpr NoLight kNoOwnLight[]{{"lig1",""},{"ligh","zcry"},{"dcr1",""},{"myo1",""},{"myo2",""},{"ecy1",""},
                    {"kab1",""},{"tna1",""},{"panh",""},{"pah2",""},{"pah3",""},{"dcry",""},{"dmy0",""},{"cry1","evnt"},{"cry2","evnt"},
                    {"fla1",""},{"glo1",""}};
                const auto no_own_light=[](const LampFlame &f) {
                    for (const NoLight &k:kNoOwnLight) if (!memcmp(&f.shown,k.shown,4) && (!k.folder[0] || !memcmp(&f.folder,k.folder,4))) return true;
                    return false;
                };
                crystal_lamps_.clear();
                if (glows&2) for (size_t i=0;i<n;++i) {
                    if (flames[i].glow!=GlowCrystal || (flame_by_[i]&4) || no_own_light(flames[i])) continue;
                    bool taken=false;
                    for (const uint32_t c:crystal_lamps_) if (d2(flames[c].at,flames[i].at)<=kSame) { taken=true; break; }
                    if (!taken) crystal_lamps_.push_back(uint32_t(i));
                }
                if (!crystal_lamps_.empty()) {
                    std::string where;
                    char one[48];
                    for (size_t k=0;k<crystal_lamps_.size() && k<8;++k) {
                        const DirectX::XMFLOAT3 &at=flames[crystal_lamps_[k]].at;
                        snprintf(one,sizeof one,"%s%.1f %.1f %.1f",k ? "; " : "",at.x,at.y,at.z);
                        where+=one;
                    }
                    log("native: lamps you see: %zu glowing crystals given a light of their own, at %s",crystal_lamps_.size(),where.c_str());
                }
                lamp_flames_known_=uint32_t(n); lamp_flame_lamp_kinds_=uint32_t(lamp_kinds_.size());
                static thread_local std::unordered_set<uint64_t> all_kinds;
                all_kinds.clear();
                for (size_t i=0;i<n;++i) all_kinds.insert(kind_of(flames[i]));
                lamp_flame_kinds_=uint32_t(all_kinds.size());
            }
            // A part's light is remembered with its lamp's flames (the registry keeps it for the next visit too): the lamp
            // carries the same light when its part is not loaded.
            for (const LampLight *z:lights_with_flame_) if (z->part && z->lit && z->full>0 && z->colour[0]+z->colour[1]+z->colour[2]>0)
                for (unsigned k=0;k<z->lamp_flame_count;++k) registry->flame_light(z->lamp_flames[k],z->light.Range,z->full,z->colour,z->always);
            // Lamps the game leaves dark on copies of a lamp's model: a lantern whose other copies in the zone
            // hold a lit lamp at one place of the model (each lit lamp at the flame its light is lit from, or the flame of a
            // lamp of ours), where a copy has neither picture nor light (model_lamps). Upper Jeuno's wall lanterns: 5 of 16.
            // (Not every time the pairing is: a ship's light that moves asks for that twice a second.)
            uint64_t inputs=1469598103934665603ull;
            for (const uint64_t v:{uint64_t(scenery_->registry.full_passes),uint64_t(registry->flames_version()),uint64_t(zone_lights_.size()),
                uint64_t(lights_with_flame_.size()),uint64_t(added_lamps_.size()+1)}) inputs=(inputs^v)*1099511628211ull;
            if (piece_lamps_inputs_!=inputs) {
                piece_lamps_inputs_=inputs;
                LARGE_INTEGER started; QueryPerformanceCounter(&started);
                ULONG64 cycles_from=0; QueryThreadCycleTime(GetCurrentThread(),&cycles_from);   // (its own work, apart from waits for the processor)
                static thread_local std::vector<LampModelPiece> pieces;
                static thread_local std::vector<uint64_t> keys;
                static thread_local std::vector<DirectX::XMFLOAT3> lit,all_flames,lights;
                static thread_local std::vector<uint32_t> twins;
                pieces.clear(); keys.clear(); lit.clear(); all_flames.clear(); lights.clear(); twins.clear();
                for (const SceneObject *o:scenery_->registry.slots) {   // (a moving zone's pieces, a ship's, are left out)
                    if (!o || o->moving || (o->family!=SceneFamily::Scenery && o->family!=SceneFamily::Wind)) continue;
                    const SceneryAsset *a=o->lods[0].get();
                    if (!a || !a->covered || a->empty || !(a->bounds.min.x<=a->bounds.max.x)) continue;
                    pieces.push_back({a->name,o->world,a->bounds.min,a->bounds.max}); keys.push_back(o->key);
                }
                for (const auto &[key,z]:zone_lights_) if (z.scenery) {
                    lights.push_back(z.at);
                    if (z.flame>=0 && size_t(z.flame)<flames.size()) { lit.push_back(flames[size_t(z.flame)].at); twins.push_back(key); }
                }
                for (const AddedLamp &a:added_lamps_) { lit.push_back(flames[a.flame].at); twins.push_back(a.twin); }
                for (const LampFlame &f:flames) all_flames.push_back(f.at);
                const auto found=model_lamps(pieces,lit,all_flames,lights);
                piece_lamps_.clear();
                std::map<std::string,uint32_t> models;
                for (const ModelLamp &m:found) {
                    PieceLamp l{keys[m.piece],twins[m.twin],m.at};
                    strncpy_s(l.model,pieces[m.piece].model,_TRUNCATE);
                    for (size_t k=strlen(l.model);k && l.model[k-1]==' ';--k) l.model[k-1]=0;   // (the game pads its names)
                    piece_lamps_.push_back(l); ++models[l.model];
                }
                // The game's flame in them: the pictures of the lit copy each copies (within 1 unit of its lamp: a lantern's
                // flame and glow card stand 0 to 1 unit apart, mostly within 0.5), at the same place of the dark copy.
                constexpr float kOwnPictures=1.f;
                flame_copies_.clear(); flame_copies_version_=registry->flames_version();
                size_t copied=0;
                for (const ModelLamp &m:found) {
                    const DirectX::XMFLOAT3 &source=lit[m.twin];
                    for (uint32_t i=0;i<flames.size();++i) {
                        if (d2(flames[i].at,source)>kOwnPictures*kOwnPictures) continue;
                        DirectX::XMFLOAT3 to;
                        if (!lamp_copy_place(pieces[m.from].world,pieces[m.piece].world,flames[i].at,to)) continue;
                        flame_copies_[i].push_back({keys[m.piece],{to.x-flames[i].at.x,to.y-flames[i].at.y,to.z-flames[i].at.z},to});
                        ++copied;
                    }
                }
                {   // (their glass found as a flame's: lamps_body lights it evenly, as their lit copies')
                    std::vector<DirectX::XMFLOAT3> places;
                    for (const PieceLamp &l:piece_lamps_) places.push_back(l.at);
                    scenery_->registry.set_model_lamp_places(places);
                }
                LARGE_INTEGER ended,rate; QueryPerformanceCounter(&ended); QueryPerformanceFrequency(&rate);
                ULONG64 cycles_to=0; QueryThreadCycleTime(GetCurrentThread(),&cycles_to);
                const double took=double(ended.QuadPart-started.QuadPart)*1000.0/double(rate.QuadPart);
                ++piece_lamps_runs_; piece_lamps_most_ms_=(std::max)(piece_lamps_most_ms_,took);
                std::string which;
                for (const auto &[name,count]:models) which+=(which.empty() ? "" : ", ")+name+" x"+std::to_string(count);
                if (which!=piece_lamps_said_) {   // (once a zone, and again when they change)
                    log("native: lamps you see: %zu lamps the game leaves dark on copies of a lamp's model given a light%s%s, and the game's flame "
                        "as their lit copies' (%zu copies of %zu pictures) (of %zu pieces and %zu lit lamps, in %.2f ms, %.2f million processor cycles of its own)",
                        found.size(),which.empty() ? "" : ": ",which.c_str(),copied,flame_copies_.size(),pieces.size(),lit.size(),took,double(cycles_to-cycles_from)/1e6);
                    piece_lamps_said_=which;
                }
            }
            // Flame-first lamps (lamps_flames): this frame's, each with its light, and which lamps they are.
            // (`glow`: its largest painted glow as drawn, which its light is held to, lamp_cap; `held`: it was)
            struct FlameLit { uint32_t lamp; float size,share,reach,power,took_reach,took_power; bool on,took,twin; float glow; bool held; };
            static thread_local std::vector<FlameLit> flame_lit;
            flame_lit.clear();
            uint32_t flame_off=0;   // (pictures in view the game runs and does not draw)
            if (look_used_.lamps_flames) {
                const auto flame_kind=[&](const LampFlame &f) { return kind_of(f)^(uint64_t(f.folder)*0x9e3779b97f4a7c15ull); };
                // The small still pieces of the scene, each as its box in the world, and a lamp's light placed by them (see FlameLamp).
                struct SmallPiece { DirectX::XMFLOAT3 lo,hi; };
                static thread_local std::vector<SmallPiece> boxes;   // (`small` is a macro of windows.h)
                constexpr float kSmall=3.2f,kAtFace=0.3f,kOnFace=0.1f,kMiddleNear=1.f,kPlacedAnew=0.05f;
                const auto place=[&](FlameLamp &l,const DirectX::XMFLOAT3 &own) {
                    l.from=own; l.placed=true; l.at=own; l.width=0;
                    float least=FLT_MAX;
                    for (const SmallPiece &p:boxes) {
                        if (own.x<p.lo.x-kAtFace || own.x>p.hi.x+kAtFace || own.y<p.lo.y-kAtFace || own.y>p.hi.y+kAtFace ||
                            own.z<p.lo.z-kAtFace || own.z>p.hi.z+kAtFace) continue;
                        const DirectX::XMFLOAT3 middle{(p.lo.x+p.hi.x)/2,(p.lo.y+p.hi.y)/2,(p.lo.z+p.hi.z)/2};
                        const float x=p.hi.x-p.lo.x,y=p.hi.y-p.lo.y,z=p.hi.z-p.lo.z,across=x*x+y*y+z*z;
                        if (d2(middle,own)>kMiddleNear*kMiddleNear || across>=least) continue;   // (the smallest such piece)
                        const auto in=[&](float own,float lo,float hi) { return own<lo+kOnFace || own>hi-kOnFace ? (lo+hi)/2 : own; };
                        least=across; l.at={in(own.x,p.lo.x,p.hi.x),in(own.y,p.lo.y,p.hi.y),in(own.z,p.lo.z,p.hi.z)};
                        l.width=d2(l.at,own)>0 ? (std::max)(x,(std::max)(y,z)) : 0.f;
                    }
                    const LampFlame &f=flames[l.first];
                    if (const FlameKindName *k=flame_kind_of(f.shown,f.sheet,f.folder)) { l.kind_reach=k->reach; l.kind_power=k->power; memcpy(l.kind_colour,k->colour,sizeof l.kind_colour); }
                };
                if (flame_lamps_version_!=registry->flames_version() || flame_lamp_of_.size()!=flames.size() ||
                    flame_lamps_passes_!=scenery_->registry.full_passes) {
                    flame_lamps_version_=registry->flames_version(); flame_lamps_passes_=scenery_->registry.full_passes;
                    const size_t n=flames.size();
                    std::vector<FlameLamp> was; was.swap(flame_lamps_);
                    flame_lamp_of_.assign(n,-1);
                    flame_glow_.assign(n,0);
                    for (size_t i=0;i<n;++i) if (flames[i].lamp)
                        if (const FlameKindName *k=flame_kind_of(flames[i].shown,flames[i].sheet,flames[i].folder)) flame_glow_[i]=k->glow;
                    for (int pass=0;pass<2;++pass) for (size_t i=0;i<n;++i) {
                        if (!flames[i].lamp || flames[i].sheet!=(pass==0)) continue;
                        int32_t lamp=-1;
                        for (size_t k=0;k<flame_lamps_.size();++k) if (d2(flames[flame_lamps_[k].first].at,flames[i].at)<=kSame) { lamp=int32_t(k); break; }
                        if (lamp<0) { lamp=int32_t(flame_lamps_.size()); flame_lamps_.push_back({uint32_t(i)}); }
                        flame_lamp_of_[i]=lamp; flame_lamps_[size_t(lamp)].flames.push_back(uint32_t(i));
                    }
                    for (size_t i=0;i<n;++i) if (flame_lamp_of_[i]<0) for (size_t k=0;k<flame_lamps_.size();++k)
                        if (d2(flames[flame_lamps_[k].first].at,flames[i].at)<=kSame) { flame_lamp_of_[i]=int32_t(k); break; }
                    // (a lamp keeps the colour it was last drawn in: by its first flame's number, which stays its own)
                    for (FlameLamp &l:flame_lamps_) for (const FlameLamp &w:was)
                        if (size_t(w.first)<n && w.tint[0]+w.tint[1]+w.tint[2]>0 && flames[l.first].id==flames[w.first].id) { memcpy(l.tint,w.tint,sizeof l.tint); break; }
                    // (each one's light is placed anew, by the scene's pieces as they are now)
                    boxes.clear();
                    for (const SceneObject *o:scenery_->registry.slots) {
                        if (!o || o->moving || (o->family!=SceneFamily::Scenery && o->family!=SceneFamily::Wind)) continue;
                        const SceneryAsset *a=o->lods[0].get();
                        if (!a || !a->covered || a->empty || !(a->bounds.min.x<=a->bounds.max.x)) continue;
                        const DirectX::XMMATRIX world=DirectX::XMLoadFloat4x4(&o->world);
                        SmallPiece p{{FLT_MAX,FLT_MAX,FLT_MAX},{-FLT_MAX,-FLT_MAX,-FLT_MAX}};
                        for (unsigned c=0;c<8;++c) {
                            DirectX::XMFLOAT3 w;
                            DirectX::XMStoreFloat3(&w,DirectX::XMVector3TransformCoord(DirectX::XMVectorSet(c&1 ? a->bounds.max.x : a->bounds.min.x,
                                c&2 ? a->bounds.max.y : a->bounds.min.y,c&4 ? a->bounds.max.z : a->bounds.min.z,1.f),world));
                            p.lo={(std::min)(p.lo.x,w.x),(std::min)(p.lo.y,w.y),(std::min)(p.lo.z,w.z)};
                            p.hi={(std::max)(p.hi.x,w.x),(std::max)(p.hi.y,w.y),(std::max)(p.hi.z,w.z)};
                        }
                        if ((std::max)(p.hi.x-p.lo.x,(std::max)(p.hi.y-p.lo.y,p.hi.z-p.lo.z))<=kSmall) boxes.push_back(p);   // (also not one that is no number)
                    }
                }
                constexpr float kNear=20.f,kInside=0.85f,kSeenFrom=0.5f,kMissed=1.f; constexpr uint32_t kSwitchedKept=90;
                const bool camera=glow_view_frame_!=UINT64_MAX && glow_view_frame_+2>r_.frame;
                const DirectX::XMMATRIX view=DirectX::XMLoadFloat4x4(reinterpret_cast<const DirectX::XMFLOAT4X4 *>(&glow_view_));
                if (camera) for (const FlameLamp &l:flame_lamps_) for (const uint32_t i:l.flames) {   // (the kinds' readings: see flame_kinds_)
                    const LampFlame &f=flames[i];
                    const auto d=flame_drawn_.find(f.id);
                    if (d==flame_drawn_.end()) continue;
                    FlameDrawn &drawn=d->second;
                    FlameKind &kind=flame_kinds_[flame_kind(f)];
                    DirectX::XMFLOAT3 v; DirectX::XMStoreFloat3(&v,DirectX::XMVector3TransformCoord(DirectX::XMLoadFloat3(&f.at),view));
                    const float away=sqrtf(v.x*v.x+v.y*v.y+v.z*v.z);
                    const auto read=[&] { if (kind.read_frame!=r_.frame) { kind.read_frame=r_.frame; kind.reading=-1; kind.off_near=kind.far_on=kind.off_far=false; } };
                    if (drawn.frame+2>r_.frame) {
                        drawn.missed=0; drawn.seen_from=(std::max)(drawn.seen_from,away); kind.most=(std::max)(kind.most,drawn.now);
                        read();
                        if (away<=kNear) kind.reading=(std::max)(kind.reading,drawn.now);
                        else if (drawn.now>=0.05f*kind.most) kind.far_on=true;
                        continue;
                    }
                    // (Before the camera by the projection's own sign: the game looks along the view's -z.)
                    const float ahead=v.z*glow_projection_._34;
                    const bool inside=!f.switched && f.seen_frame+2>r_.frame && ahead>1.f && fabsf(v.x*glow_projection_._11)<kInside*ahead &&
                        fabsf(v.y*glow_projection_._22)<kInside*ahead && away<=drawn.seen_from+kSeenFrom;
                    drawn.missed=inside ? drawn.missed+float((std::min)((std::max)(passed,0.0),0.1)) : 0.f;   // (seconds)
                    if (drawn.missed>=kMissed) { ++flame_off; read(); (away<=kNear ? kind.off_near : kind.off_far)=true; }
                }
                for (auto &[key,kind]:flame_kinds_) if (kind.read_frame==r_.frame && kind.most>0) {
                    float share=0;
                    if (kind.reading>=0) share=(std::min)(kind.reading/kind.most,1.f);
                    else if (kind.off_near) share=0;
                    else if (kind.far_on) share=1;
                    else if (!kind.off_far) continue;   // (only a faint far draw: no reading)
                    kind.share+=(share-kind.share)*ease;
                }
                for (uint32_t k=0;k<flame_lamps_.size();++k) {
                    FlameLamp &l=flame_lamps_[k];
                    const LampFlame &first=flames[l.first];
                    // Its share: its first flame's kind's (the flame or glow itself; a lantern's glass is drawn another way),
                    // or, while that one has not been drawn, the most of its other pictures' kinds.
                    float size=0,glow=0,share=0,brightest=0,now[3]{}; bool drawn_once=false,lately=false,first_drawn=false,own_drawn=false,first_now=false;
                    DirectX::XMFLOAT3 own=first.at;   // (where its flame is drawn: its first picture with a drawn place)
                    for (const uint32_t i:l.flames) {
                        const auto d=flame_drawn_.find(flames[i].id);
                        if (d==flame_drawn_.end()) continue;
                        const FlameDrawn &drawn=d->second;
                        drawn_once=true; lately=lately || drawn.frame+kSwitchedKept>r_.frame;
                        if (drawn.placed && !own_drawn) {
                            own_drawn=true; own={flames[i].at.x+drawn.off[0],flames[i].at.y+drawn.off[1],flames[i].at.z+drawn.off[2]};
                        }
                        size=(std::max)(size,drawn.size);
                        if (flame_glow_[i]) glow=(std::max)(glow,drawn.size);
                        const auto kind=flame_kinds_.find(flame_kind(flames[i]));
                        if (kind!=flame_kinds_.end() && !first_drawn) {
                            if (i==l.first) { share=kind->second.share; first_drawn=true; } else share=(std::max)(share,kind->second.share);
                        }
                        const float most=(std::max)(drawn.colour[0],(std::max)(drawn.colour[1],drawn.colour[2]));
                        // (however faint: a small flame's sheet is drawn at a hundredth of a lamp glow's level, Castle Oztroja's torches)
                        // Its first picture's colour; another's (the brightest) only in a frame without that one.
                        if (drawn.frame+2>r_.frame && most>0 && (i==l.first || (!first_now && most>brightest))) {
                            brightest=most; first_now=i==l.first; for (int c=0;c<3;++c) now[c]=drawn.colour[c]/most;
                        }
                        if (kind!=flame_kinds_.end() && i==l.first && drawn.placed) {   // (what every copy of its kind shows: see FlameKind)
                            FlameKind &k=kind->second;
                            k.drawn=true; k.rise=-drawn.off[1]; k.size=(std::max)(k.size,drawn.size);
                            if (l.tint[0]+l.tint[1]+l.tint[2]>0) memcpy(k.tint,l.tint,sizeof k.tint);
                        }
                    }
                    if (const bool had=l.tint[0]+l.tint[1]+l.tint[2]>0; brightest>0 && (first_now || !had))   // (eased: a fire's frames differ)
                        for (int c=0;c<3;++c) l.tint[c]=had ? l.tint[c]+(now[c]-l.tint[c])*0.05f : now[c];
                    if (const auto g=kind_gain_.find(kind_of(first)); g!=kind_gain_.end()) share=g->second;   // (see FlameLamp)
                    // Not drawn yet: as its kind's drawn copies, where the game has run it.
                    if (!drawn_once && first.ran && !first.switched && !(fabsf(first.at.x)<0.5f && fabsf(first.at.z)<0.5f))
                        if (const auto kind=flame_kinds_.find(flame_kind(first)); kind!=flame_kinds_.end() && kind->second.drawn) {
                            const FlameKind &k=kind->second;
                            drawn_once=true; size=k.size; own.y=first.at.y-k.rise;
                            if (flame_glow_[l.first]) glow=k.size;
                            if (!kind_gain_.count(kind_of(first))) share=k.share;
                            if (!(l.tint[0]+l.tint[1]+l.tint[2]>0)) memcpy(l.tint,k.tint,sizeof l.tint);
                        }
                    // (One the server switches: only while the game has drawn it within the last 90 frames.)
                    if (!drawn_once || (first.switched && !lately) || !(l.tint[0]+l.tint[1]+l.tint[2]>0)) continue;
                    if (!l.placed || d2(own,l.from)>kPlacedAnew*kPlacedAnew) place(l,own);
                    // Its own light, where the game has none for it: its kind's in the whole game, else by its picture's size
                    // (no draw of it had its corners in memory: a middle lamp's).
                    float reach=l.kind_reach,full=l.kind_power;
                    const float kind_reach=reach,kind_full=full;
                    if (reach>0 && full>0) lamp_cap(glow,reach,full);
                    else lamp_of_size(size>0 ? size : kMiddleLamp,reach,full);
                    const bool held=kind_reach>0 && kind_full>0 && (reach<kind_reach || full<kind_full);
                    const float raw=full*share;
                    const auto found=flame_lamp_power_.find(first.id);
                    float &power=found!=flame_lamp_power_.end() ? found->second : (flame_lamp_power_[first.id]=raw);
                    power+=(raw-power)*ease;
                    // (On: at a twentieth of its full strength or more; at a held 12:00 the game still draws Upper Jeuno's
                    // glows at about 2 %. On or off, a light of the game's own at it is moved to its flame, below.)
                    flame_lit.push_back({k,size,share,reach,power,0.f,0.f,power>0.05f*full,false,false,glow,held});
                }
            }
            // (A glowing crystal's light, the game's or ours, is as wide as the crystal: nothing inside it blocks it.)
            const auto width_of=[](const LampFlame &f) { return f.glow==GlowCrystal ? kCrystalWidth : 0.f; };
            for (Near &e:nearest) for (const LampLight *z:lights_with_flame_) if (d2(z->at,e.point)<=kMoved) {
                const DirectX::XMFLOAT3 &at=flames[size_t(z->flame)].at;
                e.lamp.at[0]=at.x; e.lamp.at[1]=at.y; e.lamp.at[2]=at.z; e.lamp.size=width_of(flames[size_t(z->flame)]);
                e.kind=1; ++moved;
                break;
            }
            // The twin's light at full strength, times its schedule's share now: its kind's newest reading (its own may
            // be as old as the last time the game ran it), 1 for a light with no schedule.
            const auto share=[&](uint64_t kind,float fallback) { const auto g=kind_gain_.find(kind); return g!=kind_gain_.end() ? g->second : fallback; };
            const auto share_of=[&](const LampLight &t) { return t.always ? 1.f : t.flame>=0 && size_t(t.flame)<flames.size() ? share(kind_of(flames[size_t(t.flame)]),t.gain) : t.gain; };
            const size_t added_from=nearest.size();
            for (const AddedLamp &a:added_lamps_) {
                const LampFlame &f=flames[a.flame];
                if (f.switched && !f.ran) continue;   // (one the server switches, not seen lit since the zone was entered)
                const auto twin=zone_lights_.find(a.twin);
                if (twin==zone_lights_.end() || !twin->second.lit) continue;
                const LampLight &t=twin->second;
                const float twin_share=share_of(t);
                float raw=t.full*twin_share,reach=t.light.Range,colour[3]{t.colour[0],t.colour[1],t.colour[2]};
                if (!(reach>0) || !std::isfinite(raw) || !(colour[0]+colour[1]+colour[2]>0)) continue;
                if (f.own_power>0) {   // a part's lamp: the light the game gives it when its part is loaded, on its own schedule
                    raw=f.own_power*(f.own_always ? 1.f : share(kind_of(f),twin_share)); reach=f.own_range;
                    colour[0]=f.own_colour[0]; colour[1]=f.own_colour[1]; colour[2]=f.own_colour[2];
                }
                const auto found=added_lamp_power_.find(f.id);   // (new: from dark, it fades in; one that takes over from a part's light, at once)
                float &power=found!=added_lamp_power_.end() ? found->second : (added_lamp_power_[f.id]=added_at_once_.erase(f.id) ? raw : 0.f);
                power+=(raw-power)*ease;
                if (!(power>1e-4f)) continue;
                nearest.push_back({0.f,{{f.at.x,f.at.y,f.at.z},reach,{colour[0]*power,colour[1]*power,colour[2]*power},width_of(f)},f.at,2});
                ++added;
            }
            const size_t added_to=nearest.size();
            for (const PieceLamp &l:piece_lamps_) {   // (a dark lantern copy: its twin's light, as a lamp without a light's; not while its piece is hidden)
                const auto piece=scenery_->registry.objects.find(l.piece);
                const auto twin=zone_lights_.find(l.twin);
                if (piece==scenery_->registry.objects.end() || piece->second.hidden || twin==zone_lights_.end() || !twin->second.lit) continue;
                const LampLight &t=twin->second;
                const float raw=t.full*share_of(t),reach=t.light.Range;
                if (!(reach>0) || !std::isfinite(raw) || !(t.colour[0]+t.colour[1]+t.colour[2]>0)) continue;
                float &power=piece_lamp_power_.try_emplace(l.piece,0.f).first->second;   // (from dark, it fades in)
                power+=(raw-power)*ease;
                if (!(power>1e-4f)) continue;
                const float width=t.flame>=0 && size_t(t.flame)<flames.size() ? width_of(flames[size_t(t.flame)]) : 0.f;
                nearest.push_back({0.f,{{l.at.x,l.at.y,l.at.z},reach,{t.colour[0]*power,t.colour[1]*power,t.colour[2]*power},width},l.at,2});
                ++added;
            }
            // A crystal's own light: always on, a little weaker and shorter than a street torch's (reach 10, power 7), in
            // the colour of the game's lights at the zone's other crystals where it has any (a Cloister's arena crystals:
            // its element's), else its kind's as the game draws it (crystal_kind_colours_; pale blue until one is drawn).
            float zone_crystals[3]{};
            if (look_used_.lamps_crystals && !crystal_lamps_.empty()) for (const LampLight *z:lights_with_flame_)
                if (size_t(z->flame)<flames.size() && flames[size_t(z->flame)].glow==GlowCrystal) for (int i=0;i<3;++i) zone_crystals[i]+=z->colour[i];
            const float zone_most=(std::max)(zone_crystals[0],(std::max)(zone_crystals[1],zone_crystals[2]));
            if (look_used_.lamps_crystals) for (const uint32_t c:crystal_lamps_) {
                if (size_t(c)>=flames.size()) continue;
                const LampFlame &f=flames[c];
                if (f.switched && !f.ran) continue;
                constexpr float kReach=8.f,kPower=4.f;
                const auto found=added_lamp_power_.find(f.id);
                float &power=found!=added_lamp_power_.end() ? found->second : (added_lamp_power_[f.id]=0.f);
                power+=(kPower-power)*ease;
                if (!(power>1e-4f)) continue;
                auto colour=crystal_colour(kind_of(f));
                if (zone_most>0) for (int i=0;i<3;++i) colour[i]=zone_crystals[i]/zone_most;
                nearest.push_back({0.f,{{f.at.x,f.at.y,f.at.z},kReach,{colour[0]*power,colour[1]*power,colour[2]*power},kCrystalWidth},f.at,2});
                ++added;
            }
            // Flame-first lamps into the list: the nearest light of the game's within 4 units of one, or its twin's the
            // rules above gave it, is that lamp's, and is moved to where its flame is drawn (the game's own lighting
            // still leaves it out, by the place the game has it at); a lamp with neither in the list, and on, gets a
            // light of our own.
            uint32_t flame_took=0;
            if (!flame_lit.empty()) {
                // Each such light is the lamp's nearest to it, and of a lamp's the nearest: a hearth 3 units from a desk lamp
                // took that lamp's light, whichever of the two came first (Southern San d'Oria's houses).
                static thread_local std::vector<size_t> light_of;   // (per lamp of the frame: its light in the list)
                static thread_local std::vector<float> light_away;
                light_of.assign(flame_lit.size(),SIZE_MAX); light_away.assign(flame_lit.size(),FLT_MAX);
                constexpr float kTakes=4.f*4.f;
                for (size_t e=0;e<added_to;++e) {
                    if (e>=game_lights && e<added_from) continue;
                    size_t lamp=SIZE_MAX; float least=kTakes;
                    for (size_t j=0;j<flame_lit.size();++j)
                        if (const float d=d2(nearest[e].point,flame_lamps_[flame_lit[j].lamp].at); d<=least) { lamp=j; least=d; }
                    if (lamp!=SIZE_MAX && least<light_away[lamp]) { light_of[lamp]=e; light_away[lamp]=least; }
                }
                // (a light of the game's held to its lamp's painted glow: its strength as it is in this frame, and its reach)
                const auto hold=[](float glow,look::Lamp &light) {
                    const float now=(std::max)(light.colour[0],(std::max)(light.colour[1],light.colour[2]));
                    float reach=light.reach,power=now;
                    lamp_cap(glow,reach,power);
                    const bool held=reach<light.reach || power<now;
                    if (power<now) for (float &c:light.colour) c*=power/now;
                    light.reach=reach;
                    return held;
                };
                for (size_t j=0;j<flame_lit.size();++j) {
                    FlameLit &l=flame_lit[j];
                    const FlameLamp &lamp=flame_lamps_[l.lamp];
                    const DirectX::XMFLOAT3 &at=lamp.at;
                    const size_t best=light_of[j];
                    if (best!=SIZE_MAX) {
                        Near &e=nearest[best];
                        l.took=true; l.held=hold(l.glow,e.lamp); l.took_reach=e.lamp.reach;
                        l.took_power=(std::max)(e.lamp.colour[0],(std::max)(e.lamp.colour[1],e.lamp.colour[2]));
                        e.lamp.at[0]=at.x; e.lamp.at[1]=at.y; e.lamp.at[2]=at.z; e.lamp.size=lamp.width; e.kind=1; ++flame_took;
                        continue;
                    }
                    // Its nearest neighbour of its kind with a light of the game's (see FlameLamp).
                    size_t twin=SIZE_MAX; float least=40.f*40.f;
                    const LampFlame &f=flames[lamp.first];
                    for (size_t k=0;k<flame_lit.size();++k) {
                        if (light_of[k]==SIZE_MAX) continue;
                        const FlameLamp &other=flame_lamps_[flame_lit[k].lamp];
                        const LampFlame &g=flames[other.first];
                        if (g.shown!=f.shown || g.sheet!=f.sheet || g.folder!=f.folder) continue;
                        if (const float d=d2(other.at,at); d<least) { twin=k; least=d; }
                    }
                    if (twin!=SIZE_MAX) {
                        look::Lamp as=nearest[light_of[twin]].lamp;   // (a copy: the list grows)
                        l.twin=true; l.held=hold(l.glow,as); l.took_reach=as.reach; l.took_power=(std::max)(as.colour[0],(std::max)(as.colour[1],as.colour[2]));
                        as.at[0]=at.x; as.at[1]=at.y; as.at[2]=at.z; as.size=lamp.width;
                        if (l.took_power>1e-4f) nearest.push_back({0.f,as,at,2});
                    } else if (l.on) {
                        const float *colour=lamp.kind_colour[0]+lamp.kind_colour[1]+lamp.kind_colour[2]>0 ? lamp.kind_colour : lamp.tint;
                        nearest.push_back({0.f,{{at.x,at.y,at.z},l.reach,{colour[0]*l.power,colour[1]*l.power,colour[2]*l.power},lamp.width},at,2});
                    }
                }
                // (one that is off and has no light of the game's: not lit)
                flame_lit.erase(std::remove_if(flame_lit.begin(),flame_lit.end(),[](const FlameLit &l) { return !l.took && !l.twin && !l.on; }),flame_lit.end());
            }
            if (look_used_.lamps_flames) {
                flame_lamps_least_=(std::min)(flame_lamps_least_,uint32_t(flame_lit.size())); flame_lamps_most_=(std::max)(flame_lamps_most_,uint32_t(flame_lit.size()));
                flame_lamps_took_most_=(std::max)(flame_lamps_took_most_,flame_took); flame_off_most_=(std::max)(flame_off_most_,flame_off);
            }
            if (lamp_restarts_!=registry->restarts()) {   // the game's lamp objects started anew: nothing may have blinked
                if (lamp_restarts_) log("native: lamps you see: the game's lamp objects started anew (a part of the zone swapped): this frame's list "
                    "has %zu lights before the nearest are chosen, %u lit from their flame and %u given one; the frame before %u, %u and %u",
                    nearest.size(),moved,added,lamps_in_list_last_,lamps_moved_last_,lamps_added_last_);
                lamp_restarts_=registry->restarts();
            }
            lamps_in_list_last_=uint32_t(nearest.size()); lamps_moved_last_=moved; lamps_added_last_=added;
            if (lamp_list_due_) {   // the ball check's list: every kind, and every flame within 40 units of the character
                lamp_list_due_=false;
                // (and the lamp pieces' glass, as they are next drawn; and the NPCs within 10 units, by their look's model)
                scenery_->registry.glass_log_at=light_centre_; ++scenery_->registry.glass_log_stamp;
                for (const auto &[key,o]:scenery_->registry.actor_objects) {
                    if (!o || !o->model || o->entity_id<0x1000000) continue;   // (NPCs only: a player's server id is below that)
                    const float dx=o->origin.x-light_centre_.x,dy=o->origin.y-light_centre_.y,dz=o->origin.z-light_centre_.z;
                    if (dx*dx+dy*dy+dz*dz<=10.f*10.f)
                        log("native: lamps you see: list: an NPC of model %u at %.2f %.2f %.2f%s",o->model,o->origin.x,o->origin.y,o->origin.z,o->hidden ? " (hidden)" : "");
                }
                const auto name=[](uint32_t tag,char out[5]) { for (unsigned i=0;i<4;++i) { const char c=char((tag>>(8*i))&255); out[i]=!c ? ' ' : c>=32 && c<=126 ? c : '?'; } out[4]=0; };
                char a[5],b[5],c[5];
                struct Count { uint32_t all=0,by=0; };
                static thread_local std::unordered_map<uint64_t,Count> counts;
                counts.clear();
                for (size_t i=0;i<flames.size();++i) { Count &k=counts[kind_of(flames[i])]; ++k.all; k.by+=flame_by_[i]&1; }
                for (const auto &[id,k]:counts) {
                    name(uint32_t(id),a);
                    log("native: lamps you see: list: kind %s (%s): %u in the zone's files, %u by a light%s",a,(id>>32) ? "sheet" : "picture",k.all,k.by,
                        lamp_kinds_.count(id) ? ": a light source's" : "");
                }
                for (size_t i=0;i<flames.size();++i) {
                    const LampFlame &f=flames[i];
                    const float away=sqrtf(d2(f.at,light_centre_));
                    if (away>40.f) continue;
                    bool ours=false;
                    for (const AddedLamp &l:added_lamps_) if (l.flame==i) { ours=true; break; }
                    name(f.folder,a); name(f.tag,b); name(f.shown,c);
                    char ran[48];
                    if (f.ran) snprintf(ran,sizeof ran,"last run %llu frames ago",static_cast<unsigned long long>(r_.frame-f.seen_frame));
                    else snprintf(ran,sizeof ran,"not run by the game yet");
                    log("native: lamps you see: list: %s/%s shows %s (%s) at %.2f %.2f %.2f, %.1f units from you: %s%s%s; %s",a,b,c,
                        f.sheet ? "sheet" : "picture",f.at.x,f.at.y,f.at.z,away,(flame_by_[i]&2) ? "a scenery light by it" :
                        (flame_by_[i]&1) ? "a light for characters by it" : "no light by it",
                        !(flame_by_[i]&4) ? ", not a light source's kind" : (flame_by_[i]&10)==8 ? ", its lamp has a light" : "",
                        !ours ? ((flame_by_[i]&14)==4 ? " (a lamp of ours stands within 2 units)" : "") :
                        f.switched && !f.ran ? ", the server switches it and it has not been seen lit" : ", GIVEN A LIGHT",ran);
                }
                for (const FlameLit &l:flame_lit) {   // (lamps_flames: each lamp lit from its own picture)
                    const FlameLamp &lamp=flame_lamps_[l.lamp];
                    const LampFlame &f=flames[lamp.first];
                    const float away=sqrtf(d2(f.at,light_centre_));
                    if (away>150.f) continue;
                    name(f.folder,a); name(f.tag,b); name(f.shown,c);
                    char took[160];
                    const bool by_kind=lamp.kind_reach>0 && lamp.kind_power>0,kind_colour=lamp.kind_colour[0]+lamp.kind_colour[1]+lamp.kind_colour[2]>0;
                    const float *own_colour=kind_colour ? lamp.kind_colour : lamp.tint;
                    snprintf(took,sizeof took,"a light of its own, %s, %s",by_kind ? "as strong as the game lights its kind elsewhere" : "sized by its picture",
                        kind_colour ? "in the game's colour for its kind" : "in its picture's colour");
                    if (l.took) snprintf(took,sizeof took,"NOT USED: the game's light for it or its twin's (reach %.1f, strength %.2f) stands at its flame",l.took_reach,l.took_power);
                    if (l.twin) snprintf(took,sizeof took,"NOT USED: a light of its own, its nearest lit neighbour's of its kind as it is now (reach %.1f, strength %.2f)",l.took_reach,l.took_power);
                    // (its first picture as the game last drew it: how long ago, and how bright against its kind's brightest)
                    char last[64]="";
                    if (const auto d=flame_drawn_.find(f.id); d!=flame_drawn_.end()) {
                        const auto kind=flame_kinds_.find(kind_of(f)^(uint64_t(f.folder)*0x9e3779b97f4a7c15ull));
                        snprintf(last,sizeof last,"; last drawn %llu frames ago at %.0f %% of its kind's brightest",
                            static_cast<unsigned long long>(r_.frame-d->second.frame),
                            kind!=flame_kinds_.end() && kind->second.most>0 ? 100.f*d->second.now/kind->second.most : 0.f);
                    }
                    log("native: lamps you see: list: flame-first: %s/%s shows %s at %.2f %.2f %.2f, %.1f units from you, %zu pictures, drawn %.2f units "
                        "across, at %.1f %% of full: reach %.1f, power %.2f, colour %.2f %.2f %.2f, %s%s",a,b,c,f.at.x,f.at.y,f.at.z,away,lamp.flames.size(),
                        l.size,100.f*l.share,l.reach,l.power,own_colour[0],own_colour[1],own_colour[2],took,last);
                    if (d2(lamp.from,f.at)>0.01f)
                        log("native: lamps you see: list: flame-first: ... its flame is drawn at %.2f %.2f %.2f, %.2f units from its place",
                            lamp.from.x,lamp.from.y,lamp.from.z,sqrtf(d2(lamp.from,f.at)));
                    if (const auto d=flame_drawn_.find(f.id); d!=flame_drawn_.end() && d->second.elsewhere)
                        log("native: lamps you see: list: flame-first: ... DRAWN AT OTHER PLACES TOO (%u draws so far): one light, at the first place drawn",
                            d->second.elsewhere);
                    if (l.held) {
                        float most_reach=FLT_MAX,most_power=FLT_MAX;
                        lamp_cap(l.glow,most_reach,most_power);
                        log("native: lamps you see: list: flame-first: ... HELD to its painted glow, %.2f units across: no more than reach %.1f, power %.2f",
                            l.glow,most_reach,most_power);
                    }
                    if (lamp.width>0)
                        log("native: lamps you see: list: flame-first: ... its light moved off the wall into its lantern, %.2f %.2f %.2f, %.2f units wide",
                            lamp.at.x,lamp.at.y,lamp.at.z,lamp.width);
                }
                // (... and each lamp of the list within 40 units that is not lit this way, picture by picture: what the game drew of it)
                if (look_used_.lamps_flames) for (size_t k=0;k<flame_lamps_.size();++k) {
                    const FlameLamp &lamp=flame_lamps_[k];
                    const float away=sqrtf(d2(flames[lamp.first].at,light_centre_));
                    bool lit=false;
                    for (const FlameLit &l:flame_lit) lit=lit || l.lamp==k;
                    if (lit || away>40.f) continue;
                    for (const uint32_t i:lamp.flames) {
                        const LampFlame &f=flames[i];
                        name(f.folder,a); name(f.tag,b); name(f.shown,c);
                        const auto d=flame_drawn_.find(f.id);
                        const auto kind=flame_kinds_.find(kind_of(f)^(uint64_t(f.folder)*0x9e3779b97f4a7c15ull));
                        char drew[200]="the game's draws of it never seen";
                        if (d!=flame_drawn_.end())
                            snprintf(drew,sizeof drew,"last drawn %llu frames ago in colour %.3f %.3f %.3f, %.2f units across; its kind at %.1f %% of full",
                                static_cast<unsigned long long>(r_.frame-d->second.frame),d->second.colour[0],d->second.colour[1],d->second.colour[2],
                                d->second.size,kind!=flame_kinds_.end() ? 100.f*kind->second.share : -1.f);
                        log("native: lamps you see: list: flame-first: NOT LIT: %s/%s shows %s (%s) at %.2f %.2f %.2f, %.1f units from you%s%s: %s; "
                            "last run %llu frames ago",a,b,c,f.sheet ? "sheet" : "picture",f.at.x,f.at.y,f.at.z,away,i==lamp.first ? ", its lamp's first" : "",
                            f.switched ? ", one the server switches" : "",drew,f.ran ? static_cast<unsigned long long>(r_.frame-f.seen_frame) : 0ull);
                    }
                }
                for (const PieceLamp &l:piece_lamps_) {
                    const float away=sqrtf(d2(l.at,light_centre_));
                    const auto twin=zone_lights_.find(l.twin);
                    if (away<=40.f && twin!=zone_lights_.end())
                        log("native: lamps you see: list: a copy of lamp model %s at %.2f %.2f %.2f, %.1f units from you, dark in the game: GIVEN A LIGHT "
                            "(its twin's, at %.1f %.1f %.1f)",l.model,l.at.x,l.at.y,l.at.z,away,twin->second.at.x,twin->second.at.y,twin->second.at.z);
                }
            }
        }
        // Crystal NPCs (lamps_crystals), by their look's model (the server's, the same on every client): Home Points (51;
        // also the beastmen strongholds' Huge Crystals), Ethereal Ingresses (2492), Waypoints (2420) and Veridical
        // Confluxes (2402, 2321). Each lights from its crystal's middle, `middle` units above its place (+y is down), as a
        // light `width` units across, the crystal's size, so its own body never blocks it (the shaders' lamp_stop), in
        // the crystal's colour. (Measured in game: a Home Point's pale blue crystal floats from 0.1 to 2.2 units up; an
        // Ingress is a white swirl; a Waypoint is a small gold frame whose essence, a blue glow at its lower tip, floats
        // 0.7 up (by noon and by night 0 red, 0.42 green to 1 blue over what is around it; a little red added, as it
        // looks); a Conflux's pink core glows between its two halves, 2 up; the [S] zones' Confluxes glow violet.)
        struct CrystalModel { uint16_t model; float middle,width,colour[3]; };
        static constexpr CrystalModel kCrystalModels[]{{51,1.2f,2.4f,{0.55f,0.75f,1.f}},{2492,1.8f,2.f,{1.f,0.9f,0.8f}},
            {2420,0.7f,1.6f,{0.3f,0.45f,1.f}},{2402,2.f,4.5f,{1.f,0.58f,0.79f}},{2321,2.f,4.5f,{0.7f,0.5f,1.f}}};
        if (look_used_.lamps_crystals) for (const auto &[key,o]:scenery_->registry.actor_objects) {
            if (!o || o->hidden || o->entity_id<0x1000000) continue;   // (an NPC's server id: never a player)
            const auto m=std::find_if(std::begin(kCrystalModels),std::end(kCrystalModels),[&](const CrystalModel &c) { return c.model==o->model; });
            if (m==std::end(kCrystalModels)) continue;
            constexpr float kReach=10.f,kPower=4.f;
            const auto found=crystal_npc_power_.find(key);
            float &power=found!=crystal_npc_power_.end() ? found->second : (crystal_npc_power_[key]=0.f);
            power+=(kPower-power)*ease;
            if (!(power>1e-4f)) continue;
            const float *colour=m->colour;
            const DirectX::XMFLOAT3 at{o->origin.x,o->origin.y-m->middle,o->origin.z};
            nearest.push_back({0.f,{{at.x,at.y,at.z},kReach,{colour[0]*power,colour[1]*power,colour[2]*power},m->width},at,2});
            ++added;
        }
        lamps_moved_least_=(std::min)(lamps_moved_least_,moved); lamps_moved_most_=(std::max)(lamps_moved_most_,moved);
        lamps_added_least_=(std::min)(lamps_added_least_,added); lamps_added_most_=(std::max)(lamps_added_most_,added);
        // (Chosen by how near their light comes to the character, at the reach they will carry: not to the eye,
        // which circles the character with every turn of the camera. So the set does not turn with the camera, and the
        // light meters, which keep what they saw, are given the same lamps wherever the camera looks.)
        for (Near &e:nearest) {
            const float dx=e.lamp.at[0]-light_centre_.x,dy=e.lamp.at[1]-light_centre_.y,dz=e.lamp.at[2]-light_centre_.z;
            e.score=sqrtf(dx*dx+dy*dy+dz*dz)-e.lamp.reach*(own ? look_used_.lamp_reach : 1.f);
        }
        const auto nearer=[](const Near &a,const Near &b) { return a.score<b.score; };
        size_t count=0;
        if (look_used_.lamps_all) {   // every lamp within range, the nearest first, as many as fit
            std::sort(nearest.begin(),nearest.end(),nearer);
            size_t in_range=0;
            while (in_range<nearest.size() && nearest[in_range].score<kLampsRange) ++in_range;
            count=(std::min)(in_range,size_t(look::max_lamps));
            if (in_range>=lamps_in_range_most_) { lamps_in_range_most_=uint32_t(in_range); lamps_lit_then_=uint32_t(count); }
            lamps_over_frames_+=in_range>count;
        } else {
            count=(std::min)(nearest.size(),size_t(32));
            std::partial_sort(nearest.begin(),nearest.begin()+count,nearest.end(),nearer);
        }
        for (size_t i=0;i<count;++i) {
            frame_lamps_[i]=nearest[i].lamp;
            frame_lamp_kinds_[i]=nearest[i].kind;
            frame_lamp_lookup_.add(nearest[i].point);
        }
        frame_lamp_lookup_.finish();
        frame_lamp_count_=uint32_t(count);
    }
}
// ... and into the hand-off's slot: as our own lights they carry `lamp_reach` times the game's reach, in the picture and
// in the meters alike.
void look_lamps_slot(look::Slot &slot) {
    slot.lamp_count=0;
    memset(slot.lamp_kinds,0,sizeof slot.lamp_kinds); memset(slot.lamp_own,255,sizeof slot.lamp_own); memset(slot.lamp_peak,0,sizeof slot.lamp_peak); slot.lamp_show=0; slot.lamp_body=0;
    slot.lamp_marked=slot.lamp_direct>0 && lamps_marked_ && frame_lamps_frame_==r_.frame;
    if ((slot.lamp_gain>0 || slot.lamp_direct>0) && frame_lamps_frame_==r_.frame) {
        for (uint32_t i=0;i<frame_lamp_count_;++i) {
            slot.lamp[i]=frame_lamps_[i];
            // (a crystal's light keeps its own width, the crystal's: the shaders' lamp_stop ends its rays at its edge)
            if (slot.lamp_direct>0) { slot.lamp[i].reach*=look_used_.lamp_reach; slot.lamp[i].size=(std::max)(look_used_.lamp_size,frame_lamps_[i].size); }
            slot.lamp_kinds[i/16]|=uint32_t(frame_lamp_kinds_[i]&3)<<(2*(i%16));
        }
        slot.lamp_count=frame_lamp_count_;
        slot.lamp_show=slot.lamp_direct>0 && look_used_.lamps_balls;
        // A lamp's glass (SceneRegistry::lamp_glass: its lantern, within 1.5 units of the flame) is lit evenly by it.
        // The glass glows within 0.4 units of its light: Port Jeuno's wall lamps are one surface, glass and bracket, and at
        // 1.5 units the bracket glowed with it; the glass sits within 0.4 of the flame.
        if (slot.lamp_direct>0 && look_used_.lamps_body) { const float glass=0.4f; memcpy(&slot.lamp_body,&glass,4); }   // (as its bits; 0: none)
    }
    effect_lights_slot(slot);   // (light from spells and abilities, after the lamps: effect_lights.inl)
    personal_light_slot(slot);   // (A's fork: a light of your own, after the spells': effect_lights.inl)
    target_light_slot(slot);     // (A's fork: a light at your target's feet: effect_lights.inl)
    named_lights_slot(slot);     // (A's fork: lights on named things: named_lights.inl)
    casting_lights_slot(slot);   // (A's fork: glows at whoever casts: named_lights.inl)
    bounce_lamps_sent_=slot.lamp_count;
    if ((slot.lamp_gain>0)!=bounce_lamps_said_) {   // one line at each change (cost runs split their phases by it)
        bounce_lamps_said_=slot.lamp_gain>0;
        const look::Lamp first=slot.lamp_count ? slot.lamp[0] : look::Lamp{};
        log("native: bounce lamps: %s from frame %llu (%u lamps and torches near the character, %u of them dimmed by the game for the camera's distance and taken at their own strength; the nearest: reach %.1f, light %.2f %.2f %.2f at 1 unit)",
            bounce_lamps_said_ ? "on" : "off",static_cast<unsigned long long>(r_.frame),slot.lamp_count,frame_lamps_dimmed_,first.reach,first.colour[0],first.colour[1],first.colour[2]);
    }
    if ((slot.lamp_direct>0 && look_used_.lamp_size>0)!=lamp_soft_said_) {   // (the same, for soft lamp shadows)
        lamp_soft_said_=!lamp_soft_said_;
        log("native: lamp soft: %s from frame %llu",lamp_soft_said_ ? "on" : "off",static_cast<unsigned long long>(r_.frame));
    }
    if ((slot.lamp_marked!=0)!=lamps_marked_said_) {   // one line at each change (cost runs split their phases by it)
        lamps_marked_said_=slot.lamp_marked!=0;
        log("native: lamp characters: %s from frame %llu",lamps_marked_said_ ? "on" : "off",static_cast<unsigned long long>(r_.frame));
    }
    if ((slot.lamp_direct>0)!=own_lamps_said_) {
        own_lamps_said_=slot.lamp_direct>0;
        log("native: own lamps: %s from frame %llu (%u lamps and torches near the character, %u of them dimmed by the game for the camera's distance and taken at their own strength; characters, trees and fences %s)",
            own_lamps_said_ ? "on" : "off",static_cast<unsigned long long>(r_.frame),slot.lamp_count,frame_lamps_dimmed_,slot.lamp_marked ? "too" : "keep the game's");
    }
}

// characters receive. A lit fixed-function character
// draw into the world picture, between our scenery (which opens the sun's two pictures) and the cut (which copies them
// out), takes a three-target variant of the fixed-function pipeline (FFVS_SUN_TERM, pipeline.cpp): beside its colour its
// sun share and its depth, negated, as our scenery writes them, so the helper traces it like any receiver. Which of
// its lights are the sun is sun_bodies.hpp's rule against this frame's zone light (sun_light_ and its colour here).
// Everything else (the switch off, the sun off, no zone light, no copy of the sun on the body, the eyes, the interface,
// shadow maps, reflections, after the cut) keeps today's pipeline: no extra target and no extra pipeline.
float sun_light_diffuse_[3]{};
uintptr_t body_scope_actor_=0;   // the body the game's model draw is drawing (scene_actor_body_scope), 0 outside one
// Set by our body draws for their passes: our main-view draw of this body is under way (sun_body_main_); this view is
// the world picture's or its fading copy's (sun_body_view_); the body's sun copies by light slot (-1: none set, a draw
// of the game's own, whose copies come from the lights it set); on a fading body's offscreen pass twice its alpha byte
// over 255: the game's quad lays the body over the picture by that times the body's own alpha (1: not fading).
bool sun_body_main_=false, sun_body_view_=false, sun_body_off_=false;   // off: an Invisible body over the light (draw_actor_faded)
int64_t sun_body_mask_=-1;
float sun_body_fade_=1.f;
float pscommon_fade_=0.f;        // the fade the bound pixel constants carry (aref.y; 0: none)
uint32_t sun_draw_mask_=0;       // prepare: this draw's sun copies (0: today's pipeline)
uint32_t ff_sun_bound_=0;        // the copies the bound fixed-function constants weigh
uint32_t ff_shape_bound_=0;      // ... and the shaped light they were built with (sun_shape_serial_)
// The tuning tab's characters in shade this frame (with our own light in use), and what the bound constants were built
// with (its value, the draw's colour sources).
float sun_body_shade_=0.f, ff_shade_bound_=0.f;
// A character's draw in a zone whose fixed light the game keeps, in a frame of our own light: the share of the game's
// ambient and directional light it keeps (Cave Brightness); 1 for any other draw. And as bound.
float ff_fixed_bound_=1.f;
float body_fixed_light() const {
    const bool eye=independent_view_target_ && (independent_view_target_->view_id==1 || independent_view_target_->view_id==2);
    if (!sun_fixed_kept_ || sun_light_frame_!=r_.frame || (!body_scope_actor_ && !(eye && sun_body_view_))) return 1.f;
    return look_used_.cave_light;
}
uint32_t ff_shade_sources_=0;
bool sun_char_ambient_off_=false, ff_ambient_off_bound_=false;   // the check "characters' ambient light off" this frame; as bound
bool sun_bound_=false;           // the bound targets include the sun's two pictures
// What a lit character draw into the world picture is to its sun share: prepare says (sun_body_draw, bind_targets) and
// emit_prepared_draw counts it once it is drawn (a draw of a body our copy covers is not; one prepared again on a new
// command list counts once). Late: after the cut. Missed: the sun's pictures not open this frame (the helper not ready,
// a zone change), at another size, or no depth bound.
enum SunDrawKind : uint8_t { SunDrawNone, SunDrawShare, SunDrawLate, SunDrawMissed };
uint8_t sun_draw_kind_=SunDrawNone;
uint64_t sun_body_draws_[4]{}, sun_body_stock_draws_=0;   // by kind, since the last 600-frame sun line
// The game's own sun-lit scenery layers: after our
// scenery the game lays lit, see-through copies of stone over it (covered floors and walls near an opening), carrying
// the zone's sun in the view's space. With our own light they take the same variant as a character (FFVS_SUN_TERM): their
// sun share goes over the share below by their alpha (Pipeline::get), the depth stays the surface's they lie on, and
// the helper's ray from that surface decides whether the sun reaches them. This frame's zone light in the world view's
// space (their lights come in it); prepare: this draw is one; the check "FFXI's own light off" this frame and as the
// bound constants were built; the tuning tab's shadow darkness, as our scenery takes it; their draws since the last line.
float sun_light_view_[3]{};
// Our light on everything, this frame: our own light is in use, the
// switch is on and the zone's light is the sun or moon (its direction's z is exactly 0, as the game's arc gives it; a
// fixed light, a cave's, is not ours to add). Then scenery lit by another light adds ours (SceneryRenderer), and a
// character with no copy of the zone's light gets one of ours: kSunBodyAdd in its draw's copies (build_ffvs appends it).
bool sun_all_on_=false;
static constexpr uint32_t kSunBodyAdd=0x80000000u;
// A draw that takes the sun's variant with no copy of the sun in it: under a zone light too dim to compare lights with
// (below kSunZoneFloor) a character or one of the game's daylight layers has no copy, and would otherwise fall back to
// the game's own pipeline, which does not read the light meters. No light slot reaches bit 30 (a draw has at most 8).
static constexpr uint32_t kSunNoCopy=0x40000000u;
bool sun_zone_dim() const { return sun_body_brightness(sun_light_diffuse_)<kSunZoneFloor; }
bool sun_layer_=false;
uint64_t layers_hidden_=0;   // (outside shadow maps: draws of the layers' kind not drawn since the last line)
bool eye_layer_=false;   // ... in VR: its copy into both eyes takes the share (the draw into the game's own picture none)
bool sun_game_light_off_=false, ff_layer_off_bound_=false;
float sun_layer_darkness_=0.f;
uint64_t sun_layer_draws_=0;
// Since the last 600-frame line: draws of the layers' kind in which no light was the zone light's copy, and among them
// the directional light nearest the zone light's direction (degrees off it, and its brightness as a share of it).
uint64_t sun_layer_misses_=0;
float sun_layer_miss_off_=360.f,sun_layer_miss_share_=0.f;
// ... and our bodies' draws (sun_body_material_copies): the copies' brightness as a share of the zone light's; draws with
// no copy, those of them with a light in its direction (left out by brightness: their shares), the nearest light of the
// rest, and the most lights such a draw had; and draws under a zone light too dim to compare with (none looked for).
float body_copy_least_=FLT_MAX,body_copy_most_=0.f;
uint64_t body_copy_misses_=0,body_miss_near_=0,body_zone_dim_=0;
float body_miss_least_=FLT_MAX,body_miss_most_=0.f,body_miss_off_=360.f,body_miss_share_=0.f;
unsigned body_miss_lights_=0;
void count_sun_draw() {
    if (!sun_draw_kind_) return;
    if (sun_layer_) { if (sun_draw_kind_==SunDrawShare) ++sun_layer_draws_; return; }
    ++sun_body_draws_[sun_draw_kind_];
    if (sun_draw_kind_==SunDrawShare && !independent_view_target_) ++sun_body_stock_draws_;
}
SunBodyLight sun_body_zone() const {
    SunBodyLight z;
    z.directional=true;
    for (unsigned i=0;i<3;++i) { z.diffuse[i]=sun_light_diffuse_[i]; z.direction[i]=sun_light_[i]; }
    return z;
}
// Our body: its sun copies from its material's lights through the game's tint (`tint`, as draw_actor applies it), as the
// zone light comes (its boost of dim lights at dusk and night, zone_environment.hpp) and as the game's own draws set
// theirs, but before each pass's gain, so every pass of the body gets the same answer; lamps marked by `lamp_lights`
// (lamp keys exist only where the lamp registry watches bodies: the eyes, M3/M4 and the inspection build's
// native.scene_light_keys; in flat play there are none). 0 while characters take no share this frame.
template<class Tint> uint32_t sun_body_material_copies(const scene::Material &m,uint32_t lamp_lights,Tint &&tint) {
    if (!look_used_.sun || sun_light_frame_!=r_.frame || sun_fixed_kept_) return 0;
    SunBodyLight set[8];
    const unsigned n=(std::min)(m.light_count,8u);
    for (unsigned i=0;i<n;++i) {
        scene::Light l=m.lights[i];
        if (l.diffuse[0] || l.diffuse[1] || l.diffuse[2]) tint(l);
        set[i].directional=l.type==D3DLIGHT_DIRECTIONAL;
        for (unsigned c=0;c<3;++c) { set[i].diffuse[c]=l.diffuse[c]; set[i].direction[c]=l.direction[c]; }
        set[i].lamp_key=(lamp_lights>>i)&1;
    }
    const SunBodyLight zone=sun_body_zone();
    const uint32_t copies=sun_body_copies(set,n,zone,sun_all_on_ ? SunCopyTest::Loose : SunCopyTest::Body);
    if (!sun_zone_dim()) {   // (for the log: how near the copies' brightness is to the limits, and what a body without one had)
        const double zb=(std::max)(sun_body_brightness(zone.diffuse),1e-6);
        for (unsigned i=0;i<n;++i) if (copies>>i&1) {
            const float share=float(sun_body_brightness(set[i].diffuse)/zb);
            body_copy_least_=(std::min)(body_copy_least_,share); body_copy_most_=(std::max)(body_copy_most_,share);
        }
        double off,share;
        if (!copies) {
            ++body_copy_misses_; body_miss_lights_=(std::max)(body_miss_lights_,n);
            if (sun_body_nearest(set,n,zone,off,share)) {
                if (off<=kSunAngleDegrees) {   // in its direction: left out by brightness alone
                    ++body_miss_near_;
                    body_miss_least_=(std::min)(body_miss_least_,float(share)); body_miss_most_=(std::max)(body_miss_most_,float(share));
                } else if (off<body_miss_off_) { body_miss_off_=float(off); body_miss_share_=float(share); }
            }
        }
    } else ++body_zone_dim_;
    return copies;
}
// A draw of the game's own: the lights it set (after its gain and tint), by slot as build_ffvs reads them (no lamp keys).
uint32_t sun_body_device_copies() const {
    SunBodyLight set[32];
    const unsigned n=unsigned((std::min)(lights_.size(),size_t(32)));
    for (unsigned i=0;i<n;++i) {
        if (!lights_[i].defined || !lights_[i].enabled) continue;
        const D3DLIGHT8 &l=lights_[i].light;
        set[i].directional=l.Type==D3DLIGHT_DIRECTIONAL;
        set[i].diffuse[0]=l.Diffuse.r; set[i].diffuse[1]=l.Diffuse.g; set[i].diffuse[2]=l.Diffuse.b;
        set[i].direction[0]=l.Direction.x; set[i].direction[1]=l.Direction.y; set[i].direction[2]=l.Direction.z;
    }
    return sun_body_copies(set,n,sun_body_zone(),sun_all_on_ ? SunCopyTest::Loose : SunCopyTest::Body);
}
// In prepare, before its targets are bound: this draw's sun copies when it is a lit fixed-function character draw into
// the world picture (view 0) while the sun's two pictures are open this frame, at their size; else 0 (sun_draw_kind_
// says which).
uint32_t sun_body_draw(const VertexDecl &decl,bool translated) {
    sun_draw_kind_=SunDrawNone;
    // (In VR, only our bodies' draws into an eye, which take that eye's pictures: look_eyes.inl.)
    const bool eye=independent_view_target_ && (independent_view_target_->view_id==1 || independent_view_target_->view_id==2);
    // (Our bodies in the eyes are drawn outside the game's own draw of the body: their eye view is their scope.)
    // A zone whose fixed light is kept as the game draws it (sun_fixed_kept_): no share of a sun, but the lamp surface still,
    // so our lamps light characters there as everywhere else (the zone's own light on them stays the game's).
    sun_lamps_only_=sun_fixed_kept_;
    if (!look_used_.sun || (!body_scope_actor_ && !(eye && sun_body_view_)) || translated || ps_ || decl.rhw || !rs_[D3DRS_LIGHTING] || (stereo_.mode && !eye) ||
        (sun_fixed_kept_ && !lamps_marked_))
        return 0;
    if (drawing_flare_ || drawing_flare_tint_ || drawing_halo_) return 0;
    bool normals=false;
    for (const auto &e:decl.elems) normals|=e.reg==3;
    if (!normals || !scenery_ || scenery_->rendered_frame!=r_.frame) return 0;
    UINT w=0,h=0;
    const LookSunTargets &into=independent_view_target_ ? sun_targets_for(*independent_view_target_) : sun_targets_;
    if (const SceneryTarget *view=independent_view_target_) {   // our body: the main view's target or its fading copy, or an eye's
        if (!sun_body_view_ || sun_body_off_ || view==&names_target_ || (view->view_id && !eye)) return 0;
        w=view->width; h=view->height;
    } else {   // the game's own draw of a body, into the world picture and its depth
        if (!rt_ || rt_!=scenery_->reference.Get() || !ds_ || !world_depth_ || ds_->img!=world_depth_) return 0;
        if (scenery_->original_actor_in_picture) return 0;   // a body our copy covers: its draws stay out of the picture
#ifdef XI12_SCENE_DEBUG
        if (scenery_->pair_frame==r_.frame) return 0;   // a pair frame draws it again into the comparison, one target bound
#endif
        w=rt_->img->real_width(); h=rt_->img->real_height();
    }
    if (sun_light_frame_==r_.frame && !into.drawable(r_.frame)) { sun_draw_kind_=SunDrawLate; return 0; }   // after the cut
    if (sun_light_frame_!=r_.frame || w!=into.width() || h!=into.height()) { sun_draw_kind_=SunDrawMissed; return 0; }
    if (sun_lamps_only_) {
        if (frame_lamps_frame_!=r_.frame || !into.lamps(r_.frame)) return 0;
        sun_draw_kind_=SunDrawShare;
        return kSunNoCopy;
    }
    uint32_t copies=sun_body_mask_>=0 ? uint32_t(sun_body_mask_) : sun_body_device_copies();
    if (!copies && sun_all_on_) copies=kSunBodyAdd;   // lit by another light (a covered area's): our sun or moon on top
    else if (!copies && sun_own_state_==SunOwnOn && sun_zone_dim()) copies=kSunNoCopy;   // (the meters all the same)
    sun_draw_kind_=copies ? SunDrawShare : SunDrawNone;
    return copies;
}
// In prepare, when the draw is no character's: its sun copies when it is one of the game's sun-lit scenery layers while our
// own light is in use and the sun's pictures are open this frame; else 0. A layer: a lit fixed-function draw of the
// game's own into the world picture and its depth, outside any body, laid over the picture by its alpha, depth tested and
// writing none. Its lights are compared with the zone's in the view's space, each through this draw's own view (the
// layers come with the view at identity and their lights already turned by the world's). `kind`: the draw is a painted
// daylight layer, whatever its lights (outside shadow maps it is not drawn).
uint32_t sun_layer_draw(const VertexDecl &decl,bool translated,bool &kind) {
    sun_layer_=false; eye_layer_=false; kind=false;
    // VR (look_eyes.inl): the game's layer draw into its own picture is copied into both eyes, and that copy writes the
    // share into both eyes' sun pictures (the draw into its own picture keeps the same light, with no share beside it).
    const bool eyes=stereo_.mode==1 && look_in_eyes() && eyes_sun_frame_==r_.frame;
    if (sun_own_state_!=SunOwnOn || sun_light_frame_!=r_.frame || sun_fixed_kept_ || body_scope_actor_ || independent_view_target_ || translated || ps_ ||
        decl.rhw || !rs_[D3DRS_LIGHTING] || (stereo_.mode && !eyes))
        return 0;
    if (!rs_[D3DRS_ALPHABLENDENABLE] || rs_[D3DRS_SRCBLEND]!=D3DBLEND_SRCALPHA || rs_[D3DRS_DESTBLEND]!=D3DBLEND_INVSRCALPHA ||
        rs_[D3DRS_BLENDOP]!=D3DBLENDOP_ADD || !rs_[D3DRS_ZENABLE] || rs_[D3DRS_ZWRITEENABLE])
        return 0;
    if (drawing_flare_ || drawing_flare_tint_ || drawing_halo_) return 0;
    bool normals=false;
    for (const auto &e:decl.elems) normals|=e.reg==3;
    if (!normals || !scenery_ || scenery_->rendered_frame!=r_.frame) return 0;
    if (!rt_ || rt_!=scenery_->reference.Get() || !ds_ || (!eyes && (!world_depth_ || ds_->img!=world_depth_))) return 0;
#ifdef XI12_SCENE_DEBUG
    if (scenery_->pair_frame==r_.frame) return 0;   // a pair frame draws into the comparison, one target bound
#endif
    if (eyes ? !eye_sun_.drawable(r_.frame) || eye_sun_.width()!=stereo_.width || eye_sun_.height()!=stereo_.height :
               !sun_targets_.drawable(r_.frame) || rt_->img->real_width()!=sun_targets_.width() || rt_->img->real_height()!=sun_targets_.height())
        return 0;
    // Painted entrance light only: its see-through comes from the model's painted corners times a fixed factor, never the
    // texture (the zone files' "ignore texture alpha" makers). Water, sand, smoke and the like take it from the texture.
    kind=tss_[0][D3DTSS_ALPHAOP]==D3DTOP_MODULATE4X && tss_[0][D3DTSS_ALPHAARG1]==D3DTA_DIFFUSE &&
        tss_[0][D3DTSS_ALPHAARG2]==D3DTA_TFACTOR;
    if (!look_used_.sun_own) return 0;   // (the kind found first: outside shadow maps they are not drawn at all, device.cpp)
    SunBodyLight set[32];
    const unsigned n=unsigned((std::min)(lights_.size(),size_t(32)));
    const D3DMATRIX &v=xf_[0];
    for (unsigned i=0;i<n;++i) {
        if (!lights_[i].defined || !lights_[i].enabled) continue;
        const D3DLIGHT8 &l=lights_[i].light;
        set[i].directional=l.Type==D3DLIGHT_DIRECTIONAL;
        set[i].diffuse[0]=l.Diffuse.r; set[i].diffuse[1]=l.Diffuse.g; set[i].diffuse[2]=l.Diffuse.b;
        set[i].direction[0]=l.Direction.x*v._11+l.Direction.y*v._21+l.Direction.z*v._31;
        set[i].direction[1]=l.Direction.x*v._12+l.Direction.y*v._22+l.Direction.z*v._32;
        set[i].direction[2]=l.Direction.x*v._13+l.Direction.y*v._23+l.Direction.z*v._33;
    }
    SunBodyLight zone=sun_body_zone();
    for (unsigned i=0;i<3;++i) zone.direction[i]=sun_light_view_[i];
    uint32_t copies=sun_body_copies(set,n,zone);
    if (!copies && !sun_zone_dim()) {   // (for the log: a draw of this kind with no copy, and how near its nearest directional light came)
        ++sun_layer_misses_;
        double off,share;
        if (sun_body_nearest(set,n,zone,off,share) && off<sun_layer_miss_off_) { sun_layer_miss_off_=float(off); sun_layer_miss_share_=float(share); }
    }
    // Under a zone light too dim to compare with, every draw of this kind is taken for a layer: it keeps the variant, so
    // the covered floor does not jump to the game's flat light and back as the moon fades and the sun arrives.
    if (!copies && sun_zone_dim()) copies=kSunNoCopy;
    if (copies) { sun_layer_=true; eye_layer_=eyes; sun_draw_kind_=SunDrawShare; }
    return copies;
}

// characters cast. At the cut, before the hand-off,
// while the sun is traced this frame and the switch is on, the bodies our main view drew this frame go to the helper
// from the very buffers they were drawn from (sun_body_pool.hpp), the nearest to the eye first; the helper builds
// their structure in that hand-off's job and the sun pass traces it where the scenery let the light through.
DirectX::XMFLOAT3 sun_eye_{};   // this frame's eye, as our scenery's casters were chosen from it (look_sun_frame)
SunBodyPool sun_body_pool_;
uint64_t sun_bodies_link_=0,sun_bodies_seen_=0,sun_bodies_rays_=0;   // the helper's builds and bodies' rays at the last log line
double sun_bodies_ms_=0;
void look_bodies_frame(look::Slot &slot) {
    if (scenery_) sun_body_pool_.frame(r_,r_.look_link,scenery_->actor_color,scenery_->registry,sun_eye_,slot);
}

// The world picture as a copy source the helper takes: one plain 8-bit BGRA level.
static bool helper_source(const D3D12_RESOURCE_DESC &d) {
    return (d.Format==DXGI_FORMAT_B8G8R8A8_UNORM || d.Format==DXGI_FORMAT_B8G8R8X8_UNORM || d.Format==DXGI_FORMAT_R16G16B16A16_FLOAT) && d.MipLevels==1 &&
        d.DepthOrArraySize==1 && d.SampleDesc.Count==1;
}
// The light's parts a look wants (look::EarlySun, EarlyBounce, EarlyTraced: path tracing turns bounce light on itself).
static uint32_t helper_light_parts(const LookOptions &want) {
    if (!want.look || !want.sun) return 0;
    return look::EarlySun | (want.sun_bounce ? uint32_t(look::EarlyBounce) : 0u) | (want.traced ? uint32_t(look::EarlyTraced) : 0u);
}
// This link's pictures' sun (Generation::sun) and the light's bits of Generation::before (bounce light's pictures, its check
// views), from what its looks have wanted. Bounce light's two pictures are made here when it is first wanted, unless the
// helper has opened the sun without rays (before it has, they are made too, so the sun and bounce light open together),
// and let go if the helper could not open it.
uint32_t helper_light_key(const LookOptions &want,uint32_t &sun) {
    LookLink &link=r_.look_link;
    if (helper_light_link_!=link.serial()) { helper_light_link_=link.serial(); helper_light_used_=0; helper_views_used_=false; }
    helper_light_used_|=helper_light_parts(want);
    helper_views_used_=helper_views_used_ || want.view==ViewBounceMeters || want.view==ViewBounceRays || want.view==ViewTruth;
    long state=look::PartOff; unsigned result=0;
    link.bounce_status(state,result);
    if (state==look::PartFailed && link.bounce_light()) link.drop_bounce();
    else if (const unsigned f=link.sun_features(); (helper_light_used_&look::EarlyBounce) && (!f || (f&look::SunRays))) link.make_bounce();
    sun=helper_light_used_&look::EarlySun ? 1u : 0u;
    return link.bounce_light() ? look::GenerationBounce | (helper_views_used_ ? look::GenerationViews : 0u) : 0u;
}
void helper_drop() {
    // Every picture of a set is let go once the graphics card is past this frame. (The right eye's picture before effects and
    // effects mask, and either set's paint, were freed at once, with this frame still drawing them: the graphics card hung
    // when the headset's DLSS mode was changed under path tracing.)
    const auto later=[&](Microsoft::WRL::ComPtr<ID3D12Resource> &t) { if (t) r_.release_later(t.Detach()); };
    const auto drop_set=[&](LookLink::Textures &s) {
        later(s.colour); later(s.motion); later(s.depth); later(s.result); later(s.sun_term); later(s.sun_depth); later(s.sun_surface);
        later(s.sun_lamps); later(s.effects); later(s.before); later(s.paint); later(s.sky); later(s.between);
        for (auto &t : s.between_more) later(t);
    };
    drop_set(helper_tex_); effects_views_generation_=0;
    if (helper_between_srv_!=UINT_MAX) r_.srv_cpu.release(helper_between_srv_);
    helper_between_srv_=UINT_MAX; helper_between_state_=D3D12_RESOURCE_STATE_COMMON;
    for (unsigned i=0;i<look::max_between-1;++i) {
        if (helper_between_more_srv_[i]!=UINT_MAX) r_.srv_cpu.release(helper_between_more_srv_[i]);
        helper_between_more_srv_[i]=UINT_MAX; helper_between_more_state_[i]=D3D12_RESOURCE_STATE_COMMON;
    }
    if (auto &t=helper_tex_.right) { drop_set(*t); t.reset(); }   // VR: the right eye's set
    if (helper_result_srv_right_!=UINT_MAX) r_.srv_cpu.release(helper_result_srv_right_);
    helper_result_srv_right_=UINT_MAX;
    for (UINT &srv:eye_colour_srv_) { if (srv!=UINT_MAX) r_.srv_cpu.release(srv); srv=UINT_MAX; }
    if (helper_result_srv_!=UINT_MAX) r_.srv_cpu.release(helper_result_srv_);
    helper_result_srv_=UINT_MAX; helper_tex_.generation=0; helper_result_state_=D3D12_RESOURCE_STATE_COMMON;
    helper_size_[0]=helper_size_[1]=helper_result_[0]=helper_result_[1]=0; helper_format_=DXGI_FORMAT_UNKNOWN; helper_sr_mode_=0; helper_hdr_=false;
}

// At Present, once the next frame's look and world size are settled: a new try, the lazy start, the link's checks, and
// the shared textures following the world picture's size and format (a new generation).
void helper_frame_end(const LookOptions &want) {
    LookLink &link=r_.look_link;
    if (look_.helper_serial!=helper_serial_) { helper_serial_=look_.helper_serial; helper_rearm_=true; helper_auto_tries_=0; }
    // Stopped (it owed an answer for a second, or it ended): a new try by itself a minute later, three times at most
    // since the last one asked for, so one stall of the PC does not cost the lighting for the rest of the session.
    // A helper of another XIris version refuses every start: no new try of either kind until the game restarts.
    // (Three in a row: a helper back at work for five minutes has earned its three again, or a fourth stall hours later
    // would be the end of the lighting.)
    if (link.state()!=LookLink::Ready) helper_ready_since_=0;
    else if (!helper_ready_since_) helper_ready_since_=GetTickCount64();
    else if (helper_auto_tries_ && GetTickCount64()-helper_ready_since_>=300000) helper_auto_tries_=0;
    if (link.state()!=LookLink::Dead) helper_dead_since_=0;
    else if (!helper_dead_since_) helper_dead_since_=GetTickCount64();
    else if (!helper_rearm_ && helper_auto_tries_<3 && !link.other_version() && GetTickCount64()-helper_dead_since_>=60000) {
        helper_rearm_=true; helper_dead_since_=0;
        log("native: look helper: stopped for a minute; new try %u of 3 by itself",++helper_auto_tries_);
    }
    if (helper_rearm_ && !link.other_version()) {
        if (link.state()!=LookLink::Dead) {
            helper_rearm_=false;
            long state=look::PartOff; unsigned result=0;
            link.sr_status(state,result);
            if ((state==look::PartFailed || state==look::PartStalled) && !helper_sr_retry_) { helper_sr_retry_=true; log("native: look helper: the upscaler asked for again"); }
        } else if (link.rearm()) {   // a new helper: DLSS is made again only once it is asked for
            helper_rearm_=false; helper_drop(); helper_gate_="starting";
            helper_sr_armed_=helper_sr_published_=helper_sr_retry_=false; helper_sr_logged_=look::PartOff;
            helper_sun_logged_=helper_traced_logged_=look::PartOff;
            log("native: look helper: a new try");
        }
    }
    // A character's look arrives only at login. Where the last game here used the helper (helper_start_note.hpp) it is
    // started now, with the game, and NVIDIA's own part with it: both are then over before the character is in the
    // world, and the light comes on with the first frames there instead of seconds later.
    if (!helper_note_read_) { helper_note_read_=true; helper_note_=helper_note_next_=read_helper_start_note(helper_note_file()); }
    if (want.helper) helper_wanted_once_=true;
    static const bool with_game=cfg_int("native.helper_with_game",1)!=0;
    // With another game running from this folder (multiboxing) the note is not this game's character's: nothing ahead,
    // and the note left to the first game (alone_on_note).
    static const bool alone=alone_on_note(helper_note_file());
    const bool noted=with_game && helper_note_.helper && !want.helper && !helper_wanted_once_ && !helper_ahead_tried_;
    if (noted && !alone) {
        helper_ahead_tried_=true;
        log("native: look helper: not started with the game: another game runs from this folder (it starts when this character's look asks)");
    }
    const bool ahead=noted && alone;
    if ((want.helper || ahead) && link.state()==LookLink::Off) {
        static const unsigned debug=cfg_int("d3d12_debug")?1u:0u;
        link.nvidia_early(ahead && helper_note_.nvidia);
        link.light_early(ahead ? helper_note_.light : helper_light_parts(want));   // (the rest of the light at its first use)
        if (ahead) {
            helper_ahead_=helper_ahead_tried_=true;
            log("native: look helper: started with the game, ahead of the look (the last game here used it%s: xiris\\settings\\helper-start.txt)",
                helper_note_.nvidia ? ", and NVIDIA's part" : "");
        }
        link.start(r_.dev,r_.own_fence(),helper_dir()+L"\\xiris-helper.exe",debug,nvidia_dir());
    }
    if (link.state()!=LookLink::Off) link.poll();
    // Started ahead, and the character now logged in does not want it (two seconds with their settings in): it goes,
    // without a wait (nothing was ever handed to it), so nobody holds its video memory for nothing. A look that wants it
    // later starts it as before.
    const ULONGLONG tick=GetTickCount64();
    if (helper_ahead_ && !helper_wanted_once_) {
        if (!panel::character_applied()) helper_ahead_unwanted_since_=0;
        else if (!helper_ahead_unwanted_since_) helper_ahead_unwanted_since_=tick;
        else if (tick-helper_ahead_unwanted_since_>=2000) {
            helper_ahead_=false;
            log("native: look helper: started ahead, but this character's look does not use it: stopped");
            link.stop(0);
            helper_sr_logged_=helper_sun_logged_=helper_between_logged_=helper_traced_logged_=look::PartOff;
        }
    }
    // The note for the next game: what a look that is known to be the player's wants (one that wants the helper, or a
    // logged-in character's; before login and after a logout the start look says nothing), once it has stood a second.
    // Only a game alone in this folder writes it: the next start reads the first game's character.
    if (alone && (want.helper || panel::character_applied())) {
        uint32_t light=helper_light_parts(want);
        if (const unsigned f=link.sun_features(); f && !(f&look::SunRays)) light&=look::EarlySun;   // (a card without rays: the maps alone)
        const HelperStartNote now{want.helper,want.helper && helper_nvidia_wanted(want),light};
        if (!helper_note_since_ || !(now==helper_note_next_)) { helper_note_next_=now; helper_note_since_=tick; }
        else if (tick-helper_note_since_>=1000 && !(now==helper_note_)) {
            if (!write_helper_start_note(helper_note_file(),now)) log("native: look helper: xiris\\settings\\helper-start.txt could not be written; the next game starts the helper when a look asks");
            helper_note_=now;   // (written or not: not tried again until the answer changes)
        }
    }
    if (link.state()!=LookLink::Off) {   // one log line when the helper's DLSS or sun state changes
        long state; unsigned result;
        link.sr_status(state,result);
        if (state!=helper_sr_logged_) {
            helper_sr_logged_=state;
            log("native: look helper: %s %s (0x%08X)",upscaler_name(helper_upscaler_),state==look::PartReady ? "in use" : state==look::PartFailed ? "failed; the plain picture instead" :
                state==look::PartStalled ? "made, but its last evaluate was refused; the plain picture until one works" : "off",result);
        }
        unsigned casters,assets;
        link.sun_status(state,result,casters,assets);
        if (state!=helper_sun_logged_) {
            helper_sun_logged_=state;
            log("native: look helper: the sun %s (0x%08X)",state==look::PartReady ? (!(link.sun_features() & look::SunRays) ? "has shadow maps alone there (no ray tracing)" : "can be ray-traced there") : state==look::PartFailed ? "is unavailable there" : "is off",result);
        }
        link.between_status(state,result);
        if (state!=helper_between_logged_) {
            helper_between_logged_=state;
            log("native: look helper: %s frame generation %s (0x%08X)",upscaler_name(helper_framegen_by_),state==look::PartReady ? "in use" :
                state==look::PartFailed ? "failed; the real frames instead" : state==look::PartStalled ? "made, but its last evaluate was refused" :
                "off",result);
        }
        link.traced_status(state,result);
        if (state!=helper_traced_logged_) {
            helper_traced_logged_=state;
            log("native: look helper: path tracing %s (0x%08X)",state==look::PartReady ? "in use" : state==look::PartFailed ?
                "could not start (xiris-helper.log says why)" : "off",result);
        }
    }
    helper_sr_armed_=helper_sr_armed_ || want.dlss;
    if (!want.helper) { helper_gate_="off"; return; }
    // VR: the eyes' (look_eyes.inl). What follows is flat's twin of eyes_publish: a change to DLSS's mode, the keys or the
    // test for new pictures goes into both.
    if (want.look && (stereo_.mode || stereo_.producer.configured())) { eyes_publish(want); return; }
    if ((link.state()!=LookLink::Starting && link.state()!=LookLink::Ready) || !world_picture_ || !world_picture_->res) return;
    const D3D12_RESOURCE_DESC d=world_picture_->res->GetDesc();
    if (!helper_source(d)) return;   // the cut says why
    const UINT w=UINT(d.Width), h=d.Height;
    // The result: the window's size when DLSS upscales, else the world picture's. DLSS's mode for these
    // pictures: the one chosen, or DLAA while it is off once asked for (so switching it back on is instant).
    const bool up=look_dlss_upscales(want.dlss);
    if (up) {   // the world picture takes the mode's size at this Present or the next: the pictures follow once it has
        uint32_t mw=0,mh=0;
        look_dlss_render_size(want.dlss,backbuffer_->width(),backbuffer_->height(),mw,mh);
        if (w!=mw || h!=mh) return;
    }
    const UINT rw=up ? backbuffer_->width() : w, rh=up ? backbuffer_->height() : h;
    const uint32_t mode=want.dlss ? want.dlss : helper_sr_armed_ && look_.dlss_last==DlssDlaa ? uint32_t(DlssDlaa) : 0u;
    // Path tracing: Ray Reconstruction is made with the pictures (Generation::before's bits), so switching it, or its
    // model, takes new ones, as a DLSS mode does.
    const uint32_t traced_key=want.traced && mode ? 2u | (want.traced_preset&3u)<<4 |
        (want.traced_regen && want.upscaler==UpscalerFsr ? look::GenerationRegen : 0u) : 0u;   // (AMD's Ray Regeneration: with FSR)
    // Frame generation: made with the pictures too (`between` and NVIDIA's feature), so switching it takes new ones; at 3x
    // and 4x with a picture for each made frame, no more than the card allows once the helper has said (a second new set
    // then, when more were asked for).
    unsigned made=framegen_on(want) ? (std::min)(want.framegen,look::max_between) : 1u;
    if (const unsigned most=link.between_most(); most && made>most) made=most;
    if (want.framegen_by==UpscalerFsr) made=1;   // (AMD's makes one frame between two)
    // An HDR world: on an HDR screen, the light above white kept to the screen (frame generation's made frames too).
    const bool hdr_world=r_.hdr && want.view!=ViewBetween;
    uint32_t sun=0;
    const uint32_t key=traced_key | (want.view==ViewBetween || framegen_on(want) ? look::GenerationBetween |
        (made-1)<<look::GenerationBetweenShift | (want.framegen_by==UpscalerFsr ? look::GenerationBetweenFsr : 0u) : 0u) |
        (hdr_world ? look::GenerationHdr : 0u) |
        (look_rt_mirrors_in(want) ? look::GenerationMirrors : 0u) |   // (ray tracing's reflections: their grain remover's pictures)
        (dlss5_on(want) ? look::GenerationNr | (want.dlss5_size&3u)<<look::GenerationNrSizeShift |
            (want.dlss5_model<<look::GenerationNrModelShift&look::GenerationNrModel) |
            ((std::clamp(want.dlss5_passes,1u,4u)-1u)<<look::GenerationNrPassesShift) : 0u) |   // (DLSS 5 is made with the pictures too, at its size, with its model and passes)
        helper_light_key(want,sun);   // (the light's parts: the first look on this link that wants one takes new pictures)
    if (helper_tex_.generation && helper_size_[0]==w && helper_size_[1]==h && helper_result_[0]==rw && helper_result_[1]==rh &&
        helper_sr_mode_==mode && helper_format_==d.Format && !helper_sr_retry_ && helper_sr_published_==helper_sr_armed_ &&
        helper_traced_key_==key && helper_upscaler_==want.upscaler && helper_sun_==sun) return;
    helper_drop();   // the old textures go once our GPU is past every frame that used them
    look::Generation g{};
    g.colour_format=d.Format; g.render_width=w; g.render_height=h; g.result_width=rw; g.result_height=rh;
    g.result_format=hdr_world ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
    g.dlss=mode;
    g.sun=sun;
    g.before=key | (want.upscaler==UpscalerFsr ? look::GenerationFsr : 0u);
    if (!link.publish(g,helper_tex_)) return;
    helper_traced_key_=key; helper_sun_=sun; helper_upscaler_=want.upscaler; helper_framegen_by_=want.framegen_by; helper_hdr_=hdr_world;
    helper_size_[0]=w; helper_size_[1]=h; helper_result_[0]=rw; helper_result_[1]=rh; helper_format_=d.Format; helper_sr_mode_=mode;
    helper_sr_published_=helper_sr_armed_; helper_sr_retry_=false;
    D3D12_SHADER_RESOURCE_VIEW_DESC s{};
    s.Format=DXGI_FORMAT(g.result_format); s.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;
    s.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; s.Texture2D.MipLevels=1;
    helper_result_srv_=r_.srv_cpu.alloc();
    r_.dev->CreateShaderResourceView(helper_tex_.result.Get(),&s,r_.srv_cpu.at(helper_result_srv_));
    s.Format=DXGI_FORMAT(look::between_format(g));   // (NVIDIA's with an HDR world: HDR10's form)
    if (helper_tex_.between) {
        helper_between_srv_=r_.srv_cpu.alloc();
        r_.dev->CreateShaderResourceView(helper_tex_.between.Get(),&s,r_.srv_cpu.at(helper_between_srv_));
    }
    for (unsigned i=0;i<look::max_between-1;++i)
        if (helper_tex_.between_more[i]) {
            helper_between_more_srv_[i]=r_.srv_cpu.alloc();
            r_.dev->CreateShaderResourceView(helper_tex_.between_more[i].Get(),&s,r_.srv_cpu.at(helper_between_more_srv_[i]));
        }
    log("native: look helper: shared pictures %ux%u, result %ux%u%s, %s mode %u%s (generation %llu)",w,h,rw,rh,hdr_world ? " (an HDR world: floats)" : "",
        upscaler_name(want.upscaler),mode,helper_tex_.between ? ", frame generation's check" : "",static_cast<unsigned long long>(helper_tex_.generation));
}

// The hand-off's slot as flat (helper_round_trip) and the headset (eyes_cut_look) fill it alike, once the caller has set
// its view's camera, `slot.motion_valid`, `slot.sun`, `slot.sun_own` and `slot.lamp_direct` (the left eye's in VR): the
// view's pictures `w` x `h`, the shift its draws took (`jitter`), its depth's step (`depth16`: a 16-bit depth), a motion
// that starts fresh (`fresh`) and its sun pictures (`targets`, for the sun's state line); then the frame's light, the same
// for every view, and the bodies that cast. The caller adds its own (flat: frame generation and DLSS 5; VR: the right
// eye) and hands it off.
void helper_slot_fill(look::Slot &slot,UINT w,UINT h,const float (&jitter)[2],bool depth16,bool fresh,const LookSunTargets &targets) {
    // the sun check view. The helper draws the sun pass's classes where the pass runs, and keeps DLSS off
    // them (and starts it afresh after); this slot asks for it as usual.
    // With our own sun light also the sun-only (2) and no-sun (3) views, the same way.
    slot.sun_view=look_used_.view==ViewSun ? 1u : 0u;
    if (slot.sun_own && look_used_.view==ViewSunOnly) slot.sun_view=2;
    if (slot.sun_own && look_used_.view==ViewNoSun) slot.sun_view=3;
    slot.mode=look_used_.helper==HelperMark ? look::ModeMark : look::ModeCopy;
    slot.generation=helper_tex_.generation;
    slot.render_width=w; slot.render_height=h;
    // DLSS this frame, with the shift every world draw got (x right, y down, render pixels); the sun pass takes it too.
    slot.sr=look_used_.dlss!=0;
    slot.jitter[0]=slot.sun_jitter[0]=jitter[0]; slot.jitter[1]=slot.sun_jitter[1]=jitter[1];
    // DLSS's reset: the motion starts fresh, or the helper's last picture is not last frame's (a gap in hand-offs).
    slot.reset=fresh || !slot.motion_valid || helper_last_frame_+1!=r_.frame;
    slot.depth_step=depth16 ? 1.f/65535 : 1.f/16777216;
    memcpy(slot.sun_light,sun_ray_,sizeof slot.sun_light);   // (the game's direction unless look_shape_sun shapes it)
    slot.scene_frame=sun_scene_frame_;
    slot.sun_strength=look_used_.sun_strength;
    // The turned faces' rule, with the sun: faces turned from it that still carry the game's sun share take other objects'
    // shadows (a ray toward the light from just off the face passes over blockers nearer than the gate, 2 units: the
    // face's own rock around its edge). The helper skips it where our own light draws.
    slot.sun_turned=look_used_.sun ? 2.f : 0.f;
    slot.sun_soft=slot.sun_own && look_used_.sun_soft ? look_used_.sun_size : 0.f;   // soft shadow edges, with our own light
    slot.small_soft=slot.sun_soft>0.f ? look_used_.small_soft : 0.f;   // (A's fork: small shadows' softness)
    // Contact shading (ambient occlusion), with our own light; one line at each change (cost runs split by it).
    slot.ao_strength=slot.sun_own && look_used_.ao ? look_used_.ao_strength : 0.f;
    slot.ao_radius=look_used_.ao_radius; slot.ao_view=look_used_.ao_view ? 1u : 0u;   // (bit 1, characters left out, never set: the check view shows them as AO on shades them)
    // Lens-edge lighting, in the headset's eyes only: the tangent of the angle it starts at.
    slot.edge=(stereo_.mode || stereo_.producer.configured()) && look_used_.vr_edge>0 ? std::tan(look_used_.vr_edge*3.14159265f/180) : 0.f;
    slot.fog_colour=scenery_ ? scenery_->color.fog_colour() : 0u;   // (the true picture's fog)
    if (scenery_) scenery_->color.fog_table(slot.traced_fog);       // (... and each area's own)
    // Path tracing (flat, and in the headset each eye), and what the true picture shares with it: the picture before
    // effects, the painted colours' check and the least light (minimum brightness).
    // (A zone's fixed light is never kept as the game draws it under path tracing: sun_fixed_kept_ needs the game's light
    // not made ours, which path tracing forces on.) Not under the check view of where no sky is seen, which tints today's
    // picture.
    slot.traced=look_used_.traced && look_used_.view!=ViewClosed && helper_tex_.before!=nullptr ? 1u : 0u;
    slot.paint_out=slot.sun_own ? 1.f-look_used_.paint_shade : 0.f;   // (the rays read the painted colours as the picture draws them)
    slot.traced_flags=(helper_tex_.before!=nullptr && effects_before_frame_==r_.frame ? uint32_t(look::TracedBefore) : 0u) |
                      (look_used_.traced_surfaces ? uint32_t(look::TracedSurfaces) : 0u) |
                      (look_used_.traced_screen ? uint32_t(look::TracedScreen) : 0u) |
                      (look_used_.water && slot.sun_own ? uint32_t(look::TracedWaterDepth) : 0u) |   // (our scenery writes it: scenery_renderer.cpp)
                      (sky_cube_frame_==r_.frame ? uint32_t(look::TracedSkyRound) : 0u) |   // (the sky drawn round the eye: sky_cube_draws)
                      (bounce_ff_frame_==r_.frame && bounce_ff_.closed[0]>0 && bounce_ff_.closed[0]<=0.5f ?   // (closed-in places, where drawn so)
                           uint32_t(bounce_ff_.closed[0]*100000.f+.5f)<<look::TracedClosedShift : 0u);
    for (int i=0;i<3;++i) slot.traced_least[i]=bounce_least_[i];
    slot.traced_set[look::TracedBounce]=look_used_.bounce_strength; slot.traced_set[look::TracedBounces]=float(look_used_.traced_bounces);
    slot.traced_set[look::TracedView]=float(look_used_.traced_view); slot.traced_set[look::TracedCharacters]=look_used_.traced_characters;
    slot.traced_set[look::TracedLamps]=float(look_used_.traced_lamps);   // (Ray Reconstruction's model goes with the key: traced_key)
    // (ray tracing's surface shine only where its mirrors can run: the helper runs them when this is above 0)
    slot.traced_set[look::TracedShine]=look_used_.traced || look_used_.view==ViewTruth || look_rt_mirrors() ? look_used_.traced_shine : 0.f;
    slot.traced_set[look::TracedRough]=look_used_.traced_rough;
    if ((slot.ao_strength>0)!=ao_said_) {
        ao_said_=!ao_said_;
        log("native: contact shading: %s from frame %llu",ao_said_ ? "on" : "off",static_cast<unsigned long long>(r_.frame));
    }
    // Light shafts: the sun's or moon's light in the air, in its colour as we shade with it (a cave's fixed light casts
    // none; during a weather blend toward one, they fade with it).
    const float open=1.f-cave_share_;
    slot.shaft_strength=slot.sun && sun_celestial_ && look_used_.shafts ? look_used_.shaft_strength*open : 0.f;
    for (unsigned i=0;i<3;++i) slot.shaft_colour[i]=sun_light_diffuse_[i]*sun_fade_*night_moon_;
    // The air: ground mist in the shafts' walk (so it needs the same light: a zone lit by the sun or moon), and how thick
    // the air is: by the dial, the game's own fog range against kAirFogEnd (a clear day's), between a third and four times.
    slot.mist=slot.sun && sun_celestial_ ? look_used_.mist*open : 0.f;
    slot.air_thick=1.f;
    if (float end=0.f; look_used_.air_fog>0.f && scenery_ && scenery_->color.fog_range(end) && end>1.f) {
        constexpr float kAirFogEnd=300.f;   // (East Ronfaure and Lower Jeuno on a clear morning: 301)
        const float by_fog=kAirFogEnd/end;
        slot.air_thick=1.f+look_used_.air_fog*((by_fog<1.f/3 ? 1.f/3 : by_fog>4.f ? 4.f : by_fog)-1.f);
    }
    // Screen streaks: painted on the picture, not in the world; in the headset each eye gathers its own toward the sun's
    // place in that eye (at the sky's distance the two agree).
    slot.streaks=slot.sun && sun_celestial_ ? look_used_.streaks*open : 0.f;
    // The game's own sky by height: the rings of the dome it drew this frame (device.cpp's sky_dome_strip), from the
    // horizon up; none without a dome this frame (indoors).
    slot.sky_rings=0;
    slot.sun_maps=look_used_.sun_maps;   // shadow maps in place of rays (a card without ray tracing has them alone)
    if (sky_rings_frame_==r_.frame && sky_ring_count_>=2) {
        SkyRing rings[16];
        std::copy(sky_rings_,sky_rings_+sky_ring_count_,rings);
        std::sort(rings,rings+sky_ring_count_,[](const SkyRing &a,const SkyRing &b) { return a.height<b.height; });
        for (unsigned i=0;i<sky_ring_count_;++i) { slot.sky_height[i]=rings[i].height; slot.sky_colour[i]=rings[i].colour; }
        slot.sky_rings=sky_ring_count_;
    }
    slot.halos=look_used_.halos; slot.between=0; slot.nr=0;   // halos round lamps and torches (frame generation: the flat hand-off's own)
    slot.hdr_sun=look_used_.hdr_sun; slot.hdr_sky=look_used_.hdr_sky;   // an HDR world's dials (the helper reads them only in one)
    // Water's mirror for path tracing, and ray tracing's (look_rt_mirrors): the nearest sixteen pieces of the water's surface
    // in reach of the main view.
    slot.water=0.f; slot.water_count=0;
    if (look_rt_mirrors()!=rt_mirrors_said_) {
        rt_mirrors_said_=!rt_mirrors_said_;
        log("native: reflections under ray tracing: %s from frame %llu",rt_mirrors_said_ ? "wanted" : "not wanted",static_cast<unsigned long long>(r_.frame));
    }
    if ((look_used_.traced || look_rt_mirrors()) && look_used_.traced_water>0.f && scenery_) {
        auto water=scenery_->color.water();
        const float ex=light_centre_.x,ez=light_centre_.z;   // (the light meters' middle: where the player is)
        const auto away=[&](const SceneryRenderer::Water &w) {
            const float dx=(std::max)((std::max)(w.box[0]-ex,ex-w.box[2]),0.f),dz=(std::max)((std::max)(w.box[1]-ez,ez-w.box[3]),0.f);
            return dx*dx+dz*dz;
        };
        std::sort(water.begin(),water.end(),[&](const SceneryRenderer::Water &a,const SceneryRenderer::Water &b) { return away(a)<away(b); });
        slot.water=look_used_.traced_water;
        slot.water_count=uint32_t((std::min)(water.size(),size_t(16)));
        for (unsigned i=0;i<slot.water_count;++i) { slot.water_height[i]=water[i].height; memcpy(slot.water_box[i],water[i].box,sizeof water[i].box); }
        if (water.size()!=water_said_) {
            water_said_=unsigned(water.size());
            if (water.empty()) log("native: water: none in reach from frame %llu",r_.frame);
            else log("native: water: %u pieces of its surface in reach from frame %llu (the nearest at height %.2f, from %.1f %.1f to %.1f %.1f; the player at %.1f %.1f %.1f)",
                     water_said_,r_.frame,water[0].height,water[0].box[0],water[0].box[1],water[0].box[2],water[0].box[3],light_centre_.x,light_centre_.y,light_centre_.z);
        }
    }
    if ((slot.shaft_strength>0)!=shafts_said_) {
        shafts_said_=!shafts_said_;
        log("native: light shafts: %s from frame %llu (the light %.2f %.2f %.2f)",shafts_said_ ? "on" : "off",
            static_cast<unsigned long long>(r_.frame),slot.shaft_colour[0],slot.shaft_colour[1],slot.shaft_colour[2]);
    }
    // Lamps and torches: as our own lights in the picture (this frame's scenery wrote the lamp surface), and in the meters.
    slot.lamp_gain=0.f;
    if (bounce_ask_ && slot.sun_own) look_bounce_slot(slot);   // bounce light: the meters re-lit around this frame's eye
    look_lamps_slot(slot);
    // This frame's bodies cast too, and an effect's light passes its own (in VR our body is still drawn once into the
    // game's own picture, its pose then the one the eyes show: the bodies' pool takes it from there).
    if (slot.sun) look_bodies_frame(slot),effect_lights_own(slot);
    else sun_body_pool_.idle(r_.frame);   // none cast: what was kept for kSunBodyKeepFrames goes
    if (look_used_.sun && sun_light_frame_==r_.frame) {   // (otherwise look_sun_frame said why)
        sun_frames_+=slot.sun;
        sun_state(slot.sun ? "active" : !helper_tex_.sun_term ? "waiting for its shared pictures" : !slot.motion_valid ?
                  "no motion picture this frame" : !targets.written(r_.frame) ? "our scenery did not draw this frame" :
                  "its pictures are another size");
    }
    // Bounce light's two pictures go back to the helper (its job writes them).
    bounce_ff_frame_=UINT64_MAX;
    for (unsigned i=0;i<2;++i)
        if (bounce_pictures_[i]) r_.transition(bounce_pictures_[i].Get(),bounce_states_[i],D3D12_RESOURCE_STATE_COMMON);
}

// Right after a hand-off went (the flat view's, or both eyes'): what the next frames' scenery reads the meters by, and
// the frame's round-trip mark (without HandoffEnd the frame's round-trip column stays blank) and its n (the row's key to
// the helper's look-times.csv).
void helper_after_hand_off(const look::Slot &slot) {
    if (slot.bounce) {
        for (unsigned k=0;k<3;++k) bounce_cells_moved_+=uint32_t(abs(slot.bounce_first[0][k]-bounce_first_[0][k]));
        if (!bounce_frame_ || bounce_epoch_!=sun_epoch_ || bounce_spacing_!=slot.bounce_spacing) bounce_since_=uint32_t(slot.n);
        memcpy(bounce_first_,slot.bounce_first,sizeof bounce_first_);
        memcpy(bounce_middle_,slot.bounce_middle,sizeof bounce_middle_);
        bounce_spacing_=slot.bounce_spacing; bounce_epoch_=sun_epoch_; bounce_frame_=r_.frame;
    }
    helper_last_frame_=r_.frame;
    // (the helper's own rule: a check view stops it, and without its parts made it keeps today's light)
    long traced=look::PartOff; unsigned traced_code=0;
    r_.look_link.traced_status(traced,traced_code);
    if (slot.traced && !slot.sun_view && !slot.bounce_view && traced==look::PartReady) traced_frame_=r_.frame;
    // (HandoffEnd first after the queue's wait, before the buffer copies recorded from here)
    if (r_.frame_times) { r_.gpu_mark_first(FrameTimes::HandoffEnd); r_.frame_times->handoff(slot.n); }
}

// At the cut, after the motion picture, before W: the gate, then list A (the world picture into the shared colour; motion
// and depth are in the shared pair already, drawn in place), the hand-off, and list B begins. W is then made from the
// helper's result.
// DLSS's effects mask (look_protocol.hpp version 32, flat): at the game's first effect draw into the world picture this
// frame (effect_scope_, the game's effect dispatch), the picture as it is then is copied into the helper's colour (it is
// overwritten at the hand-off; the queue waits for the helper's last job before anything after it); at the hand-off, where
// the finished picture differs from it becomes the mask DLSS takes as its bias-current-colour mask: those pixels follow
// this frame instead of a history whose motion is the surface's behind the spell. No effect this frame: the mask is clear.
int effect_scope_=0;                                   // inside the game's effect dispatch (effect_order_dispatch)
// Path tracing and the true picture (version 34) light every pixel of ours themselves, so what the game's effects added
// is laid over their light: the picture before effects goes to the generation's own "before" texture (where it has one;
// else into the colour, as before). A frame without effects takes no copy: its colour is that picture.
uint64_t effects_before_frame_=0, effects_seen_frame_=0, effects_views_generation_=0;
UINT effects_before_srv_=UINT_MAX, effects_rtv_=UINT_MAX;
uint32_t effects_masked_=0, effects_handoffs_=0;   // hand-offs with a mask drawn, of all, since the last line
bool look_traced_wanted() const { return (look_used_.traced || look_used_.view==ViewTruth) && helper_tex_.before!=nullptr; }
// Ray tracing's own reflections, outside path tracing (the helper's mirror_pass): Reflection Strength or Water Reflections
// above 0, our own light by rays, and what a mirror needs there: the light probes (bounce light), which light what it
// sees, and the lamp surface (lamps as our own lights), which tells it each pixel's surface and fog.
static bool look_rt_mirrors_in(const LookOptions &o) {
    return !o.traced && o.sun && o.sun_own && !o.sun_maps && o.sun_bounce && o.lamps_own && (o.traced_water>0.f || o.traced_shine>0.f);
}
bool look_rt_mirrors() const { return look_rt_mirrors_in(look_used_); }
ID3D12Resource *effects_before_texture() const { return helper_tex_.before ? helper_tex_.before.Get() : helper_tex_.colour.Get(); }
// (Its twin in the headset: eyes_copy_before, look_eyes.inl. A change to when the copy is taken goes into both.)
void look_effects_before(bool effect=true) {
    if (effect) effects_seen_frame_=r_.frame;
    if (effects_before_frame_==r_.frame || !world_picture_ || !world_picture_->res) return;
    if (!(look_used_.dlss_effects && helper_tex_.effects && helper_tex_.colour) && !look_traced_wanted()) return;
    ID3D12Resource *into=effects_before_texture();
    const D3D12_RESOURCE_DESC d=world_picture_->res->GetDesc();
    if (!into || helper_size_[0]!=UINT(d.Width) || helper_size_[1]!=d.Height || helper_format_!=d.Format) return;   // (the hand-off's own test)
    replay_flush();   // (spells' haze steps held: distort_replay.inl)
    r_.ensure_open();
    r_.transition(world_picture_->res,world_picture_->state,D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_RESOURCE_STATES colour=D3D12_RESOURCE_STATE_COMMON;
    r_.transition(into,colour,D3D12_RESOURCE_STATE_COPY_DEST);
    r_.list->CopyResource(into,world_picture_->res);
    r_.transition(into,colour,D3D12_RESOURCE_STATE_COMMON);
    effects_before_frame_=r_.frame;
}
// A glowing body of ours is laid over the main picture late, after the game's first effects. Its ring is one more effect,
// but the body is a surface path tracing lights itself: left out of the picture before effects, the last step would lay
// the body's whole picture, less what was behind it, over its traced light. So where this frame's copy is already taken
// and `target` is the picture it was taken from, the body goes into the copy too (Device::draw_body_glow). False: no copy
// yet (the body will be in it), none wanted, or another view.
UINT before_rtv_=UINT_MAX; uint64_t before_rtv_generation_=0;
UINT before_rtv_eye_[2]{UINT_MAX,UINT_MAX}; uint64_t before_rtv_eye_generation_[2]{};
// The picture before effects that `target` has: flat's, or in the headset (path tracing in the eyes) that eye's own.
ID3D12Resource *look_before_resource(const SceneryTarget &target) const {
    if (target.view_id==1 || target.view_id==2) return target.view_id==1 ? helper_tex_.before.Get() : helper_tex_.right ? helper_tex_.right->before.Get() : nullptr;
    return helper_tex_.before.Get();
}
bool look_before_target(const SceneryTarget &target,D3D12_CPU_DESCRIPTOR_HANDLE &rtv) {
    const bool eye=(target.view_id==1 || target.view_id==2) && look_in_eyes();   // (an eye's copy is its own, eyes_copy_before)
    if (!look_traced_wanted() || (eye ? eye_before_frame_[target.view_id-1] : effects_before_frame_)!=r_.frame ||
        target.width!=helper_size_[0] || target.height!=helper_size_[1]) return false;
    if (eye) {
        ID3D12Resource *before=look_before_resource(target);
        const unsigned i=target.view_id-1;
        if (!before || (before_rtv_eye_[i]==UINT_MAX && (before_rtv_eye_[i]=r_.rtv_cpu.alloc())==UINT_MAX)) return false;
        if (before_rtv_eye_generation_[i]!=helper_tex_.generation) {
            r_.dev->CreateRenderTargetView(before,nullptr,r_.rtv_cpu.at(before_rtv_eye_[i]));
            before_rtv_eye_generation_[i]=helper_tex_.generation;
        }
        rtv=r_.rtv_cpu.at(before_rtv_eye_[i]);
        return true;
    }
    if (target.view_id || stereo_.mode || !world_picture_ || target.rtv.ptr!=world_picture_->rtv_handle(this,0).ptr) return false;
    if (before_rtv_==UINT_MAX && (before_rtv_=r_.rtv_cpu.alloc())==UINT_MAX) return false;
    if (before_rtv_generation_!=helper_tex_.generation) {
        r_.dev->CreateRenderTargetView(helper_tex_.before.Get(),nullptr,r_.rtv_cpu.at(before_rtv_));
        before_rtv_generation_=helper_tex_.generation;
    }
    rtv=r_.rtv_cpu.at(before_rtv_);
    return true;
}
// A glowing body's ring under path tracing is one of the frame's effects, so the picture before effects must not hold it.
// Where the game drew no effect before the body (quiet places: Escha - Zi'Tah's open ground) that picture is
// taken now, before the ring (Device::draw_body_glow). Taken after, it held the ring: path tracing lost the ring over the
// scenery, and the ring took the sun share there as without path tracing, so the ground behind it went near black.
void look_glow_before(const SceneryTarget &target) {
    if (!look_traced_wanted() || effects_before_frame_==r_.frame) return;
    if (target.view_id==1 || target.view_id==2) { eyes_copy_before(true,target.view_id-1); return; }   // (that eye's, now)
    if (target.view_id || stereo_.mode || !world_picture_ || target.rtv.ptr!=world_picture_->rtv_handle(this,0).ptr) return;
    look_effects_before();
    if (effects_before_frame_==r_.frame) r_.transition(world_picture_->res,world_picture_->state,D3D12_RESOURCE_STATE_RENDER_TARGET);   // (the ring is drawn into it next)
}
// (Its twin in the headset: eyes_effects_mask, look_eyes.inl. A change to when the mask is drawn goes into both.)
void effects_mask_pass() {
    if (!helper_tex_.effects || !look_passes_.ready()) return;
    if (effects_views_generation_!=helper_tex_.generation) {   // views onto this generation's colour and mask
        if (effects_before_srv_==UINT_MAX) effects_before_srv_=r_.srv_cpu.alloc();
        if (effects_rtv_==UINT_MAX) effects_rtv_=r_.rtv_cpu.alloc();
        if (effects_before_srv_==UINT_MAX || effects_rtv_==UINT_MAX) return;
        r_.dev->CreateShaderResourceView(effects_before_texture(),nullptr,r_.srv_cpu.at(effects_before_srv_));
        r_.dev->CreateRenderTargetView(helper_tex_.effects.Get(),nullptr,r_.rtv_cpu.at(effects_rtv_));
        effects_views_generation_=helper_tex_.generation;
    }
    D3D12_RESOURCE_STATES mask=D3D12_RESOURCE_STATE_COMMON;
    r_.transition(helper_tex_.effects.Get(),mask,D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto rtv=r_.rtv_cpu.at(effects_rtv_);
    bool drawn=false;
    if (effects_before_frame_==r_.frame && effects_seen_frame_==r_.frame && look_used_.dlss_effects) {
        D3D12_RESOURCE_STATES colour=D3D12_RESOURCE_STATE_COMMON;
        r_.transition(effects_before_texture(),colour,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        r_.transition(world_picture_->res,world_picture_->state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        // (the world's depth, where it can be read: no mask on the sky)
        const bool depth=world_depth_ && world_depth_->res && format_info(world_depth_->format).dxgi==DXGI_FORMAT_R24G8_TYPELESS;
        D3D12_CPU_DESCRIPTOR_HANDLE depth_view{};
        if (depth) {
            r_.transition(world_depth_->res,world_depth_->state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            depth_view=r_.srv_cpu.at(world_depth_->srv);
        }
        drawn=look_passes_.mask(rtv,helper_size_[0],helper_size_[1],r_.srv_cpu.at(world_picture_->srv),r_.srv_cpu.at(effects_before_srv_),4.f,
            depth ? &depth_view : nullptr,depth ? world_depth_->real_width() : 0,depth ? world_depth_->real_height() : 0);
        r_.transition(effects_before_texture(),colour,D3D12_RESOURCE_STATE_COMMON);
        invalidate_owned_state();
    }
    if (!drawn) { const float zero[4]{}; r_.list->ClearRenderTargetView(rtv,zero,0,nullptr); }
    effects_masked_+=drawn; if (++effects_handoffs_==600) {
        log("native: DLSS effects mask: %u of the last 600 hand-offs had effects (a mask drawn)",effects_masked_);
        effects_masked_=effects_handoffs_=0;
    }
    r_.transition(helper_tex_.effects.Get(),mask,D3D12_RESOURCE_STATE_COMMON);
}
// Path tracing's sky round the eye (version 51, the generation's "sky"): each sky draw the game makes into the world
// picture (fixed-function, no depth writes and no fog, a view without the eye's place, every point it draws over 300 units
// out: the dome, its clouds, the sun and moon and their glow; the sky census, December 9, 2026) drawn again, after the
// game's own, into the six faces round the eye, so a mirror ray meets the sky as the game drew it whichever way it goes
// (look_bounce.hlsl's truth_sky_shown). Before, it met the picture's own sky pixel where the picture had one and an
// estimate elsewhere, and the two did not match: blocks and streaks in the water at night. The faces are cleared at the
// frame's first sky draw. Only with path tracing and Water (Trial). True: the draw is done.
uint64_t sky_cube_frame_=UINT64_MAX, sky_turn_frame_=UINT64_MAX, sky_rtv_generation_=0;
UINT sky_rtv_[6]{UINT_MAX,UINT_MAX,UINT_MAX,UINT_MAX,UINT_MAX,UINT_MAX};
SceneryTarget sky_faces_[6];
DirectX::XMFLOAT4X4 sky_turn_{};
bool sky_cube_drawing_=false;
uint32_t sky_cube_draws_=0;
const uint8_t *stream_vertices(UINT first,UINT count) const {
    if (!streams_[0].vb || !streams_[0].stride) return nullptr;
    const BufferStore &b=streams_[0].vb->buf;
    const uint8_t *base=b.dynamic ? b.slice.cpu : (b.shadow.empty() ? nullptr : b.shadow.data());
    return base && SIZE_T(first+count)*streams_[0].stride<=b.size ? base+SIZE_T(first)*streams_[0].stride : nullptr;
}
template<class Draw> bool sky_cube_draws(Draw draw,const uint8_t *v,UINT stride,UINT count) {
    if (sky_cube_drawing_ || independent_view_target_ || recording_ || ui_count_ || !helper_tex_.sky || !(look_traced_wanted() || look_rt_mirrors()) ||
        !look_used_.water || !v || stride<12 || !count || (vs_&0x80000000) || (vs_&D3DFVF_POSITION_MASK)!=D3DFVF_XYZ ||
        rs_[D3DRS_ZWRITEENABLE] || rs_[D3DRS_FOGENABLE] || !rt_ || !(rt_->img==world_picture_ || (stereo_.mode && rt_==stereo_scene_.Get())))
        return false;
    const D3DMATRIX &view=xf_[0];
    if (view._41!=0 || view._42!=0 || view._43!=0) return false;
    using namespace DirectX;
    const XMMATRIX seen=XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&view));
    const XMMATRIX to_eye=XMMatrixMultiply(XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&xf_[10])),seen);
    for (UINT i=0;i<count;i+=(std::max)(1u,count/16)) {
        XMFLOAT3 p; upload_read(v+SIZE_T(i)*stride,&p,12);   // (most are a dynamic buffer's: upload memory)
        if (XMVectorGetX(XMVector3LengthSq(XMVector3TransformCoord(XMLoadFloat3(&p),to_eye)))<300.f*300.f) return false;
    }
    // The camera's turn: a dome strip's view is it; the clouds and the sun and moon draw with no view (their world holds the
    // turn), so the frame's dome's, or the camera's own.
    const bool turns=!(view._11==1 && view._22==1 && view._33==1 && view._12==0 && view._13==0 && view._21==0 && view._23==0 && view._31==0 && view._32==0);
    if (turns) { XMStoreFloat4x4(&sky_turn_,seen); sky_turn_frame_=r_.frame; }
    XMFLOAT4X4 camera; memcpy(&camera,&camera_view_,64); camera._41=camera._42=camera._43=0;
    const XMMATRIX turn=turns ? seen : XMLoadFloat4x4(sky_turn_frame_==r_.frame ? &sky_turn_ : &camera);
    const XMMATRIX back=XMMatrixMultiply(seen,XMMatrixInverse(nullptr,turn));   // (into the world's axes round the eye)
    sky_cube_drawing_=true;
    draw();   // the game's own first
    if (sky_rtv_generation_!=helper_tex_.generation) {
        const DXGI_FORMAT format=helper_tex_.sky->GetDesc().Format;
        for (UINT f=0;f<6;++f) {
            if (sky_rtv_[f]==UINT_MAX && (sky_rtv_[f]=r_.rtv_cpu.alloc())==UINT_MAX) { sky_cube_drawing_=false; return true; }
            D3D12_RENDER_TARGET_VIEW_DESC d{};
            d.Format=format; d.ViewDimension=D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
            d.Texture2DArray.FirstArraySlice=f; d.Texture2DArray.ArraySize=1;
            r_.dev->CreateRenderTargetView(helper_tex_.sky.Get(),&d,r_.rtv_cpu.at(sky_rtv_[f]));
            SceneryTarget &t=sky_faces_[f];
            t.width=t.height=look::sky_face; t.color=format; t.depth=DXGI_FORMAT_UNKNOWN; t.rtv=r_.rtv_cpu.at(sky_rtv_[f]);
        }
        sky_rtv_generation_=helper_tex_.generation;
    }
    r_.ensure_open();
    D3D12_RESOURCE_STATES state=D3D12_RESOURCE_STATE_COMMON;
    r_.transition(helper_tex_.sky.Get(),state,D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (sky_cube_frame_!=r_.frame) {
        const float none[4]{};
        for (const SceneryTarget &f:sky_faces_) r_.list->ClearRenderTargetView(f.rtv,none,0,nullptr);
        if (r_.frame%600==0) log("native: the sky round the eye: %u of the game's sky draws last frame",sky_cube_draws_);
        sky_cube_frame_=r_.frame; sky_cube_draws_=0;
    }
    const D3DMATRIX old_view=xf_[0],old_projection=xf_[1];
    const auto old_vp=vp_;
    const DWORD old_z=rs_[D3DRS_ZENABLE],old_cull=rs_[D3DRS_CULLMODE];
    rs_[D3DRS_ZENABLE]=D3DZB_FALSE; rs_[D3DRS_CULLMODE]=D3DCULL_NONE;   // (no depth; the faces' turns are not the game's hand)
    vp_={0,0,look::sky_face,look::sky_face,0,1};
    static const XMFLOAT3 ahead[6]{{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}},up[6]{{0,1,0},{0,1,0},{0,0,-1},{0,0,1},{0,1,0},{0,1,0}};
    XMStoreFloat4x4(reinterpret_cast<XMFLOAT4X4 *>(&xf_[1]),XMMatrixPerspectiveFovLH(XM_PIDIV2,1.f,1.f,100000.f));   // (the dome: 52 430 out)
    for (UINT f=0;f<6;++f) {   // (D3D's cube faces: +x, -x, +y, -y, +z, -z, each with its own up)
        XMStoreFloat4x4(reinterpret_cast<XMFLOAT4X4 *>(&xf_[0]),XMMatrixMultiply(back,XMMatrixLookToLH(XMVectorZero(),XMLoadFloat3(&ahead[f]),XMLoadFloat3(&up[f]))));
        independent_view_target_=&sky_faces_[f];
        invalidate_owned_state();
        draw();
    }
    independent_view_target_=nullptr; xf_[0]=old_view; xf_[1]=old_projection; vp_=old_vp;
    rs_[D3DRS_ZENABLE]=old_z; rs_[D3DRS_CULLMODE]=old_cull;
    invalidate_owned_state();
    r_.transition(helper_tex_.sky.Get(),state,D3D12_RESOURCE_STATE_COMMON);
    ++sky_cube_draws_;
    sky_cube_drawing_=false;
    return true;
}
void helper_round_trip() {
    replay_flush();   // (spells' haze steps held: distort_replay.inl)
    helper_handed_=helper_between_shown_=helper_between_made_=false;
    ++helper_frames_;
    LookLink &link=r_.look_link;
    const char *why=nullptr;
    const D3D12_RESOURCE_DESC d=world_picture_->res ? world_picture_->res->GetDesc() : D3D12_RESOURCE_DESC{};
    const UINT w=UINT(d.Width), h=d.Height;
    if (!world_picture_->res) why="the world picture has no picture yet";
    else if (motion_view_srv_.ptr) why="a check view is shown (it replaces the picture)";
    else if (!helper_source(d)) why="the world picture's format is not one the helper takes";
    else if (helper_tex_.generation && (helper_size_[0]!=w || helper_size_[1]!=h || helper_format_!=d.Format)) why="the helper is opening new pictures";
    else if (!helper_usable(why)) {}
    // (The helper opened these pictures after this frame's motion was drawn into our own: its first frame is the next.)
    else if (motion_made_frame_==r_.frame && !motion_.in_place()) why="the helper is opening new pictures";
    else {
        flush_ui();
        r_.ensure_open();
        if (r_.frame_times) r_.frame_times->gpu_mark(r_.list,FrameTimes::HandoffBegin);
        // (Path tracing, no effect this frame: no copy into "before"; the colour is the picture, look::TracedBefore unset.)
        effects_mask_pass();   // (before the colour is overwritten: it holds the picture before the effects)
        r_.transition(world_picture_->res,world_picture_->state,D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_RESOURCE_STATES colour=D3D12_RESOURCE_STATE_COMMON;
        r_.transition(helper_tex_.colour.Get(),colour,D3D12_RESOURCE_STATE_COPY_DEST);
        r_.list->CopyResource(helper_tex_.colour.Get(),world_picture_->res);
        r_.transition(helper_tex_.colour.Get(),colour,D3D12_RESOURCE_STATE_COMMON);
        look::Slot slot{};
        slot.motion_valid=motion_.hand_over() && motion_made_frame_==r_.frame;   // (drawn in place: motion_frame)
        if (motion_now_.frame==r_.frame) {
            memcpy(slot.view,&motion_now_.view,64); memcpy(slot.projection,&motion_now_.projection,64);
            memcpy(slot.previous_view,&motion_before_.view,64); memcpy(slot.previous_projection,&motion_before_.projection,64);
        }
        // The sun pass: when our scenery wrote its two pictures this frame (at this size) and the light is this frame's.
        slot.sun=look_used_.sun && helper_tex_.sun_term && slot.motion_valid && motion_now_.frame==r_.frame &&
            sun_light_frame_==r_.frame && sun_targets_.hand_over(helper_tex_.generation,w,h,r_.frame);
        // Our own sun light: what our scenery wrote this frame (it falls back to today's when its surface could not be made).
        slot.sun_own=slot.sun && sun_targets_.own(r_.frame);
        slot.lamp_direct=slot.sun_own && helper_tex_.sun_lamps && sun_targets_.lamps(r_.frame) ? look_lamp_direct(look_used_.lamp_strength) : 0.f;
        helper_slot_fill(slot,w,h,jitter_now_,world_depth_ && (world_depth_->format==D3DFMT_D16 || world_depth_->format==D3DFMT_D16_LOCKABLE),
            motion_fresh_now_,sun_targets_);
        // Frame generation: its check view (the first made frame), or its frames on screen (not under another check view):
        // as many as asked for, the pictures hold and the card allows.
        unsigned made=look_used_.view ? 1u : (std::min)((std::max)(look_used_.framegen,1u),helper_tex_.between_count());
        if (const unsigned most=r_.look_link.between_most(); most && made>most) made=most;
        slot.between=(look_used_.view==ViewBetween || (presenter_.running() && !look_used_.view)) && helper_tex_.between ? made : 0u;
        framegen_count_=slot.between;
        // DLSS 5 (a trial): on the finished picture where its feature was made with these pictures, never under a check
        // view; at amount 0 nothing runs (our picture as it is). Our own mixing off (the start): every dial of it at the
        // value that holds nothing back, so the helper's pass gives NVIDIA's picture as it is.
        slot.nr=dlss5_on(look_used_) && look_used_.dlss5_amount>0 && !look_used_.view && (helper_traced_key_&look::GenerationNr) ? 1u : 0u;
        slot.nr_amount=look_used_.dlss5_amount; slot.nr_tone=look_used_.dlss5_tone; slot.nr_detail=look_used_.dlss5_detail;
        slot.nr_skin=look_used_.dlss5_skin; slot.nr_look=look_used_.dlss5_look;
        const bool nr_mix=look_used_.dlss5_mix!=0;
        slot.nr_colours=nr_mix ? look_used_.dlss5_colors : 1.f; slot.nr_keep=nr_mix ? look_used_.dlss5_keep : 0.f;
        slot.nr_brighten=look_dlss5_limit(nr_mix ? look_used_.dlss5_brighten : 1.f); slot.nr_darken=look_dlss5_limit(nr_mix ? look_used_.dlss5_darken : 1.f);
        slot.nr_characters=nr_mix ? look_used_.dlss5_characters : 1.f; slot.nr_effects=nr_mix ? look_used_.dlss5_effects : 1.f;
        slot.nr_sky=nr_mix ? look_used_.dlss5_sky : 1.f;
        slot.nr_flags=(nr_mix && look_used_.dlss5_lights ? 1u : 0u) | (look_used_.dlss5_compare ? 2u : 0u) | (look_used_.dlss5_automask ? 0u : 4u);
        helper_handed_=r_.hand_off(slot);
        r_.ensure_open();
        if (helper_handed_) helper_after_hand_off(slot);
        long between_state; unsigned between_result;
        link.between_status(between_state,between_result);
        helper_between_made_=helper_handed_ && slot.between && between_state==look::PartReady;
        helper_between_shown_=helper_between_made_ && look_used_.view==ViewBetween;
        // The evaluate answers on a fence of its own: with frame generation the window pass and the interface go on, and
        // the made frame's pass waits (framegen_present); the check view reads `between` in this window pass.
        framegen_between_n_=helper_handed_ && slot.between ? slot.n : 0;
        framegen_cut_=slot.reset!=0;
        if (framegen_between_n_ && (!presenter_.running() || look_used_.view)) framegen_between_wait(false);
        invalidate_owned_state();
        why=helper_handed_ ? "in use" : "stopped after a failure";
    }
    helper_handoffs_+=helper_handed_;
    if (strcmp(why,helper_gate_)) {
        helper_gate_=why;
        log("native: look helper: %s from frame %llu",why,static_cast<unsigned long long>(r_.frame));
    }
}

// Frame generation's presenter on while the setting asks for it (flat, never in VR): the screen moves onto its queue. At
// Present, before the frame is shown. One that could not start is not tried again until the setting changes.
bool reflex_on_=false;   // NVIDIA Reflex's low latency mode, on while frame generation runs (nvidia_low_latency)
void framegen_control() {
    if (!framegen_on(look_used_)) {
        framegen_failed_=false;
        if (reflex_on_) { reflex_on_=false; log("native: frame generation: Reflex's low latency off (%d)",nvidia_low_latency(r_.dev,false)); }
        if (presenter_.running()) {
            log("native: frame generation off after %llu frames shown, %llu of them made, %llu made frames skipped (the screen behind), %llu withheld (NVIDIA's word),"
                " %llu presents failed; the interface over made frames from its layers %llu times (%llu draws into them), from the difference %llu times;"
                " names moved with their places %llu times",
                static_cast<unsigned long long>(presenter_.shown()+presenter_.made_shown()),
                static_cast<unsigned long long>(presenter_.made_shown()),static_cast<unsigned long long>(presenter_.skipped()),static_cast<unsigned long long>(presenter_.withheld()),
                static_cast<unsigned long long>(presenter_.failed()),
                static_cast<unsigned long long>(framegen_layer_frames_),static_cast<unsigned long long>(framegen_layer_draws_),
                static_cast<unsigned long long>(framegen_mask_frames_),static_cast<unsigned long long>(framegen_names_moved_));
            presenter_.stop();
            framegen_worlds_drop();
            framegen_made_frame_=false;
            for (auto &l:framegen_layer_) framegen_layer_free(l);
            for (auto &l:framegen_menu_layer_) framegen_layer_free(l);
        }
        return;
    }
    if (!presenter_.running() && !framegen_failed_) {
        if (presenter_.start(r_)) {
            log("native: frame generation on: the screen on its own queue and thread"); framegen_logged_=r_.frame; framegen_vrr_next_=0;
            framegen_failed_logged_=0;
            // Reflex's low latency with it, as NVIDIA asks of frame generation (made frames add a frame of delay; this takes
            // back what the queue of real frames adds). Then NVIDIA's own pacing aids, for the log (status 0 is NVIDIA's OK;
            // -1000 not reached): flip metering (the driver spacing a batch of frames itself) and Reflex as the driver has it.
            const int reflex=nvidia_low_latency(r_.dev,true);
            reflex_on_=reflex==0;
            log("native: frame generation: Reflex's low latency %s (%d)",reflex_on_ ? "on" : "not available",reflex);
            const NvidiaPacing p=nvidia_pacing(presenter_.queue(),r_.dev,r_.hwnd);
            log("native: frame generation: NVIDIA's flip metering %d (feedback 0x%X: 1 no independent flip, 2 mirroring), Reflex %d"
                " (low latency %d, independent flip %d)",p.flip,p.flip_feedback,p.reflex,int(p.low_latency),int(p.iflip));
        }
        else { framegen_failed_=true; log("native: frame generation could not start (%s); the real frames as usual",presenter_.why()); }
    }
    // The screen, every 10 seconds at 60 (the window may move to another): frames timed on one that refreshes when a frame
    // arrives (G-Sync), on vblanks on one that does not (else they tear); not known (no answer from NVIDIA's driver): timed.
    if (presenter_.running() && r_.frame>=framegen_vrr_next_) {
        const bool first=!framegen_vrr_next_;
        if (!first && framegen_vrr_reflex_) {   // (Reflex as the driver has it once frames have run: once a start)
            framegen_vrr_reflex_=false;
            log("native: frame generation: Reflex's low latency as NVIDIA's driver has it: %d",int(nvidia_low_latency_status(r_.dev)));
        }
        if (first) framegen_vrr_reflex_=reflex_on_;
        framegen_vrr_next_=r_.frame+600;
        if (presenter_.failed()!=framegen_failed_logged_) {   // (on change, at most every 600 frames: a lost device fails each one)
            framegen_failed_logged_=presenter_.failed();
            log("native: frame generation: %llu presents failed since it started",static_cast<unsigned long long>(framegen_failed_logged_));
        }
        const ScreenVrr v=screen_vrr(r_.hwnd);
        presenter_.set_vblank(v.follows==0);
        if (first || v.follows!=framegen_vrr_.follows || v.bits!=framegen_vrr_.bits)
            log("native: frame generation: the screen %s (NVIDIA's variable refresh bits 0x%02X)",v.follows>0 ? "refreshes when a frame "
                "arrives (G-Sync): its frames timed" : v.follows==0 ? "has a fixed refresh here: its frames on vblanks" :
                "is not known to NVIDIA's driver: its frames timed",v.bits);
        framegen_vrr_=v;
    }
}
ScreenVrr framegen_vrr_{};
uint64_t framegen_vrr_next_=0;   // the frame of the next look at the screen
uint64_t framegen_failed_logged_=0;   // the presenter's failed presents last logged
bool framegen_vrr_reflex_=false;
// Frame generation's names: this frame's names (their places and rectangles, look_frame.inl) with each one's step from
// where its place stood last frame to where it stands now, in window pixels (last frame's minus this frame's), through the
// main camera of both frames. A place last frame within 2 units is the same name's. None after a cut, or without last
// frame's camera.
uint64_t framegen_names_moved_=0;
bool framegen_name_steps(LookPasses::MovedNames &steps, UINT w, UINT h) const {
    steps.count=0;
    // (a frame with the game's screen flash in the names layer: a name's box would cut its hole in the flash, so none move)
    if (flash_frame_==r_.frame || name_anchors_.empty() || framegen_cut_ || motion_now_.frame!=r_.frame || motion_before_.frame+1!=r_.frame) return false;
    const auto project=[&](const DirectX::XMFLOAT4X4 &m, const float *p, float &x, float &y) {   // (row vectors)
        const float cx=p[0]*m._11+p[1]*m._21+p[2]*m._31+m._41, cy=p[0]*m._12+p[1]*m._22+p[2]*m._32+m._42;
        const float cw=p[0]*m._14+p[1]*m._24+p[2]*m._34+m._44;
        if (cw<=1e-4f) return false;
        x=(cx/cw*.5f+.5f)*float(w); y=(.5f-cy/cw*.5f)*float(h);
        return true;
    };
    for (const NameAnchor &a:name_anchors_) {
        if (a.rect[2]<a.rect[0] || steps.count>=LookPasses::MovedNames::kMost) continue;   // (no glyphs drawn for it)
        const float *before=a.world;
        float nearest=4.f;   // (2 units, squared)
        for (const NameAnchor &b:name_anchors_before_) {
            const float dx=b.world[0]-a.world[0], dy=b.world[1]-a.world[1], dz=b.world[2]-a.world[2], d=dx*dx+dy*dy+dz*dz;
            if (d<nearest) { nearest=d; before=b.world; }
        }
        float x0,y0,x1,y1;
        if (!project(motion_now_.vp,a.world,x1,y1) || !project(motion_before_.vp,before,x0,y0)) continue;
        float (&r)[4]=steps.rect[steps.count];
        r[0]=a.rect[0]-2; r[1]=a.rect[1]-2; r[2]=a.rect[2]+2; r[3]=a.rect[3]+2;   // (the glyphs' edges)
        float (&s)[4]=steps.shift[steps.count];
        s[0]=x0-x1; s[1]=y0-y1; s[2]=s[3]=0;
        ++steps.count;
    }
    return steps.count!=0;
}
// Frame generation's Present: this frame's real picture kept for the presenter, and the frames NVIDIA made before it
// finished as the real one is (the window pass on each: resize, sharpening, the names layer, the real frame's interface
// from its two layers; else where the finished frame differs from the window image the game copied under that interface).
// All go to the presenter, which shows the made ones first, with NVIDIA's "do not show them" read back for it.
void framegen_present(Image *bb, VrProducer *producer) {
    replay_flush();   // (spells' haze steps held: distort_replay.inl)
    const UINT w=bb->width,h=bb->height;
    const unsigned k=presenter_.next(), count=(std::min)(framegen_count_,look::max_between);
    bool pictures=w==r_.width && h==r_.height && distortion_texture(framegen_real_[k],w,h,D3DFMT_A8R8G8B8);
    for (unsigned i=0;i<count && pictures;++i) pictures=distortion_texture(framegen_made_[k][i],w,h,D3DFMT_A8R8G8B8);
    if (!pictures) {   // (no memory, or a size the swap chain does not have yet)
        log("native: frame generation stopped: its pictures could not be made at %ux%u; the real frames as usual",w,h);
        presenter_.stop();
        framegen_failed_=true;
        framegen_made_frame_=0;
        framegen_between_wait(true);
        if (r_.hdr && hdr_world_frame_==r_.frame) r_.hdr_world=look_passes_.read(hdr_world_);   // (this frame's HDR world)
        r_.present(bb->res,bb->state,producer);
        return;
    }
    Image &real=static_cast<Texture8 *>(framegen_real_[k].Get())->img;
    flush_ui();
    framegen_between_wait(true);   // (the real frame's interface already on its way; the made frames' passes wait for NVIDIA's)
    r_.ensure_open();
    Image *copied=window_image_ready_ && window_image_ ? &static_cast<Texture8 *>(window_image_.Get())->img : nullptr;
    const UINT between_srv[look::max_between]{helper_between_srv_,helper_between_more_srv_[0],helper_between_more_srv_[1]};
    D3D12_RESOURCE_STATES *between_state[look::max_between]{&helper_between_state_,&helper_between_more_state_[0],&helper_between_more_state_[1]};
    bool with_made=helper_between_made_ && count && !look_used_.view && copied && copied->width==w && copied->height==h;
    for (unsigned i=0;i<count;++i) with_made=with_made && between_srv[i]!=UINT_MAX && helper_tex_.made(i);
    ID3D12Resource *made_res[look::max_between]{};
    // An HDR world this frame (the window pass wrote it): each made frame's own beside it, as the real frame's.
    const bool hdr=r_.hdr && hdr_world_frame_==r_.frame && hdr_world_.res && hdr_world_.width==w && hdr_world_.height==h;
    LookPasses::Picture *worlds=framegen_world_[k];
    FramePresenter::Worlds shown_worlds{};
    if (with_made) {
        Image *layer=names_drawn_ && names_layer_ ? &static_cast<Texture8 *>(names_layer_.Get())->img : nullptr;
        const bool layers=framegen_layers_live_ && framegen_layer_[0].width==w && framegen_layer_[0].height==h;
        if (!layers && !framegen_layers_off_) framegen_layers_off_="its layers are another size";
        if (layer) r_.transition(layer->res,layer->state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        D3D12_CPU_DESCRIPTOR_HANDLE over[2]{};
        if (layers)
            for (unsigned i=0;i<2;++i) {
                r_.transition(framegen_layer_[i].res.Get(),framegen_layer_[i].state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                over[i]=r_.srv_cpu.at(framegen_layer_[i].srv);
            }
        else {
            ++framegen_mask_frames_;
            if (framegen_mask_logged_!=framegen_layers_off_) {
                framegen_mask_logged_=framegen_layers_off_;
                log("native: frame generation: the interface over a made frame from the difference with the window image (%s; frame %llu)",
                    framegen_layers_off_,static_cast<unsigned long long>(r_.frame));
            }
        }
        const D3D12_CPU_DESCRIPTOR_HANDLE names=layer ? r_.srv_cpu.at(layer->srv) : D3D12_CPU_DESCRIPTOR_HANDLE{};
        // The names: each moved back toward where its place was the frame before, by the made frame's share of the way.
        LookPasses::MovedNames steps, moved;
        const bool moving=layer && framegen_name_steps(steps,w,h);
        if (moving) { moved=steps; framegen_names_moved_+=steps.count; }
        for (unsigned i=0;i<count && with_made;++i) {
            Image &made=static_cast<Texture8 *>(framegen_made_[k][i].Get())->img;
            ID3D12Resource *between=helper_tex_.made(i);
            r_.transition(between,*between_state[i],D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            r_.transition(made.res,made.state,D3D12_RESOURCE_STATE_RENDER_TARGET);
            const float share=float(count-i)/float(count+1);   // (the i-th of `count` made frames: (i + 1) / (count + 1) of the way)
            for (unsigned j=0;moving && j<steps.count;++j) { moved.shift[j][0]=share*steps.shift[j][0]; moved.shift[j][1]=share*steps.shift[j][1]; }
            LookPasses::Outline outline{};   // (a made frame: the real frame's shapes, moved back along the motion as its picture)
            const bool outlined=cel_inputs(outline,share);
            D3D12_CPU_DESCRIPTOR_HANDLE body_view{};
            const D3D12_CPU_DESCRIPTOR_HANDLE *body=body_layer_view(body_view);   // (an Invisible body stays where it was)
            LookPasses::Ring ring{};
            const bool ringed=ring_inputs(ring,w,h);   // (the real frame's: ring_inputs)
            look_passes_.window(made.rtv_handle(this,0),w,h,r_.srv_cpu.at(between_srv[i]),helper_result_[0],helper_result_[1],
                layer ? &names : nullptr,look_used_.resize!=0,nullptr,look_used_.sharpen,layers ? over : nullptr,moving ? &moved : nullptr,
                outlined ? &outline : nullptr,body,hdr ? &worlds[i] : nullptr,look::between_pq(helper_traced_key_) ? look::between_pq_white/10000.f : 0.f,
                false,ringed ? &ring : nullptr);
            if (hdr && worlds[i].res) {
                r_.transition(worlds[i].res.Get(),worlds[i].state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                shown_worlds.made[i]=worlds[i].res.Get();
            }
            r_.transition(between,*between_state[i],D3D12_RESOURCE_STATE_COMMON);
            if (!layers) {   // the difference mask: the real frame's pixels wherever they differ from the window image under them
                r_.transition(bb->res,bb->state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                r_.transition(copied->res,copied->state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                // (the step: two 8-bit levels, so the game's exact copy of the window image reads as the same picture)
                with_made=look_passes_.lay_interface(made.rtv_handle(this,0),w,h,r_.srv_cpu.at(bb->srv),r_.srv_cpu.at(copied->srv),2.f/255);
            }
            r_.transition(made.res,made.state,D3D12_RESOURCE_STATE_COPY_SOURCE);
            made_res[i]=made.res;
        }
        if (layers) ++framegen_layer_frames_;
        invalidate_owned_state();
    }
    // NVIDIA's "do not show the made frames" for this hand-off (its queue waited for the answer above), read by the presenter
    // once our queue is past this frame; and our own: a cut (the frame's motion starts afresh) has nothing to show between.
    const volatile uint8_t *skip=with_made && !framegen_cut_ ? framegen_skip_copy(k) : nullptr;
    if (framegen_cut_) with_made=false;
    r_.transition(bb->res,bb->state,D3D12_RESOURCE_STATE_COPY_SOURCE);
    r_.transition(real.res,real.state,D3D12_RESOURCE_STATE_COPY_DEST);
    r_.list->CopyResource(real.res,bb->res);
    r_.transition(real.res,real.state,D3D12_RESOURCE_STATE_COPY_SOURCE);
    const unsigned shown=with_made ? count : 0;
    framegen_made_frame_=shown;
    ID3D12Resource *real_res=real.res;
    // The real frame's world kept with its set (the next frame's window pass writes hdr_world_ before this one is shown).
    LookPasses::Picture &kept=worlds[FramePresenter::kMade];
    if (hdr && look_passes_.make(kept,w,h,DXGI_FORMAT_R16G16B16A16_FLOAT,false)) {
        r_.transition(hdr_world_.res.Get(),hdr_world_.state,D3D12_RESOURCE_STATE_COPY_SOURCE);
        r_.transition(kept.res.Get(),kept.state,D3D12_RESOURCE_STATE_COPY_DEST);
        r_.list->CopyResource(kept.res.Get(),hdr_world_.res.Get());
        r_.transition(kept.res.Get(),kept.state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        shown_worlds.real=kept.res.Get();
    }
    if (hdr) memcpy(shown_worlds.tint,r_.hdr_tint,sizeof shown_worlds.tint);
    // A check (framegen-made.flag beside the renderer, read twice a second at 60): only made frames on screen, the last also
    // shown in its real frame's place, so a picture of the screen is always a made frame as it is finished for the screen.
    static const std::wstring made_flag=dll_dir()+L"\\framegen-made.flag";
    if ((r_.frame%30)==0) framegen_made_only_=GetFileAttributesW(made_flag.c_str())!=INVALID_FILE_ATTRIBUTES;
    if (framegen_made_only_ && shown) { real_res=made_res[shown-1]; shown_worlds.real=shown_worlds.made[shown-1]; }
    const double interval=game_time_.interval();
    r_.present_shown([&](uint64_t ready) { presenter_.show(made_res,shown,real_res,ready,interval,skip,shown_worlds); });
    if (r_.frame-framegen_logged_>=3600) {   // once a minute at 60 (the counts since it started)
        framegen_logged_=r_.frame;
        log("native: frame generation: %llu frames shown since it started, %llu of them made; %llu made frames skipped (the screen behind), %llu withheld (NVIDIA's word);"
            " the interface over made frames from its layers %llu times (%llu draws into them), from the difference %llu times;"
                " names moved with their places %llu times",
            static_cast<unsigned long long>(presenter_.shown()+presenter_.made_shown()),static_cast<unsigned long long>(presenter_.made_shown()),
            static_cast<unsigned long long>(presenter_.skipped()),static_cast<unsigned long long>(presenter_.withheld()),static_cast<unsigned long long>(framegen_layer_frames_),
            static_cast<unsigned long long>(framegen_layer_draws_),static_cast<unsigned long long>(framegen_mask_frames_),static_cast<unsigned long long>(framegen_names_moved_));
    }
}

static constexpr const char *dlss_not_running_="the upscaler is not running (the plain resize meanwhile)";
// DLSS made in `mode` for the current pictures (opened by the helper; its last evaluate may have been refused).
bool helper_dlss_made(uint32_t mode) const {
    const LookLink &link=r_.look_link;
    long state; unsigned result;
    link.sr_status(state,result);
    return helper_sr_published_ && mode && helper_sr_mode_==mode && (state==look::PartReady || state==look::PartStalled) &&
        link.opened(helper_tex_.generation);
}
// DLSS's output pixels while it runs in `mode` for the current pictures (made, opened, in use), else 0. At DLAA the
// output is the world picture's size; at Quality, Balanced and Performance the window's.
uint64_t helper_dlss_output(uint32_t mode) const {
    long state; unsigned result;
    r_.look_link.sr_status(state,result);
    return state==look::PartReady && helper_dlss_made(mode) ? uint64_t(helper_result_[0])*helper_result_[1] : 0;
}
// The gate's last step: the link takes this frame, and in a mode that upscales DLSS is made for these pictures (before
// that, the helper's result would wait on it: the plain resize instead). After a refused evaluate the frames still go,
// so DLSS is tried again each frame; the helper's copy meanwhile is the world picture enlarged.
bool helper_usable(const char *&why) {
    if (!r_.look_link.usable(helper_tex_.generation,why)) return false;
    if (look_dlss_upscales(look_used_.dlss) && !helper_dlss_made(look_used_.dlss)) {
        why=dlss_not_running_;
        return false;
    }
    return true;
}

// The helper's folder, where NVIDIA's and AMD's DLLs are too: the download's `xiris` folder beside the renderer, else the
// renderer's own folder (builds, and installs from 1.0.8 and before). Asked at each use, so a folder copied in later counts.
static std::wstring helper_dir() {
    const std::wstring sub=dll_dir()+L"\\xiris";
    return GetFileAttributesW((sub+L"\\xiris-helper.exe").c_str())!=INVALID_FILE_ATTRIBUTES ? sub : dll_dir();
}
// Where NVIDIA's DLL is (native.nvidia_dir: nvngx_dlss.dll; empty: beside the helper), read once. Quotes are dropped (a
// copied path keeps them, and the helper's command line would split on them); the ini's text is UTF-8, else ANSI.
static const std::wstring &nvidia_dir() {
    static const std::wstring dir=[] {
        std::string a=cfg("native.nvidia_dir","");
        a.erase(std::remove(a.begin(),a.end(),'"'),a.end());
        const size_t first=a.find_first_not_of(" \t"), last=a.find_last_not_of(" \t");
        a=first==std::string::npos ? std::string() : a.substr(first,last-first+1);
        wchar_t w[MAX_PATH]{};
        if (!a.empty() && !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,a.c_str(),-1,w,MAX_PATH) &&
            !MultiByteToWideChar(CP_ACP,0,a.c_str(),-1,w,MAX_PATH)) w[0]=0;
        return std::wstring(w);
    }();
    return dir;
}
// Why DLSS cannot run on this machine, found before the helper tries it (read once; "" when nothing stands in its way):
// not an NVIDIA card (DXGI's vendor id), or NVIDIA's DLL in neither place NGX looks (native.nvidia_dir, beside the
// helper). A card NVIDIA's NGX itself turns down (no DLSS on it) shows once the helper has tried (look_values_state).
// ... and whether DLSS cannot run at all: blocked, or NVIDIA's NGX said the card has none (0xBAD00001), kept for the
// session (asked no more, the answer would lapse, and the mode would come and go with new pictures each time).
mutable bool dlss_refused_=false;
bool dlss_impossible() const {
    if (!dlss_refused_) {
        long sr=look::PartOff; unsigned code=0;
        r_.look_link.sr_status(sr,code);
        dlss_refused_=sr==look::PartFailed && code==0xBAD00001u && helper_upscaler_==UpscalerDlss;
    }
    return dlss_refused_ || *dlss_blocked();
}
const char *dlss_blocked() const {
    static const char *why=[this] {
        DXGI_ADAPTER_DESC1 d{};
        if (r_.adapter && SUCCEEDED(r_.adapter->GetDesc1(&d)) && d.VendorId!=0x10DE) return "not an NVIDIA graphics card";
        const auto has=[](const std::wstring &folder) {
            return !folder.empty() && GetFileAttributesW((folder+L"\\nvngx_dlss.dll").c_str())!=INVALID_FILE_ATTRIBUTES;
        };
        if (!has(nvidia_dir()) && !has(helper_dir())) return "NVIDIA's DLSS file (nvngx_dlss.dll) is not beside xiris-helper.exe";
        return "";
    }();
    return why;
}

// Why FSR cannot run on this machine, found before the helper tries it (read once; "" when nothing stands in its way):
// AMD's loader or upscaler DLL not beside the helper (which loads them from its own folder).
const char *fsr_blocked() const {
    static const char *why=[] {
        for (const wchar_t *file:{L"\\amd_fidelityfx_loader_dx12.dll",L"\\amd_fidelityfx_upscaler_dx12.dll"})
            if (GetFileAttributesW((helper_dir()+file).c_str())==INVALID_FILE_ATTRIBUTES)
                return "AMD's FSR files (amd_fidelityfx_loader_dx12.dll, amd_fidelityfx_upscaler_dx12.dll) are not beside xiris-helper.exe";
        return "";
    }();
    return why;
}
// The upscaler that runs the modes, from the choice (LookUpscaler): DLSS or FSR as chosen; automatically DLSS where it can
// run (dlss_impossible: an NVIDIA card with NVIDIA's file, whose NGX has not said it has none), else FSR.
uint32_t upscaler_for(uint32_t choice) const {
    if (choice==UpscalerDlss || choice==UpscalerFsr) return choice;
    return dlss_impossible() ? uint32_t(UpscalerFsr) : uint32_t(UpscalerDlss);
}
// The upscaler in use cannot run here: DLSS's dlss_impossible, or AMD's files missing for FSR (the modes then do nothing).
bool upscaler_impossible(uint32_t upscaler) const { return upscaler==UpscalerFsr ? *fsr_blocked()!=0 : dlss_impossible(); }
static const char *upscaler_name(uint32_t upscaler) { return upscaler==UpscalerFsr ? "FSR" : "DLSS"; }
// DLSS 5 (a trial; flat only). Why it cannot run on this machine, found before the helper tries it (read once; "" when
// nothing stands in its way): not an NVIDIA card, or NVIDIA's file for it in neither place NGX looks. XIris does not ship
// that file (it is in none of NVIDIA's SDKs): a player who has it puts it where nvngx_dlss.dll is.
const char *dlss5_blocked() const {
    static const char *why=[this] {
        DXGI_ADAPTER_DESC1 d{};
        if (r_.adapter && SUCCEEDED(r_.adapter->GetDesc1(&d)) && d.VendorId!=0x10DE) return "not an NVIDIA graphics card";
        const auto has=[](const std::wstring &folder) {
            return !folder.empty() && GetFileAttributesW((folder+L"\\nvngx_dlssnr.dll").c_str())!=INVALID_FILE_ATTRIBUTES;
        };
        return has(nvidia_dir()) || has(helper_dir()) ? "" :
            "NVIDIA's DLSS 5 file (nvngx_dlssnr.dll) is not beside xiris-helper.exe; XIris does not include it";
    }();
    return why;
}
// ... or NVIDIA's NGX would not make it this session (told by the helper's failure, kept for the session, so its pictures
// are not made again and again): NVIDIA's own file runs on the RTX 50 series only.
mutable bool dlss5_refused_=false;
const char *dlss5_why() const {
    if (!dlss5_refused_) {
        long state=look::PartOff; unsigned code=0;
        r_.look_link.nr_status(state,code);
        dlss5_refused_=state==look::PartFailed;
    }
    return *dlss5_blocked() ? dlss5_blocked() : dlss5_refused_ ?
        "NVIDIA's DLSS 5 would not start on this graphics card (NVIDIA's file runs on the RTX 50 series)" : "";
}
// On: asked for, not in the headset (each eye would need a DLSS 5 of its own, with its own pictures: not built), and
// nothing in its way. From the first picture, the title screen included, as DLSS itself is.
bool dlss5_on(const LookOptions &want) const {
    return want.dlss5 && !(stereo_.mode || stereo_.producer.configured()) && !*dlss5_why();
}
// NVIDIA's part of the helper as this look wants it: DLSS (Ray Reconstruction comes with it), its frame generation,
// DLSS 5. For the start note: a wrong yes costs an unseen start of it at the title screen, a wrong no the 2 s at login.
bool helper_nvidia_wanted(const LookOptions &want) const {
    return (want.dlss && want.upscaler!=UpscalerFsr) || (framegen_on(want) && want.framegen_by!=UpscalerFsr) || want.dlss5;
}
static std::wstring helper_note_file() { return dll_dir()+L"\\xiris\\settings\\helper-start.txt"; }   // (the panel's settings folder)
// Frame generation's makers, the same way. NVIDIA's cannot run here: DLSS cannot (dlss_impossible), NVIDIA's frame
// generation file is missing, or NGX would not start it this session (no frame generation on this card: an RTX 40 or newer
// makes it; told by a failure before NGX said how many frames it makes, kept for the session).
mutable bool fg_refused_=false;
const char *dlssg_blocked() const {
    static const char *why=[] {
        const auto has=[](const std::wstring &folder) {
            return !folder.empty() && GetFileAttributesW((folder+L"\\nvngx_dlssg.dll").c_str())!=INVALID_FILE_ATTRIBUTES;
        };
        return has(nvidia_dir()) || has(helper_dir()) ? "" : "NVIDIA's frame generation file (nvngx_dlssg.dll) is not beside xiris-helper.exe";
    }();
    return why;
}
const char *framegen_dlss_why() const {
    if (!fg_refused_ && helper_framegen_by_==UpscalerDlss) {
        long state=look::PartOff; unsigned code=0;
        r_.look_link.between_status(state,code);
        fg_refused_=state==look::PartFailed && r_.look_link.between_most()==0;
    }
    return *dlss_blocked() ? dlss_blocked() : *dlssg_blocked() ? dlssg_blocked() : fg_refused_ || dlss_refused_ ?
        "NVIDIA's frame generation is not available on this card (an RTX 40 or newer makes it)" : "";
}
// AMD's cannot run here: its loader or frame generation file is not beside the helper.
const char *fsr_fg_blocked() const {
    static const char *why=[] {
        for (const wchar_t *file:{L"\\amd_fidelityfx_loader_dx12.dll",L"\\amd_fidelityfx_framegeneration_dx12.dll"})
            if (GetFileAttributesW((helper_dir()+file).c_str())==INVALID_FILE_ATTRIBUTES)
                return "AMD's frame generation files (amd_fidelityfx_loader_dx12.dll, amd_fidelityfx_framegeneration_dx12.dll) are not beside xiris-helper.exe";
        return "";
    }();
    return why;
}
// Who makes the frames, from the choice: NVIDIA or AMD as chosen; automatically NVIDIA's where it can run, else AMD's.
uint32_t framegen_maker_for(uint32_t choice) const {
    if (choice==UpscalerDlss || choice==UpscalerFsr) return choice;
    return *framegen_dlss_why() ? uint32_t(UpscalerFsr) : uint32_t(UpscalerDlss);
}

// What took effect, as key=value lines for the add-on's options window (xi12_look_values): the picture, the helper and
// each of its features (off, making, on, stalled, failed, unavailable, with NVIDIA's or the helper's code), the sun's
// casters (its cut-outs sent and left out last frame), the sizes, and whether the game's character shadows can be
// switched here. And what this machine can do, so an add-on shows only what applies:
// state_vr 1 with the headset's eyes; state_rt yes, no (state_rt_why) or unknown (the helper has not started: it learns
// whether the card ray traces as it starts); state_dlss_available yes, no (state_dlss_why) or unknown in the same way.
// What reaches the eye a second beside the game's own frames, for the frame rate box (state_shown, state_shown_fps): frame
// generation's frames (real and made, as its presenter showed them), or in the headset spacewarp's (the pictures the
// headset program moved, a refresh each). Over half a second or more; anew when the kind changes.
const char *shown_kind_="";
uint64_t shown_count_=0;
int64_t shown_qpc_=0;
double shown_fps_=0;
void shown_rate() {
    const char *kind="";
    uint64_t count=0;
    if (presenter_.running()) { kind="fg"; count=presenter_.shown()+presenter_.made_shown(); }
    else if (stereo_.mode && stereo_.producer.active() && stereo_.producer.view().warped) { kind="sw"; count=stereo_.producer.view().warped; }
    LARGE_INTEGER now,f; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&f);
    if (strcmp(kind,shown_kind_)) { shown_kind_=kind; shown_count_=count; shown_qpc_=now.QuadPart; shown_fps_=0; return; }
    const double seconds=double(now.QuadPart-shown_qpc_)/double(f.QuadPart);
    if (seconds<0.5) return;
    shown_fps_=count>=shown_count_ ? double(count-shown_count_)/seconds : 0;
    shown_count_=count; shown_qpc_=now.QuadPart;
}
std::string look_values_state(const LookOptions &want) const {
    const LookLink &link=r_.look_link;
    long sr=look::PartOff,sun=look::PartOff;
    unsigned sr_code=0,sun_code=0,casters=0,shapes=0;
    link.sr_status(sr,sr_code); link.sun_status(sun,sun_code,casters,shapes);
    const char *helper=!want.helper ? "off" : link.state()==LookLink::Ready ? "ready" : link.state()==LookLink::Starting ?
        "starting" : link.state()==LookLink::Dead ? "stopped" : "off";
    const char *dlss=!want.dlss ? "off" : sr==look::PartFailed ? "failed" : sr==look::PartStalled ? "stalled" :
        helper_dlss_output(want.dlss) ? "on" : "making";
    const char *sun_state=!want.sun ? "off" : link.state()==LookLink::Dead ? "stopped" : sun==look::PartFailed ? "unavailable" :
        sun==look::PartReady ? (!strcmp(sun_why_,"active") ? "on" : "waiting") : "starting";
    const char *sun_own=!want.sun_own ? "off" : sun_own_state_>=SunOwnNoShaders ? "unavailable" :
        sun_own_state_==SunOwnOn && !strcmp(sun_state,"on") ? "on" : "waiting";
    const char *bounce=!want.sun_bounce ? "off" : !strcmp(sun_own,"on") ? bounce_why_ : "waiting for Enhanced Sun & Moon Lighting";
    const unsigned features=link.sun_features();
    const char *rt=sun==look::PartReady ? (features & look::SunRays ? "yes" : "maps") : sun==look::PartFailed ? "no" : "unknown";
    const char *rt_why=sun==look::PartFailed ? "the helper could not start sun shadows" : "";
    const char *dlss_why=*dlss_blocked() ? dlss_blocked() : dlss_refused_ || (sr==look::PartFailed && sr_code==0xBAD00001u && want.upscaler==UpscalerDlss) ?
        "NVIDIA says this graphics card has no DLSS" : "";
    const char *dlss_available=*dlss_why ? "no" : want.upscaler==UpscalerDlss && (sr==look::PartReady || sr==look::PartStalled) ? "yes" : "unknown";
    // FSR the same way (any DirectX 12 card: only AMD's files can stand in its way before the helper tries).
    const char *fsr_why=*fsr_blocked() ? fsr_blocked() : "";
    const char *fsr_available=*fsr_why ? "no" : want.upscaler==UpscalerFsr && (sr==look::PartReady || sr==look::PartStalled) ? "yes" : "unknown";
    // Path tracing: look_.traced is the request (`want` is past look_effective's gate); the last frame's hand-off (Present
    // counted the frame on), else why not. In the headset the gate is on the headset's own DLSS. The bounce view is our
    // scenery's (the helper still traces); every other view stops it (the motion pass's skip the hand-off).
    const bool headset=stereo_.mode || stereo_.producer.configured();
    LookOptions asked=look_; asked.upscaler=want.upscaler;   // (the choice, with the upscaler in use)
    const std::string needs=look_traced_needs(asked,headset);   // (gated off: only what it still lacks)
    // "failed": the helper could not make its parts for the pictures in use (Ray Reconstruction, its pictures; while new
    // ones are made, "starting"), and keeps ray tracing's light. A card without rays runs Shadow Maps in its place
    // (state_rt=maps), the choice kept for a card that can.
    long traced_part=look::PartOff; unsigned traced_code=0;
    link.traced_status(traced_part,traced_code);
    const char *traced=!want.look || !look_.traced ? "off" : traced_frame_+1==r_.frame ? "on" :
        !strcmp(rt,"maps") ? "no ray tracing on this graphics card" :
        !want.traced ? (needs.empty() ? "starting" : needs.c_str()) :
        want.view && want.view!=ViewBounce ? "a diagnostic view is shown" : traced_part==look::PartFailed && link.state()==LookLink::Ready &&
        link.acknowledged(helper_tex_.generation) ? "failed" : "starting";   // (a stopped helper's last word is not today's light)
    char s[2048];
    snprintf(s,sizeof s,"state_look=%s\nstate_look_reason=%s\nstate_helper=%s\nstate_dlss=%s\nstate_dlss_code=0x%08X\n"
        "state_sun=%s\nstate_sun_code=0x%08X\nstate_sun_why=%s\nstate_sun_casters=%u\n"
        "state_sun_shapes=%u\nstate_sun_cutouts=%u\nstate_sun_overflow=%u\nstate_sun_smooth=%s\nstate_world=%ux%u\nstate_window=%ux%u\nstate_gameshadows=%s\n"
        "state_detail=%s\nstate_dlss_mode=%u\nstate_fallback=%s\nstate_sun_own=%s\nstate_bounce=%s\nstate_bounce_lamps=%u\n"
        "state_vr=%u\nstate_rt=%s\nstate_rt_why=%s\nstate_sun_features=%u\nstate_dlss_available=%s\nstate_dlss_why=%s\nstate_traced=%s\n"
        "state_upscaler=%s\nstate_fsr_available=%s\nstate_fsr_why=%s\n",
        want.look ? "on" : "off",look_off_reason_ ? look_off_reason_ : "",helper,dlss,sr_code,sun_state,sun_code,
        !strcmp(sun_state,"on") ? (look_used_.sun_maps ? "shadow maps" : "ray-traced") : !strcmp(sun_state,"waiting") ? sun_why_ : !strcmp(sun_state,"stopped") ? link.why() : sun_state,
        casters,shapes,sun_stats_.sent_cutouts,sun_stats_.overflow,sun_smooth_state(want).c_str(),
        world_picture_ ? world_picture_->real_width() : 0u,world_picture_ ? world_picture_->real_height() : 0u,
        backbuffer_ ? backbuffer_->width() : 0u,backbuffer_ ? backbuffer_->height() : 0u,
        legacy_shadows_state(),scenery_detail_state(),want.dlss,look_fallback_ ? look_fallback_ : "",sun_own,bounce,
        (want.sun_bounce && want.bounce_lamp_strength>0.f) || want.lamps_own ? bounce_lamps_sent_ : 0u,
        headset ? 1u : 0u,rt,rt_why,features,dlss_available,dlss_why,traced,want.upscaler==UpscalerFsr ? "fsr" : "dlss",fsr_available,fsr_why);
    // The material maps: the pack's state and the textures drawn with maps (off: the dial at 0, or no light of ours yet).
    // XIris's own timing (game_time.cpp): on, or off and why (the game's own timing holds).
    const char *timing_why=game_time_.why();
    // Frame generation: on (a made frame shown last frame), waiting (made, none this frame), making, failed (its code: NVIDIA's,
    // or 0 when the presenter could not start), off.
    long between=look::PartOff; unsigned between_code=0;
    link.between_status(between,between_code);
    const char *framegen=!framegen_on(want) ? "off" : framegen_failed_ || between==look::PartFailed ? "failed" :
        framegen_made_frame_ ? "on" : between==look::PartReady || between==look::PartStalled ? "waiting" : "making";
    // ... and its frames: made a real frame last frame (0: none), and the most this card allows (0: not known yet); who makes
    // them, and whether that one can run here (no, with why; yes once it was made; else unknown).
    const bool fsr_fg=want.framegen_by==UpscalerFsr;
    const char *fg_why=fsr_fg ? fsr_fg_blocked() : framegen_dlss_why();
    const char *fg_available=*fg_why ? "no" : helper_framegen_by_==want.framegen_by && (between==look::PartReady || between==look::PartStalled) ?
        "yes" : "unknown";
    char fg[512];
    snprintf(fg,sizeof fg,"state_framegen=%s\nstate_framegen_code=0x%08X\nstate_framegen_made=%u\nstate_framegen_most=%u\n"
             "state_framegen_vrr=%d\nstate_framegen_by=%s\nstate_framegen_available=%s\nstate_framegen_why=%s\n",framegen,
             framegen_failed_ ? 0u : between_code,framegen_made_frame_,fsr_fg ? 1u : link.between_most(),
             presenter_.running() ? framegen_vrr_.follows : -1,fsr_fg ? "fsr" : "dlss",fg_available,fg_why);
    // DLSS 5 (a trial): on (made, its last evaluate taken), stalled (made, NVIDIA refused the last evaluate), making,
    // failed, off; whether it can run here (no, with why; yes once made).
    long nr=look::PartOff; unsigned nr_code=0;
    link.nr_status(nr,nr_code);
    const char *nr_why=dlss5_why();
    const char *dlss5=!want.dlss5 || headset ? "off" : *nr_why ? "failed" : nr==look::PartReady ? "on" :
        nr==look::PartStalled ? "stalled" : "making";
    char nr_text[420];
    snprintf(nr_text,sizeof nr_text,"state_dlss5=%s\nstate_dlss5_code=0x%08X\nstate_dlss5_available=%s\nstate_dlss5_why=%s\n",dlss5,nr_code,
             *nr_why ? "no" : nr==look::PartReady || nr==look::PartStalled ? "yes" : "unknown",nr_why);
    char shown[64];
    snprintf(shown,sizeof shown,"state_shown=%s\nstate_shown_fps=%.0f\n",shown_kind_,shown_fps_);
    // AMD's Ray Regeneration (path tracing with FSR, where asked for): on (made), unavailable (our own grain remover
    // instead: the helper's log says why), starting, off.
    const long regen=link.regen_state();
    const char *regen_state=!(want.traced && want.traced_regen && want.upscaler==UpscalerFsr) ? "off" : regen==look::PartReady ? "on" :
        regen==look::PartFailed ? "unavailable" : "starting";
    // A stopped helper that will not come back by itself: its file missing (back once copied there), or another version's.
    const char *helper_why=link.state()!=LookLink::Dead ? "" : link.missing() ? "missing" : link.other_version() ? "other version" : "";
    // The held time of day: why it cannot run, else whether it does.
    const char *stage_why=!environment_installed_ ? "the zone environment is not running" : environment_.staged_unavailable();
    return std::string(s)+fg+nr_text+shown+"state_helper_why="+helper_why+"\n"+"state_regen="+regen_state+"\n"+"state_materials="+(scenery_ ? scenery_->color.material_state() : std::string("off"))+"\n"+
        "state_timing="+(timing_why ? "off" : "on")+"\nstate_timing_why="+(timing_why ? timing_why : "")+"\n"+
        "state_hdr="+hdr_state()+"\n"+
        "state_smooth="+std::to_string(GameTime::routines_on())+" of "+std::to_string(GameTime::routines_present())+"\n"+
        // (what XIris takes this zone's light to be, by whose word, and how far a weather blend between the kinds is)
        "state_zone_kind="+(cave_kind_.known && cave_kind_.zone==cave_open_zone_ ? "open_fixed" :
                            cave_kind_.blending && cave_kind_.from!=cave_kind_.to ? cave_kind_.to ? "to_cave" : "to_outdoors" :
                            (cave_kind_.known ? cave_kind_.fixed : cave_share_)>0.f ? "cave" : "outdoors")+"\n"+
        "state_zone_by="+(cave_kind_.known ? "game" : "light")+"\n"+
        "state_zone_change="+std::to_string(int(cave_kind_.weight*100.f+.5f))+"\n"+
        "state_sun_stage="+(stage_why ? std::string("unavailable (")+stage_why+")" : environment_.staged_time()>=0 ? "on" : "off")+"\n"+
        // What the game itself lacks, for the panel (the zone's also on the screen): a zone it could not load, kept 5 s
        // first (a zone that loads late would start a new scene), and a game with 2 GB of address space (issue 26).
        "state_zone_notice="+(scenery_ && scenery_->registry.empty_zone_since && GetTickCount64()-scenery_->registry.empty_zone_since>=5000 ?
            "The game could not load this zone, most likely for want of memory: only characters are drawn until the game is "
            "restarted. xiris.log and XIris's README say more." : "")+"\n"+
        "state_memory_notice="+memory_notice_+"\n";
}
// what the smooth sun and moon is doing, for the options window: on; on but passing the game's value through
// (over the last 64 frames: a custom clock or the zone's fixed time); switching at the next game minute; off; or why
// it cannot run (the look off for a reason, the clock not found, the call changed).
std::string sun_smooth_state(const LookOptions &want) const {
    if (look_off_reason_) return std::string("unavailable: the look is off (")+look_off_reason_+")";
    if (!environment_installed_) return "unavailable (the zone environment is not running)";
    if (const char *why=environment_.continuous_unavailable()) return std::string("unavailable (")+why+")";
    if (environment_.continuous_pending()) return "switching at the start of the next game minute";
    if (!want.sun_smooth) return "off";
    uint32_t calls=0,passed=0;
    environment_.continuous_recent(calls,passed);
    if (passed) return "on, not substituting ("+std::to_string(passed)+" of "+std::to_string(calls)+" calls passed through)";
    return "on";
}
// This frame's light as we use it (see sun_fade_). `d`: the game's light direction, toward the ground (+y is down); `own`:
// our own light draws this frame; `keep`: the share of it that is a sun (with GI, none of a cave's fixed light); `blend`:
// a weather blend toward a cave's light (1) or toward the sun (2), or the sun by the game's marker with its light not on the
// arc (3: after a blend turned back quickly the game keeps the fixed light's way for a while), see sun_kept_ray_. Shaped
// only on the game's arc (its z exactly 0) and above the horizon; otherwise the game's.
void look_shape_sun(const D3DVECTOR &d,bool own,uint64_t epoch,float keep,int blend) {
    float fade=1.f,ray[3]{d.x,d.y,d.z};
    bool shaped=false;
    const float length=sqrtf(d.x*d.x+d.y*d.y);
    const D3DMATRIX &v=xf_[0];
    const uint64_t tick=GetTickCount64();
    if (sun_kept_epoch_!=epoch) { sun_kept_epoch_=epoch; sun_kept_=sun_kept_arc_=false; sun_up_=blend==2 ? 0.f : 1.f; sun_up_tick_=tick; }
    if (blend==3 && !sun_kept_arc_) blend=0;   // (a zone whose light was never on the arc: the game's, as always)
    if ((blend==3)!=sun_off_arc_said_) {
        sun_off_arc_said_=blend==3;
        log("native: zone light: the sun by the game's marker, its light %s at frame %llu",sun_off_arc_said_ ?
            "off the arc (the fixed light's way): our sun kept where it last was" : "no longer off the arc while settled (on it, or blending again)",
            static_cast<unsigned long long>(r_.frame));
    }
    {
        const float step=float(tick-sun_up_tick_)/2000.f,target=blend==2 ? 0.f : blend==1 ? sun_up_ : 1.f;
        sun_up_=target>sun_up_ ? (std::min)(target,sun_up_+step) : (std::max)(target,sun_up_-step);
        sun_up_tick_=tick;
    }
    if (blend) {   // (toward the sun it is sun_up_ that takes it out)
        if (sun_kept_) { memcpy(ray,sun_kept_ray_,sizeof ray); fade=sun_kept_fade_; shaped=true; }
        else fade=0.f;
        sun_along_=-1.f; sun_swinging_=false;
    } else if (own && d.z==0.f && length>0 && d.y>=0) {
        constexpr float degrees=57.2957795f;
        const float along=atan2f(d.y,d.x)*degrees,height=90.f-fabsf(along-90.f);
        // The hand-over: the game swings its light over the top to the other horizon in most of a second, and brings
        // the new light's colour up before the swing has ended. A turn of more than 0.1 degrees in one frame is that
        // swing (the light creeps under 0.01 a frame; the stepped clock's whole catch-up is 0.09), until it has settled.
        const bool follows=sun_along_>=0 && sun_along_epoch_==epoch && r_.frame-sun_along_frame_<=30;
        const float turn=follows ? fabsf(along-sun_along_) : 0.f;
        // A sped-up day (sun_run) turns the light up to 24 degrees a second, more than 0.1 a frame: there a swing is a
        // turn faster than 90 degrees a second (the hand-over's is about 180), settled under 45.
        const float swing=sun_run_dt_>0 ? 90.f*sun_run_dt_ : 0.1f,settle=sun_run_dt_>0 ? 45.f*sun_run_dt_ : 0.05f;
        const bool swinging=turn>swing || (sun_swinging_ && follows && turn>=settle);
        if (swinging!=sun_swinging_ && look_used_.sun_horizon)
            log("native: sun: the hand-over's swing %s at frame %llu (the light %.2f degrees high)",swinging ? "begins" : "has settled",
                static_cast<unsigned long long>(r_.frame),double(height));
        sun_swinging_=swinging; sun_along_=along;
        if (look_used_.sun_horizon) {   // nothing at the horizon, everything from the height up, eased between
            const float t=(std::min)(1.f,height/look_used_.sun_horizon_height);
            fade=swinging ? 0.f : t*t*(3.f-2.f*t);   // (and none of a light that is still swinging)
        }
        sun_along_frame_=r_.frame; sun_along_epoch_=epoch;
        // The path squeezed toward overhead (90 % of the game's swing) and the light never under 20 degrees high.
        float use=90.f+(along-90.f)*0.9f;
        if (90.f-fabsf(use-90.f)<20.f) use=use<90.f ? 20.f : 180.f-20.f;
        if (use!=along) { ray[0]=cosf(use/degrees)*length; ray[1]=sinf(use/degrees)*length; shaped=true; }
        const float tilted=look_tilt_now();   // (A's fork: Sun & Moon Path Tilt, or the season's: named_lights.inl)
        if (tilted!=0.f) {   // the path turned toward the south (-z): the light travels north as it comes down (below 0: north, mirrored)
            const float tilt=tilted/degrees,down=ray[1];
            ray[1]=down*cosf(tilt); ray[2]=down*sinf(tilt); shaped=true;
        }
    } else { sun_along_=-1.f; sun_swinging_=false; }
    if (!blend && cave_share_<=0.f) { memcpy(sun_kept_ray_,ray,sizeof ray); sun_kept_fade_=fade; sun_kept_=true; sun_kept_arc_=d.z==0.f; }
    fade*=(std::min)(sun_up_,keep);   // (the lesser: as the cave's light hands over, the sun comes up as fast as it goes)
    if (fade!=sun_fade_ || shaped!=sun_ray_shaped_ || memcmp(ray,sun_ray_,sizeof ray)) ++sun_shape_serial_;
    sun_fade_=fade; sun_ray_shaped_=shaped; memcpy(sun_ray_,ray,sizeof ray);
    sun_ray_view_[0]=ray[0]*v._11+ray[1]*v._21+ray[2]*v._31;
    sun_ray_view_[1]=ray[0]*v._12+ray[1]*v._22+ray[2]*v._32;
    sun_ray_view_[2]=ray[0]*v._13+ray[1]*v._23+ray[2]*v._33;
}
// the sun, right before our scenery draws: the casters to the helper (its ring hosted for RtAssets), this frame's
// light, and the two pictures cleared and handed back for our scenery to write, with our own sun light the surface
// picture as the third (null without it). False: no sun this frame.
bool look_sun_frame(const SceneRegistry &scene,const DirectX::XMFLOAT3 &eye,const ZoneLight &light,const Image &color,
                    D3D12_CPU_DESCRIPTOR_HANDLE (&targets)[4]) {
    return look_sun_frame(scene,eye,light,color.real_width(),color.real_height(),sun_targets_,targets);
}
// ... into `into`'s pictures at this size: the flat view's (sun_targets_), or in VR the left eye's (look_eyes.inl).
bool look_sun_frame(const SceneRegistry &scene,const DirectX::XMFLOAT3 &eye,const ZoneLight &light,UINT width,UINT height,
                    LookSunTargets &into,D3D12_CPU_DESCRIPTOR_HANDLE (&targets)[4]) {
    LookLink &link=r_.look_link;
    if (!look_used_.look || !look_used_.sun) {   // off: kept for an instant toggle, let go in another zone
        if (sun_assets_ && scene.epoch!=sun_epoch_) {
            sun_assets_.reset();
            if (link.scene() && link.serial()==sun_link_) InterlockedExchange64(&link.scene()->scene_epoch,-2);   // the helper's go too
            sun_targets_.release();
            eye_sun_.release();
        }
        return false;
    }
    if (link.state()!=LookLink::Ready || !link.scene()) { sun_state("waiting for the helper"); return false; }
    {
        long state; unsigned result,casters,assets;
        link.sun_status(state,result,casters,assets);
        if (state!=look::PartReady) { sun_state(state==look::PartFailed ? "unavailable in the helper" : "waiting for the helper to open the sun"); return false; }
    }
    if (sun_link_!=link.serial() || !sun_assets_) {   // a new helper: its ring is new, every asset goes again
        sun_assets_=std::make_unique<RtAssets>(*this,r_);
        sun_service_.host(link.scene(),link.pid());
        sun_link_=link.serial();
    }
    {
        static const double tick_ms=[] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1000.0/double(f.QuadPart); }();
        LARGE_INTEGER started,ended;
        QueryPerformanceCounter(&started);
        // The texture level's bias the helper takes for cut-outs: our cut-outs' own sampler, this frame's bias.
        sun_assets_->ray_textures((look_traced_wanted() || look_rt_mirrors()) && look_used_.traced_shine>0);   // (the mirror ray reads textures)
        sun_stats_=sun_assets_->publish_sun(scene,sun_service_,eye,scenery_->color.base_sampler(false,look_main_shift().bias,false));   // (rays: no anisotropy)
        QueryPerformanceCounter(&ended);
        const double ms=double(ended.QuadPart-started.QuadPart)*tick_ms;
        sun_publish_ms_+=ms; sun_publish_most_=(std::max)(sun_publish_most_,ms); ++sun_publish_frames_;
        if (sun_stats_.overflow) { sun_overflow_most_=(std::max)(sun_overflow_most_,sun_stats_.overflow); ++sun_overflow_frames_; }
        // How long a zone's start (or the sun switched on) leaves casters without their shape: until then they cast nothing.
        if (sun_stats_.missing && !sun_missing_frame_) { sun_missing_frame_=scene.frame; sun_missing_tick_=started.QuadPart; }
        else if (!sun_stats_.missing && sun_missing_frame_) {
            log("native: sun: every caster's shape sent %llu frames (%.2f s) after some first went without; %u casters",
                static_cast<unsigned long long>(scene.frame-sun_missing_frame_),double(ended.QuadPart-sun_missing_tick_)*tick_ms/1000,sun_stats_.sent);
            sun_missing_frame_=0;
        }
    }
    sun_scene_frame_=scene.frame;
    sun_epoch_=scene.epoch;
    sun_eye_=eye;
    // The point the light's grids and lamps follow: the character where the game's position reader is found, while the
    // eye is within 200 units of it (and until it is more than 250 away: no flapping at the limit; the coarsest grid
    // reaches about that far, so a cutscene's camera farther off than that is better served from the eye). Never by a
    // play camera's own distance: 40 units, the first limit here, is within reach of a camera pulled far back.
    if (!light_centre_tried_) {
        light_centre_tried_=true;
        if (!environment_.enable_position()) log("native: our light: the character's position is not available; bounce light's grids and the lamps follow the eye");
    }
    {
        const float dx=eye.x-light.position[0],dy=eye.y-light.position[1],dz=eye.z-light.position[2];
        const float limit=light_centre_player_ ? 250.0f : 200.0f;
        const bool player=light.position_ready && dx*dx+dy*dy+dz*dz<limit*limit;
        if (player!=light_centre_player_ && light_centre_said_) ++light_centre_switches_;
        light_centre_player_=player;
        light_centre_eye_far_=light.position_ready ? sqrtf(dx*dx+dy*dy+dz*dz) : -1.f;
    }
    light_centre_=light_centre_player_ ? DirectX::XMFLOAT3{light.position[0],light.position[1],light.position[2]} : eye;
    if (light_centre_player_ && !light_centre_said_) {
        light_centre_said_=true;
        log("native: our light: bounce light's grids and the lamps follow the character (at %.1f %.1f %.1f; the eye at %.1f %.1f %.1f)",
            light_centre_.x,light_centre_.y,light_centre_.z,eye.x,eye.y,eye.z);
    }
    const D3DVECTOR &d=light.light.Direction;
    if (light.light.Type!=D3DLIGHT_DIRECTIONAL || !(d.x!=0 || d.y!=0 || d.z!=0)) { sun_state("no directional light this frame"); return false; }
    sun_light_[0]=d.x; sun_light_[1]=d.y; sun_light_[2]=d.z;
    sun_light_diffuse_[0]=light.light.Diffuse.r; sun_light_diffuse_[1]=light.light.Diffuse.g; sun_light_diffuse_[2]=light.light.Diffuse.b;
    {   // the same light in the world view's space (the view our scenery is about to be drawn with), for the game's layers
        const D3DMATRIX &v=xf_[0];
        sun_light_view_[0]=d.x*v._11+d.y*v._21+d.z*v._31;
        sun_light_view_[1]=d.x*v._12+d.y*v._22+d.z*v._32;
        sun_light_view_[2]=d.x*v._13+d.y*v._23+d.z*v._33;
    }
    // Pictures the helper has not opened yet: its first (it opens them after it says it is ready, and NVIDIA's own start
    // with them takes seconds), or later ones (a new size or DLSS mode, or a part of the light opened for them at its first
    // use: seconds the first time after an update). Nothing of ours can come back before that, so the game's own light
    // stays until then: our scenery drawn for our light with no light yet was a dull picture between the two. (The casters
    // above are sent meanwhile.)
    if (!link.acknowledged(helper_tex_.generation)) {
        sun_state(sun_opened_link_!=link.serial() ? "waiting for the helper to open its first pictures" : "waiting for the helper to open new pictures");
        return false;
    }
    sun_opened_link_=link.serial();
    into.init(r_,into.slices());   // (VR's eyes: two slices)
    // Our own light needs its shaders (they fail on their own, keeping today's sun) and its surface picture.
    const bool own=look_used_.sun_own && scenery_->color.own_ready();
    // (Into the helper's shared pictures themselves: none until it has them at this size.)
    if (!into.begin(helper_tex_,width,height,r_.frame,own,own && look_used_.lamps_own!=0 && link.lamps_ready(),targets)) {
        sun_state("waiting for the helper's pictures at this size");
        return false;
    }
    const uint32_t own_state=!look_used_.sun_own ? SunOwnOff : !own ? SunOwnNoShaders : !targets[2].ptr ? SunOwnNoPicture : SunOwnOn;
    look_lamps_frame(into.lamps(r_.frame));
    sun_body_shade_=own_state==SunOwnOn ? look_used_.sun_characters_shade : 0.f;
    sun_char_ambient_off_=own_state==SunOwnOn && !look_used_.characters_ambient;
    sun_game_light_off_=own_state==SunOwnOn && !look_used_.game_light;   // (with it made ours too: the meters light them)
    if (sun_sky_epoch_!=scene.epoch) { sun_sky_epoch_=scene.epoch; sun_sky_seen_=false; }
    if (sky_rings_frame_==r_.frame && sky_ring_count_>=2) sun_sky_seen_=true;   // (the dome draws before our scenery)
    // The zone's light: the game's own word on it (a cave's fixed light, the sun and moon, or a weather blend between
    // them), or where its marker was not found, the light itself: on the game's arc or under its sky, the sun or moon.
    const bool arc=d.z==0.f;
    cave_kind_=environment_.zone_kind();
    const ZoneLightKind &kind=cave_kind_;
    const bool open_fixed=kind.known && kind.zone==cave_open_zone_,marked=kind.known && !open_fixed;
    {
        float share=marked ? kind.fixed : arc || sun_sky_seen_ ? 0.f : 1.f;
        const uint64_t tick=GetTickCount64();
        const float step=float(tick-cave_share_tick_)/2000.f;
        if (marked && kind.blending && kind.from && !kind.to && kind.weight<1.f && cave_share_epoch_==scene.epoch) share=(std::max)(share,cave_share_);
        cave_share_=!marked || cave_share_epoch_!=scene.epoch ? share :
                    share>cave_share_ ? (std::min)(share,cave_share_+step) : (std::max)(share,cave_share_-step);
        cave_share_epoch_=scene.epoch; cave_share_tick_=tick;
    }
    const bool sunlike=cave_share_<1.f,turning=marked && kind.blending && kind.from!=kind.to;
    if (const int said=open_fixed ? 14 : !kind.known ? (cave_share_>0.f ? 1 : 0) : turning ? 4+5*int(kind.to)+int(kind.weight*4.f) : 2+int(kind.to); said!=cave_said_) {
        cave_said_=said;
        const char *cave="a cave's fixed light (every spot counts as closed in)",*sun="the sun and moon";
        if (turning) log("native: zone light: the game's weather blend from %s to %s, %.0f %% done at frame %llu",kind.from ? cave : sun,
                         kind.to ? cave : sun,100.0*kind.weight,static_cast<unsigned long long>(r_.frame));
        else if (open_fixed) log("native: zone light: Al'Taieu from frame %llu: the game's marker says fixed light, but the zone is "
                                 "under the game's sky: lit as before the marker",static_cast<unsigned long long>(r_.frame));
        else log("native: zone light: %s from frame %llu (%s)",(kind.known ? kind.fixed : cave_share_)>0.f ? cave : sun,static_cast<unsigned long long>(r_.frame),
                 kind.known ? "the game's marker" : "judged by the light: the game's marker was not found");
    }
    sun_areas_=!marked && !arc && sun_sky_seen_;
    sun_all_on_=own_state==SunOwnOn && sunlike;
    sun_layer_darkness_=own_state==SunOwnOn ? look_used_.sun_darkness : 0.f;
    // (a blend still under way: toward the cave 1, toward the sun 2; 3: the sun by the marker, its light off the arc)
    const int blend=turning && kind.weight<1.f ? kind.to ? 1 : 2 : marked && kind.fixed<=0.f && !arc ? 3 : 0;
    look_shape_sun(d,own_state==SunOwnOn,scene.epoch,look_used_.bounce_ours ? 1.f-cave_share_ : 1.f,blend);
    {   // darker nights: outdoors (the game's word, or the zone's light on the arc), with our own light; lamps keep theirs
        const auto &arc=environment_.celestial_frame();
        // (A's fork: a zone with a fixed time, as Escha Zi'Tah's 10:00, keeps it: the game's light there never moves)
        if (arc.calls && arc.used>=0) night_clock_=arc.fixed>=0 ? arc.fixed : arc.used;
        const float dark=(marked || d.z==0.f) && own_state==SunOwnOn && night_clock_>=0 ?
            look_used_.night*look_night_share(float(night_clock_%5184000)/3600.f)*(1.f-cave_share_) : 0.f;
        night_ambient_=1.f-0.75f*dark; night_moon_=1.f-0.35f*dark;
        if ((marked || d.z==0.f) && own_state==SunOwnOn && night_clock_>=0)   // (A's fork: the moon's phase, named_lights.inl)
            night_moon_*=look_moon_gain(float(night_clock_%5184000)/3600.f);
        // A's fork: once each game hour, what the night is (for "why so dark / where's the moon")
        if (night_clock_>=0 && night_clock_%5184000/216000!=night_said_hour_) {
            night_said_hour_=int(night_clock_%5184000/216000);
            float moon=-1; uint32_t weekday=0; if (!look_sky(moon,weekday)) moon=-1;
            log("native: night: %02d:00 dark %.2f ambient %.2f moon light %.2f (phase gain %.2f, moon %.0f%%) sun fade %.2f tilt %.1f "
                "cave %.2f marked %d arc %d own %d",night_said_hour_,dark,night_ambient_,night_moon_,
                look_moon_gain(float(night_clock_%5184000)/3600.f),moon,sun_fade_,look_tilt_now(),cave_share_,int(marked),int(d.z==0.f),
                int(own_state==SunOwnOn));
        }
    }
    sun_celestial_=sunlike;
    // Without GI, a cave's light is kept as the game draws it from halfway through a blend toward it, and through all of a
    // blend back to the sun (which comes up at its end); with GI, the meters' fill takes it over smoothly.
    sun_fixed_kept_=own_state==SunOwnOn && !look_used_.bounce_ours && (cave_share_>=0.5f || blend==2);
    if (sun_fixed_kept_!=sun_fixed_said_) {
        sun_fixed_said_=sun_fixed_kept_;
        log("native: zone light: %s from frame %llu",sun_fixed_kept_ ? "a cave's fixed light, without GI: kept as the game draws it at Cave "
            "Brightness (not traced), lamps and torches ours" : "traced (the sun and moon, or GI's meters carry a cave's light)",static_cast<unsigned long long>(r_.frame));
    }
    look_bounce_frame(scene,light,own_state==SunOwnOn,sunlike);
    if (sun_areas_ && own_state==SunOwnOn && !sun_areas_said_) {
        sun_areas_said_=true;
        log("native: sun: this zone's fixed light is under the game's own sky: traced as its sun, each area's own light its share, from frame %llu",
            static_cast<unsigned long long>(r_.frame));
    } else if (!sun_areas_) sun_areas_said_=false;
    if (own_state!=sun_own_state_) {   // one line at each change
        sun_own_state_=own_state;
        static const char *said[]{"off","on","unavailable (its shaders failed; today's sun)","unavailable (its surface picture could not be made; today's sun)"};
        log("native: sun: our own sun light %s from frame %llu",said[own_state],static_cast<unsigned long long>(r_.frame));
    }
    sun_light_frame_=r_.frame;
    if (r_.frame>=sun_logged_frame_+600) {   // every 600 frames: what was sent, the light, what the helper has and traced
        sun_logged_frame_=r_.frame;
        long state; unsigned result,casters,assets;
        link.sun_status(state,result,casters,assets);
        uint64_t now[3],since[3];   // passes, rays, candidates: the helper's running totals, then since the last line
        link.sun_rays(now[0],now[1],now[2]);
        if (sun_rays_link_!=link.serial()) { sun_rays_link_=link.serial(); memset(sun_rays_seen_,0,sizeof sun_rays_seen_); }   // a new helper counts from 0
        for (unsigned i=0;i<3;++i) { since[i]=now[i]-sun_rays_seen_[i]; sun_rays_seen_[i]=now[i]; }
        const RtAssets::SunStats &s=sun_stats_;
        const long failures=InterlockedCompareExchange(&link.scene()->asset_failures,0,0);   // shapes it could not open or build (each try)
        log("native: sun: frame %llu: %u casters sent (scene frame %llu): %u opaque, %u cut-outs admitted and %u of them sent, %u left out "
            "over the limit (at most %u, in %u of the %u frames since the last line), %u without their shape yet, %u cut-out models "
            "waiting for their textures, %u models whose shape could not be sent; choosing them took %.3f ms on average, %.3f ms at "
            "most; light (%.3f %.3f %.3f), the helper traces %u with %u shapes built (%ld failed so far), %llu frames traced so far; "
            "%.0f rays a pass, %.2f cut-out candidates a ray",static_cast<unsigned long long>(r_.frame),s.sent,
            static_cast<unsigned long long>(scene.frame),s.opaque,s.cutouts,s.sent_cutouts,s.overflow,sun_overflow_most_,
            sun_overflow_frames_,sun_publish_frames_,s.missing,s.waiting,s.refused,
            sun_publish_frames_ ? sun_publish_ms_/sun_publish_frames_ : 0.0,sun_publish_most_,d.x,d.y,d.z,casters,assets,failures,
            static_cast<unsigned long long>(sun_frames_),since[0] ? double(since[1])/double(since[0]) : 0.0,
            since[1] ? double(since[2])/double(since[1]) : 0.0);
        sun_publish_ms_=sun_publish_most_=0; sun_publish_frames_=sun_overflow_most_=sun_overflow_frames_=0;
        if (look_used_.sun)   // what took its share since the last line
            log("native: sun: characters: %llu lit character draws took their sun share since the last line (%llu of them the "
                "game's own); more into the world picture were drawn as before: %llu after the cut, %llu without the sun's "
                "pictures (none that frame, another size or no depth)",
                static_cast<unsigned long long>(sun_body_draws_[SunDrawShare]),static_cast<unsigned long long>(sun_body_stock_draws_),
                static_cast<unsigned long long>(sun_body_draws_[SunDrawLate]),static_cast<unsigned long long>(sun_body_draws_[SunDrawMissed]));
        if (body_copy_misses_ || body_copy_most_>0.f || body_zone_dim_)   // our bodies' lights against the zone light's (sun_bodies.hpp)
            log("native: sun: characters' copies: %.2f to %.2f of the zone light's brightness; %llu of our bodies' draws had none "
                "(%s): %llu of them a light in its direction at %.2f to %.2f of its brightness, the rest's nearest light %.2f degrees "
                "off at %.2f of it; at most %u lights in such a draw; %llu more drawn while the zone light was too dim to compare "
                "with (none looked for)",
                body_copy_most_>0.f ? body_copy_least_ : 0.f,body_copy_most_,static_cast<unsigned long long>(body_copy_misses_),
                sun_all_on_ ? "ours added" : "the game's light kept",static_cast<unsigned long long>(body_miss_near_),
                body_miss_near_ ? body_miss_least_ : 0.f,body_miss_most_,body_miss_off_<360.f ? body_miss_off_ : 0.f,body_miss_share_,
                body_miss_lights_,static_cast<unsigned long long>(body_zone_dim_));
        body_copy_least_=body_miss_least_=FLT_MAX; body_copy_most_=body_miss_most_=body_miss_share_=0.f; body_miss_off_=360.f;
        body_copy_misses_=body_miss_near_=body_zone_dim_=0; body_miss_lights_=0;
        if (look_used_.sun_bounce && sun_assets_)   // bounce light: what it is doing, its light, the surface colours it bounces off
        {
            log("native: bounce light: %s; the sun or moon (%.3f %.3f %.3f), the sky (%.3f %.3f %.3f); the finest grid's first cell "
                "(%d %d %d) at %.2f units; %u surfaces sent with their texture's colour in this zone, %u of them black, %u mid grey",bounce_why_,
                bounce_sun_[0],bounce_sun_[1],bounce_sun_[2],bounce_sky_[0],bounce_sky_[1],bounce_sky_[2],bounce_first_[0][0],
                bounce_first_[0][1],bounce_first_[0][2],bounce_spacing_,sun_assets_->colour_stats()[0],sun_assets_->colour_stats()[1],
                sun_assets_->colour_stats()[2]);
            // Does the light follow the camera? Its centre, and what it did since the last line.
            log("native: our light: centred on the %s (the eye %.1f units from the character); since the last line the centre changed "
                "%u times and the finest grid moved %u cells; %u lamps and torches sent, %u of them dimmed by the game for the camera's "
                "distance now (taken at their own strength)",light_centre_player_ ? "character" : "eye",light_centre_eye_far_,
                light_centre_switches_,bounce_cells_moved_,frame_lamp_count_,frame_lamps_dimmed_);
            if (look_used_.lamps_all) {   // every lamp in view: the most in range in a frame, and whether all of them were lit
                log("native: every lamp in view: since the last line at most %u lamps in view (their light within %.0f units of the "
                    "character), %u lit then; %u frames had more in view than were lit (the limit is %u)",lamps_in_range_most_,
                    kLampsRange,lamps_lit_then_,lamps_over_frames_,look::max_lamps);
                lamps_in_range_most_=lamps_lit_then_=lamps_over_frames_=0;
            }
            if (lamp_kinds_least_[0]!=UINT32_MAX)
                log("native: our lamps: since the last line, in a frame %u to %u lamps came at their own strength from the lamp registry, %u to %u "
                    "at their own strength as last read (the game did not run their program that frame), %u to %u as the game hands them "
                    "(no record of their own yet); a lamp changed between these %u times; from one frame to the next a lamp's strength "
                    "stepped by at most %.1f %% and its reach by %.1f %%",lamp_kinds_least_[0],lamp_kinds_most_[0],lamp_kinds_least_[1],
                    lamp_kinds_most_[1],lamp_kinds_least_[2],lamp_kinds_most_[2],lamp_kind_changes_,100.f*lamp_step_most_[0],100.f*lamp_step_most_[1]);
            for (unsigned k=0;k<3;++k) { lamp_kinds_least_[k]=UINT32_MAX; lamp_kinds_most_[k]=0; }
            lamp_kind_changes_=0; lamp_step_most_[0]=lamp_step_most_[1]=0;
            if (scenery_ && scenery_->registry.lamps && look_used_.lamps_own) {
                const auto *lamps=scenery_->registry.lamps;
                if (!lamps->flames_confirmed())
                    log("native: lamps you see: not in use here (%u of this zone's lights read as the layout expects, %u do not; three "
                        "are needed, and no fewer than those that do not): the game's lamp lights stay where the game has them",
                        lamps->flames_checked(),lamps->flames_odd());
                else if (lamps_moved_least_!=UINT32_MAX)
                    log("native: lamps you see: %u placed pictures in %u scenery data files (%u of them read whole; %u more flames recalled from "
                        "earlier sessions), of %u kinds, %u of them a "
                        "light source's (stood by point lights; the layout confirmed by %u lights, %u read otherwise); since the last line, in a "
                        "frame %u to %u of the game's lights were lit from their lamp's flame and %u to %u lamps without a light were given one",
                        lamp_flames_known_,lamps->files(),lamps->files_whole(),lamps->flames_recalled(),lamp_flame_kinds_,lamp_flame_lamp_kinds_,lamps->flames_checked(),
                        lamps->flames_odd(),lamps_moved_least_,lamps_moved_most_,lamps_added_least_,lamps_added_most_);
            }
            if (flame_lamps_least_!=UINT32_MAX) {
                size_t drawn=0,sized=0;
                for (const auto &[id,d]:flame_drawn_) { ++drawn; sized+=d.size>0; }
                log("native: lamps you see: flame-first (a trial): %zu lamps of the whole game's list here; since the last line, in a frame %u to %u "
                    "of them were lit at their flame, at most %u with the game's own light moved there; the game has drawn %zu of their "
                    "pictures in this zone, %zu with a size read from the draw; at most %u pictures in view were run and not drawn (off)",
                    flame_lamps_.size(),flame_lamps_least_,flame_lamps_most_,flame_lamps_took_most_,drawn,sized,flame_off_most_);
                flame_lamps_least_=UINT32_MAX; flame_lamps_most_=flame_lamps_took_most_=flame_off_most_=0;
            }
            if (piece_lamps_runs_) log("native: lamps you see: %zu lamps the game leaves dark on copies of a lamp's model have a light; worked out %u "
                "times since the last line, the slowest in %.2f ms",piece_lamps_.size(),piece_lamps_runs_,piece_lamps_most_ms_);
            if (flame_copy_sources_) log("native: lamps you see: the game's flame drawn in dark copies of lanterns %llu times since the last line "
                "(%.1f a frame), from %llu draws of their lit copies' pictures; %llu of those draws not copied (on the screen already, or a shader's), "
                "%llu copies left out as out of the camera's view; %llu draws whose card the game pushed out copied from it put back, %llu not copied",
                static_cast<unsigned long long>(flame_copy_draws_),double(flame_copy_draws_)/600,static_cast<unsigned long long>(flame_copy_sources_),
                static_cast<unsigned long long>(flame_copy_unmoved_),static_cast<unsigned long long>(flame_copy_unseen_),
                static_cast<unsigned long long>(flame_copy_put_back_),static_cast<unsigned long long>(flame_copy_pushed_));
            piece_lamps_runs_=0; piece_lamps_most_ms_=0; flame_copy_draws_=flame_copy_sources_=flame_copy_unmoved_=flame_copy_unseen_=0;
            flame_copy_put_back_=flame_copy_pushed_=0;
            lamps_moved_least_=lamps_added_least_=UINT32_MAX; lamps_moved_most_=lamps_added_most_=0;
            lamp_list_due_=look_used_.lamps_balls!=0;
            light_centre_switches_=bounce_cells_moved_=0;
        }
        if (sun_own_state_==SunOwnOn && look_used_.sun_own)   // the game's sun-lit scenery layers that took their share since the last line
            log("native: sun: layers: %llu of the game's sun-lit scenery layer draws took their sun share since the last line; %llu more "
                "draws of their kind had no light that is the zone light's copy and kept the game's light (the nearest directional "
                "light among them: %.2f degrees off the zone light's direction, %.2f of its brightness)",
                static_cast<unsigned long long>(sun_layer_draws_),static_cast<unsigned long long>(sun_layer_misses_),
                sun_layer_misses_ && sun_layer_miss_off_<360.f ? sun_layer_miss_off_ : 0.f,sun_layer_misses_ ? sun_layer_miss_share_ : 0.f);
        if (layers_hidden_) { log("native: sun: layers: %llu of the game's layer draws not drawn since the last line (outside shadow maps)", static_cast<unsigned long long>(layers_hidden_)); layers_hidden_=0; }
        if (scenery_ && (scenery_->registry.view_lists_missed[0] || scenery_->registry.view_lists_missed[1] || scenery_->registry.view_lists_missed[2])) {
            auto &missed=scenery_->registry.view_lists_missed;
            log("native: camera lists: %llu lookups since the last line found none at the eye: %llu took the game's own list, "
                "%llu the last one found, %llu went without (every piece drawn and traced)",
                static_cast<unsigned long long>(missed[0]+missed[1]+missed[2]),static_cast<unsigned long long>(missed[0]),
                static_cast<unsigned long long>(missed[1]),static_cast<unsigned long long>(missed[2]));
            missed[0]=missed[1]=missed[2]=0;
        }
        if (lamps_marked_ && scenery_) {   // characters, trees and fences in our own lamp light, since the last line
            DirectX::XMFLOAT3 at{};
            const unsigned cut=scenery_->color.take_cut_lamps(at);
            log("native: own lamps: characters' game lamps since the last line: %llu left out (ours light them), %llu kept (not among "
                "the %u sent); %u draws of trees and fences left lamps of ours out (one stands at %.1f %.1f %.1f)",
                static_cast<unsigned long long>(lamp_ff_out_),static_cast<unsigned long long>(lamp_ff_kept_),frame_lamp_count_,cut,at.x,at.y,at.z);
        }
        if (sun_all_on_)   // characters under our own light: the game's stand-in lights left out since the last line
            log("native: sun: characters' game lights left out since the last line: %llu covered lights (straight down), %llu "
                "others (lamps turned into directional lights, copies caught mid-swing; the last left out: toward %.3f %.3f %.3f, "
                "colour %.2f %.2f %.2f); %llu directional lights that are no copy were kept (the last: toward %.3f %.3f %.3f, colour "
                "%.2f %.2f %.2f)",
                static_cast<unsigned long long>(body_roof_out_),static_cast<unsigned long long>(body_other_out_),
                body_out_sample_[0],body_out_sample_[1],body_out_sample_[2],body_out_sample_[3],body_out_sample_[4],body_out_sample_[5],
                static_cast<unsigned long long>(body_kept_),body_kept_sample_[0],body_kept_sample_[1],body_kept_sample_[2],
                body_kept_sample_[3],body_kept_sample_[4],body_kept_sample_[5]);
        body_roof_out_=body_other_out_=body_kept_=0;
        lamp_ff_out_=lamp_ff_kept_=0;
        memset(sun_body_draws_,0,sizeof sun_body_draws_); sun_body_stock_draws_=0; sun_layer_draws_=0;
        sun_layer_misses_=0; sun_layer_miss_off_=360.f; sun_layer_miss_share_=0.f;
        if (look_used_.sun) {   // what cast since the last line, what was left out and why, the helper's builds
            const SunBodyPool::Stats &b=sun_body_pool_.stats();
            const SunBodyLedger::Stats &l=sun_body_pool_.ledger();
            uint64_t builds=0,rays=0; double total=0,most=0; unsigned bodies=0,triangles=0;
            link.body_stats(builds,total,most,rays,bodies,triangles);
            if (sun_bodies_link_!=link.serial()) { sun_bodies_link_=link.serial(); sun_bodies_seen_=0; sun_bodies_ms_=0; sun_bodies_rays_=0; }
            const uint64_t built=builds-sun_bodies_seen_;
            log("native: sun: characters cast: %.1f bodies a frame over %llu frames; left out: %llu over the cap of %u, %llu drawn "
                "by the game itself (stale parts), %llu skinned again after their draw, %llu without a triangle list, %llu waiting "
                "for theirs, %llu with no room in the pool; %llu new triangle lists (%llu triangles), %llu pose copies (%.1f MB), "
                "%llu bodies' blocks given up for nearer ones; the pool %.1f of %u MB in use, %zu bodies' records; %.3f ms a frame "
                "on the render thread on average, %.3f ms at most; the helper: %llu builds, %.3f ms of GPU time each on average "
                "(%.3f ms the longest so far), %llu bodies' rays, the last build %u bodies and %u triangles",
                b.frames ? double(l.cast)/double(b.frames) : 0.0,static_cast<unsigned long long>(b.frames),
                static_cast<unsigned long long>(l.left[SunBodyLedger::LeftCap]),kSunBodyCap,
                static_cast<unsigned long long>(b.stale),static_cast<unsigned long long>(b.reposed),
                static_cast<unsigned long long>(l.left[SunBodyLedger::LeftNoList]),static_cast<unsigned long long>(l.left[SunBodyLedger::LeftWaiting]),
                static_cast<unsigned long long>(l.left[SunBodyLedger::LeftFull]),static_cast<unsigned long long>(l.lists),
                static_cast<unsigned long long>(b.list_triangles),static_cast<unsigned long long>(l.copies),double(l.copied_bytes)/1048576.0,
                static_cast<unsigned long long>(l.evicted),double(sun_body_pool_.used())/1048576.0,kSunBodyPoolBytes>>20,
                sun_body_pool_.records(),b.frames ? b.ms/double(b.frames) : 0.0,b.most_ms,
                static_cast<unsigned long long>(built),built ? (total-sun_bodies_ms_)/double(built) : 0.0,most,
                static_cast<unsigned long long>(rays-sun_bodies_rays_),bodies,triangles);
            sun_bodies_seen_=builds; sun_bodies_ms_=total; sun_bodies_rays_=rays;
            sun_body_pool_.reset_stats();
        }
    }
    return true;
}
void helper_teardown() {   // after the renderer's wait_idle
    // (Started ahead and never wanted, with no logged-in character to say so: not started ahead next time.)
    if (helper_ahead_ && !helper_wanted_once_ && write_helper_start_note(helper_note_file(),{})) helper_note_={};
    if (helper_frames_) log("native: look helper: %llu frames wanted it, %llu handed off",static_cast<unsigned long long>(helper_frames_),
        static_cast<unsigned long long>(helper_handoffs_));
    helper_drop();
    sun_body_pool_.release(r_);
    sun_assets_.reset();
    sun_service_.host(nullptr,0);
    sun_link_=0;
    sun_targets_.release();
    bounce_release();
    r_.look_link.stop();
}
