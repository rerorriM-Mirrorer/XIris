// the world picture out to the 64-bit look
// helper and its result back, every frame, at Stage 1's cut, before the names and the interface go over it. The helper's
// job at Stage 4 is a plain copy (or the copy with a marked corner), so the round trip is seen and measured before DLSS.
// Included inside Device after look_frame.inl. Off (the default) runs nothing here beyond a flag test; a frame the gate
// refuses takes Stage 1's path. The link itself (start, gate, hand-off, the rescuing wait) is look_link.cpp.
LookLink::Textures helper_tex_;                 // the current generation's shared textures
uint32_t helper_traced_key_=0;                  // ... and what they were published with for path tracing (Generation::before's bits)
D3D12_RESOURCE_STATES helper_result_state_=D3D12_RESOURCE_STATE_COMMON;
UINT helper_result_srv_=UINT_MAX;
// Frame generation's check (ViewBetween, flat): the generation carries `between` (Generation::before's bit 8), its view,
// and this frame's window pass shows it in the result's place (the helper made it this frame).
D3D12_RESOURCE_STATES helper_between_state_=D3D12_RESOURCE_STATE_COMMON;
UINT helper_between_srv_=UINT_MAX;
bool helper_between_shown_=false;
bool helper_between_made_=false;   // the helper made this frame's `between` (the check view or frame generation shows it)
long helper_between_logged_=look::PartOff;
// Frame generation (LookOptions::framegen, flat): the screen is the presenter's while it is on (frame_presenter.hpp); each
// frame's real picture and the made one finished for the screen, two pairs (one being shown while the next is drawn).
FramePresenter presenter_;
Microsoft::WRL::ComPtr<IDirect3DTexture8> framegen_real_[FramePresenter::kSlots], framegen_made_[FramePresenter::kSlots][look::max_between];
bool framegen_failed_=false;        // the presenter could not start: not tried again until the setting changes
unsigned framegen_made_frame_=0;    // the made frames the last frame showed (the limit holds the game at 1 / (this + 1) then)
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
bool helper_rearm_=false;                       // a new try asked for after a failure
unsigned helper_auto_tries_=0;                  // new tries made unasked since the last one asked for (three at most)
ULONGLONG helper_dead_since_=0;                 // when the helper was first seen stopped (GetTickCount64; 0: it is not)
bool helper_handed_=false;                      // this frame's window pass reads the helper's result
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
// arc gives the light): its colour times sun_fade_ (the horizon fade), toward sun_ray_ (the game's direction, or
// the crawl's try-outs'; sun_ray_view_ in the world view's space, sun_ray_shaped_ when it is not the game's).
// sun_light_ and its colour stay the game's: a character's copy of the sun is recognised against them.
float sun_fade_=1.f,sun_ray_[3]{},sun_ray_view_[3]{};
// Darker nights (look_settings.hpp's night): this frame's factors on the outdoor ambient light and on the sun's or moon's
// (1: as the game has them), and the arc's last clock (3600 ticks a game minute; -1 before the first).
float night_ambient_=1.f,night_moon_=1.f; int night_clock_=-1;
bool sun_ray_shaped_=false;
uint32_t sun_shape_serial_=0;    // counts every change of the three, for the constants built from them
// The try-out "waiting while you stand still": the light's place along its path as we use it (degrees: 0 and 180 at the
// horizons, 90 overhead; below 0: none yet), and the camera it was last moved for.
float sun_held_=-1.f;
uint64_t sun_held_frame_=0,sun_held_epoch_=0;
// The game's light along its path last frame (below 0: none), and whether it is in the hand-over's swing.
float sun_along_=-1.f;
bool sun_swinging_=false;
float sun_held_eye_[3]{},sun_held_forward_[3]{};
RtAssets::SunStats sun_stats_{};   // what was sent to the helper this frame
double sun_publish_ms_=0, sun_publish_most_=0;   // the time choosing them took since the last log line: total, the most
unsigned sun_publish_frames_=0;
unsigned sun_overflow_most_=0, sun_overflow_frames_=0;   // since the last log line: the most cut-outs left out, the frames that left any out
uint64_t sun_missing_frame_=0; LONGLONG sun_missing_tick_=0;   // the frame (and time) casters first went without their shape, 0: none since
uint64_t sun_rays_seen_[3]{}, sun_rays_link_=0;   // the helper's sun passes, rays and cut-out candidates at the last log line
uint64_t sun_scene_frame_=0;   // the scene frame they were sent for (the helper traces each picture with its own)
uint64_t sun_link_=0;          // the link (helper) the transport serves: a new one starts it afresh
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
DirectX::XMFLOAT3 frame_lamp_points_[look::max_lamps]{};   // (where the GAME has each one: its own lighting leaves them out by this)
LampPoints frame_lamp_lookup_;                             // (the same points, for the draws' question: own_lamp, sun_lamp_points)
// Since the last 600-frame line: the most lamps within range in a frame, and the frames that had more than were lit.
uint32_t lamps_in_range_most_=0,lamps_lit_then_=0,lamps_over_frames_=0;
// Each of them: 0 the game's light where the game has it, 1 the game's light lit from the lamp you see (lamps_place),
// 2 a light of our own for a lamp the game gave none (lamps_add). And the lamps' flames behind those two rules:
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
bool sun_celestial_=false;       // this frame's zone light is the sun or moon (its direction's z exactly 0: the game's arc),
                                 // or a fixed light under the game's own sky (sun_sky_seen_): ours to trace either way
// A fixed light under an open sky (Al'Taieu: its zone file's light, with the game's sky dome drawn): every piece's own
// directional light is taken as that sun's share (its area's colour kept, shadowed along the zone's light). Caves and
// indoor zones draw no dome. Latched for the zone (scene epoch), so a hitch's frame without the dome changes nothing.
bool sun_areas_=false,sun_sky_seen_=false,sun_areas_said_=false;
uint64_t sun_sky_epoch_=UINT64_MAX;
// ... and where it is not (a cave's, an indoor zone's fixed light), with "lamps indoors" on and our own light in use: that
// light is kept as the game draws it. Our scenery, trees and the game's lit layers do not take it as our sun, nor do
// characters (they keep the game's light there, its lamps' too); our lamps light the rest. One log line at each change.
bool sun_fixed_kept_=false,sun_fixed_said_=false;
// A character's draw under our own light on everything (prepare; device.cpp): which of its game lights that are no copy
// of the zone's are left out: bit 0 the covered light (straight down), bit 1 any other directional light (a lamp's, a
// copy caught mid-swing); and what the bound constants were built with. Counted for the 600-frame line.
uint32_t ff_body_rule_bound_=0;
uint64_t body_roof_out_=0,body_other_out_=0,body_kept_=0;
float body_out_sample_[6]{},body_kept_sample_[6]{};   // the last one left out, and kept: direction (world), colour
LARGE_INTEGER lamp_eased_at_{};   // when the lamps' power was last eased (look_lamps_frame)
bool sun_draw_lamps_=false;      // prepare: this character draw writes the lamp surface as a fourth target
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
    if (state!=look::PartReady || !link.bounce_light() || !link.bounce_reach()) {
        bounce_state(state==look::PartFailed || !link.bounce_light() ? "unavailable in the helper (xiris-helper.log says why)" : "waiting for the helper");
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
    // The try-out in a zone without a sun or moon: its fixed light is no sun for the meters and there is no sky over
    // it; lamps and torches alone light them.
    if (!celestial) for (unsigned i=0;i<3;++i) bounce_sun_[i]=bounce_sky_[i]=0.f;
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
        const bool closed=look_used_.lamps_enclosed && !(look_used_.lamps_indoors && !celestial);
        b.closed_edge=closed ? closed_edge : 0.f; b.closed_light=look_used_.lamps_indoor_light;
        // Its check view: violet where no sky is seen, by the rule's edge or, with the game's own light made ours, the
        // edge at which that light (Indoor Ambient Fill) fades out.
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
    slot.bounce_back=look_used_.bounce_back; slot.bounce_colour=look_used_.bounce_colour; slot.bounce_speed=look_used_.bounce_speed;
    // The game's own light made ours: how much of each piece's game light a closed-in surface takes, and the share of
    // open sky round it at which it takes none.
    slot.bounce_fill=look_used_.bounce_ours ? look_used_.bounce_fill : 0.f; slot.bounce_fill_edge=look_fill_edge();
    slot.bounce_view=look_used_.view==ViewBounceMeters ? uint32_t(look::BounceViewMeters) : look_used_.view==ViewBounceRays ? uint32_t(look::BounceViewRays) :
                     look_used_.view==ViewTruth ? uint32_t(look::BounceViewTrue) : 0u;
    slot.lamp_gain=look_used_.bounce_lamps ? look_used_.bounce_lamp_strength : 0.f;   // lamps and torches in the meters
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
D3DMATRIX glow_view_{};                       // this frame's main camera (look_glow_view)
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
    glow_view_=xf_[0]; glow_view_frame_=r_.frame;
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
    // Turned toward the character on the level, then leant back 20 degrees (its top away from the viewer), as the game's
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
    lamps_marked_=own && look_used_.lamps_marked!=0 && scenery_ && scenery_->color.cut_ready();
    if ((own || (look_used_.sun_bounce && look_used_.bounce_lamps)) && scenery_) {
        if (bounce_lamp_epoch_!=sun_epoch_) {
            bounce_lamp_power_.clear(); lamp_kept_.clear(); lamp_kind_.clear(); lamp_last_.clear(); added_lamp_power_.clear(); added_at_once_.clear(); crystal_npc_power_.clear();
            zone_lights_.clear(); lamp_kinds_.clear(); flame_by_.clear(); lights_with_flame_.clear(); added_lamps_.clear(); lamp_pairing_version_=UINT32_MAX;
            kind_gain_.clear();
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
        // (native.rt_lamp_keep = 0: the behaviour before, for a before-and-after test.)
        static const bool keep=cfg_int("native.rt_lamp_keep",1)!=0;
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
            else if (const auto kept=lamp_kept_.find(key); keep && kept!=lamp_kept_.end()) { kind=2; own_strength=kept->second; }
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
            } else if (const auto kept=lamp_kept_.find(key); keep && kept!=lamp_kept_.end()) own_strength=kept->second;
            else continue;
            take(key,own_strength);
        }
        for (unsigned k=0;k<3;++k) { lamp_kinds_least_[k]=(std::min)(lamp_kinds_least_[k],kinds[k]); lamp_kinds_most_[k]=(std::max)(lamp_kinds_most_[k],kinds[k]); }
        // The lamps you can see, with lamps as our own lights. The game's
        // data names every lamp's flame and glow (the lamp registry's flames: the placed pictures of the zone's scenery
        // data files, read whole when a file is loaded), and the game's authors hung each lamp's light a unit or two
        // under its flame, or gave the lamp none. A KIND of picture (what it shows, sheet or flat) is a light source's
        // once one of its flames stands within 2.5 units of a point light in this zone. Flames within 2 units of each
        // other are one lamp (a lantern's flame and its halo).
        //   lamps_place: a scenery light of the game's with such a flame within 2.5 units is lit from the flame's place
        //     (a sheet before a flat picture, then the nearer).
        //   lamps_add: a lamp none of whose flames stands by a scenery light gets the light of its nearest lit twin (the
        //     nearest scenery light that stands by a flame, at its own strength as last read, so it is dark by day when
        //     its twin is); one the server switches, once the game has shown it lit.
        // The zone's lights and what follows from them are kept from frame to frame: the registry is without its lights
        // for a frame or more whenever the game swaps a part of a town (its records start anew), and lamps must not blink.
        uint32_t moved=0,added=0;
        auto *registry=scenery_->registry.lamps;
        if (own && (look_used_.lamps_place || look_used_.lamps_add) && registry && registry->flames_confirmed()) {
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
            static uint32_t single_was=UINT32_MAX;
            // Which glowing things are lamps (lamps_plants, lamps_crystals, lamps_windows): a flame painted
            // as one whose switch is off is not a light source's, gives no light of ours and takes none of the game's.
            const uint32_t glows=(look_used_.lamps_plants ? 1u : 0u)|(look_used_.lamps_crystals ? 2u : 0u)|(look_used_.lamps_windows ? 4u : 0u);
            const auto lights_up=[glows](const LampFlame &f) {
                return f.glow==GlowPlant ? (glows&1)!=0 : f.glow==GlowCrystal ? (glows&2)!=0 : f.glow==GlowWindow ? (glows&4)!=0 : true;
            };
            static uint32_t glows_was=UINT32_MAX;
            const bool single_changed=single_was!=look_used_.lamps_single || glows_was!=glows;
            single_was=look_used_.lamps_single;
            if (glows_was!=glows) lamp_kinds_.clear();   // (a kind once a light source's stays one: not across this switch)
            glows_was=glows;
            if (new_light || single_changed || lamp_pairing_version_!=registry->flames_version() || flame_by_.size()!=flames.size() ||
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
                // One light a lamp (lamps_single): a lamp with a scenery light of the game's within 4 units of its flame
                // has its own light, hung farther than the 2.5 units that light it from the flame; it gets no second one.
                // A light another lamp's flame took is that lamp's, not this one's (Port Jeuno's airship arches: the lamp
                // above the arch outside took its light, 4.2 units from the lamp in the arch, which went dark).
                constexpr float kOwnNear=4.f*4.f;
                if (look_used_.lamps_single) added_lamps_.erase(std::remove_if(added_lamps_.begin(),added_lamps_.end(),[&](const AddedLamp &a) {
                    for (const auto &[key,z]:zone_lights_) if (z.scenery && d2(z.at,flames[a.flame].at)<=kOwnNear &&
                        (z.flame<0 || size_t(z.flame)>=n || d2(flames[size_t(z.flame)].at,flames[a.flame].at)<=kSame)) return true;
                    return false;
                }),added_lamps_.end());
                // Glowing crystals (lamps_crystals) whose kind has no light of the game's by any of them, so no twin to
                // borrow from: one light each (a crystal's pictures within 2 units are one crystal).
                crystal_lamps_.clear();
                if (glows&2) for (size_t i=0;i<n;++i) {
                    if (flames[i].glow!=GlowCrystal || (flame_by_[i]&4)) continue;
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
            if (look_used_.lamps_place) for (Near &e:nearest) for (const LampLight *z:lights_with_flame_) if (d2(z->at,e.point)<=kMoved) {
                const DirectX::XMFLOAT3 &at=flames[size_t(z->flame)].at;
                e.lamp.at[0]=at.x; e.lamp.at[1]=at.y; e.lamp.at[2]=at.z;
                e.kind=1; ++moved;
                break;
            }
            if (look_used_.lamps_add) for (const AddedLamp &a:added_lamps_) {
                const LampFlame &f=flames[a.flame];
                if (f.switched && !f.ran) continue;   // (one the server switches, not seen lit since the zone was entered)
                const auto twin=zone_lights_.find(a.twin);
                if (twin==zone_lights_.end() || !twin->second.lit) continue;
                const LampLight &t=twin->second;
                // The twin's light at full strength, times its schedule's share now: its kind's newest reading (its own may
                // be as old as the last time the game ran it), 1 for a light with no schedule.
                const auto share=[&](uint64_t kind,float fallback) { const auto g=kind_gain_.find(kind); return g!=kind_gain_.end() ? g->second : fallback; };
                const float twin_share=t.always ? 1.f : t.flame>=0 && size_t(t.flame)<flames.size() ? share(kind_of(flames[size_t(t.flame)]),t.gain) : t.gain;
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
                nearest.push_back({0.f,{{f.at.x,f.at.y,f.at.z},reach,{colour[0]*power,colour[1]*power,colour[2]*power},0.f},f.at,2});
                ++added;
            }
            // A crystal's own light: pale blue, always on, a little weaker and shorter than a street torch's (reach 10,
            // power 7). shortcut: one colour for every crystal; read each crystal's texture colour if players ask for it.
            if (look_used_.lamps_crystals) for (const uint32_t c:crystal_lamps_) {
                if (size_t(c)>=flames.size()) continue;
                const LampFlame &f=flames[c];
                if (f.switched && !f.ran) continue;
                constexpr float kReach=8.f,kPower=4.f,kColour[3]{0.55f,0.75f,1.f};
                const auto found=added_lamp_power_.find(f.id);
                float &power=found!=added_lamp_power_.end() ? found->second : (added_lamp_power_[f.id]=0.f);
                power+=(kPower-power)*ease;
                if (!(power>1e-4f)) continue;
                nearest.push_back({0.f,{{f.at.x,f.at.y,f.at.z},kReach,{kColour[0]*power,kColour[1]*power,kColour[2]*power},0.f},f.at,2});
                ++added;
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
            }
        }
        // Home Point crystals (lamps_crystals): an NPC whose look is the Home Point's model (51; the look is the server's,
        // the same on every client) gives a glowing crystal's light, from just above its tip: bodies cast in the lamps'
        // rays, so from inside its own body the light would reach nothing. (+y is down: the tip is about 3 units up.)
        // shortcut: Home Points only; add Survival Guides and waypoints by their models once someone logs them.
        if (look_used_.lamps_crystals) for (const auto &[key,o]:scenery_->registry.actor_objects) {
            constexpr uint16_t kHomePoint=51;
            constexpr float kAbove=3.3f,kReach=10.f,kPower=4.f,kColour[3]{0.55f,0.75f,1.f};
            if (!o || o->hidden || o->model!=kHomePoint || o->entity_id<0x1000000) continue;   // (an NPC's server id: never a player)
            const auto found=crystal_npc_power_.find(key);
            float &power=found!=crystal_npc_power_.end() ? found->second : (crystal_npc_power_[key]=0.f);
            power+=(kPower-power)*ease;
            if (!(power>1e-4f)) continue;
            const DirectX::XMFLOAT3 at{o->origin.x,o->origin.y-kAbove,o->origin.z};
            nearest.push_back({0.f,{{at.x,at.y,at.z},kReach,{kColour[0]*power,kColour[1]*power,kColour[2]*power},0.f},at,2});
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
            frame_lamp_points_[i]=nearest[i].point;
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
    memset(slot.lamp_kinds,0,sizeof slot.lamp_kinds); slot.lamp_show=0; slot.lamp_body=0;
    slot.lamp_marked=slot.lamp_direct>0 && lamps_marked_ && frame_lamps_frame_==r_.frame;
    if ((slot.lamp_gain>0 || slot.lamp_direct>0) && frame_lamps_frame_==r_.frame) {
        for (uint32_t i=0;i<frame_lamp_count_;++i) {
            slot.lamp[i]=frame_lamps_[i];
            if (slot.lamp_direct>0) { slot.lamp[i].reach*=look_used_.lamp_reach; slot.lamp[i].size=look_used_.lamp_size; }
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
bool sun_body_main_=false, sun_body_view_=false;
int64_t sun_body_mask_=-1;
float sun_body_fade_=1.f;
float pscommon_fade_=0.f;        // the fade the bound pixel constants carry (aref.y; 0: none)
uint32_t sun_draw_mask_=0;       // prepare: this draw's sun copies (0: today's pipeline)
uint32_t ff_sun_bound_=0;        // the copies the bound fixed-function constants weigh
uint32_t ff_shape_bound_=0;      // ... and the shaped light they were built with (sun_shape_serial_)
// The tuning tab's characters in shade this frame (with our own light in use), and what the bound constants were built
// with (its value, the draw's colour sources).
float sun_body_shade_=0.f, ff_shade_bound_=0.f;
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
bool sun_layer_kind_=false;   // ("sun gamelayers": this draw is of the layers' kind, whatever its lights)
uint64_t layers_hidden_=0;   // (... and those not drawn since the last line)
bool eye_layer_=false;   // ... in VR: its copy into both eyes takes the share (the draw into the game's own picture none)
bool sun_game_light_off_=false, ff_layer_off_bound_=false;
float sun_layer_darkness_=0.f;
uint64_t sun_layer_draws_=0;
// Since the last 600-frame line: draws of the layers' kind in which no light was the zone light's copy, and among them
// the directional light nearest the zone light's direction (degrees off it, and its brightness as a share of it).
uint64_t sun_layer_misses_=0;
float sun_layer_miss_off_=360.f,sun_layer_miss_share_=0.f;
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
template<class Tint> uint32_t sun_body_material_copies(const scene::Material &m,uint32_t lamp_lights,Tint &&tint) const {
    if (!look_used_.sun_characters || sun_light_frame_!=r_.frame || sun_fixed_kept_) return 0;
    SunBodyLight set[8];
    const unsigned n=(std::min)(m.light_count,8u);
    for (unsigned i=0;i<n;++i) {
        scene::Light l=m.lights[i];
        if (l.diffuse[0] || l.diffuse[1] || l.diffuse[2]) tint(l);
        set[i].directional=l.type==D3DLIGHT_DIRECTIONAL;
        for (unsigned c=0;c<3;++c) { set[i].diffuse[c]=l.diffuse[c]; set[i].direction[c]=l.direction[c]; }
        set[i].lamp_key=(lamp_lights>>i)&1;
    }
    return sun_body_copies(set,n,sun_body_zone(),sun_all_on_);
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
    return sun_body_copies(set,n,sun_body_zone(),sun_all_on_);
}
// In prepare, before its targets are bound: this draw's sun copies when it is a lit fixed-function character draw into
// the world picture (view 0) while the sun's two pictures are open this frame, at their size; else 0 (sun_draw_kind_
// says which).
uint32_t sun_body_draw(const VertexDecl &decl,bool translated) {
    sun_draw_kind_=SunDrawNone;
    // (In VR, only our bodies' draws into an eye, which take that eye's pictures: look_eyes.inl.)
    const bool eye=independent_view_target_ && (independent_view_target_->view_id==1 || independent_view_target_->view_id==2);
    // (Our bodies in the eyes are drawn outside the game's own draw of the body: their eye view is their scope.)
    if (!look_used_.sun_characters || (!body_scope_actor_ && !(eye && sun_body_view_)) || translated || ps_ || decl.rhw || !rs_[D3DRS_LIGHTING] || (stereo_.mode && !eye) ||
        sun_fixed_kept_)
        return 0;
#ifdef XI12_ACTOR_HANDOFF
    if (drawing_flare_ || drawing_flare_tint_ || drawing_halo_) return 0;
#endif
    bool normals=false;
    for (const auto &e:decl.elems) normals|=e.reg==3;
    if (!normals || !scenery_ || scenery_->rendered_frame!=r_.frame) return 0;
    UINT w=0,h=0;
    const LookSunTargets &into=independent_view_target_ ? sun_targets_for(*independent_view_target_) : sun_targets_;
    if (const SceneryTarget *view=independent_view_target_) {   // our body: the main view's target or its fading copy, or an eye's
        if (!sun_body_view_ || view==&names_target_ || (view->view_id && !eye)) return 0;
        w=view->width; h=view->height;
    } else {   // the game's own draw of a body, into the world picture and its depth
        if (!rt_ || rt_!=scenery_->reference.Get() || !ds_ || !world_depth_ || ds_->img!=world_depth_) return 0;
#ifdef XI12_ACTOR_HANDOFF
        if (scenery_->original_actor_in_picture) return 0;   // a body our copy covers: its draws stay out of the picture
#endif
#ifdef XI12_SCENE_DEBUG
        if (scenery_->pair_frame==r_.frame) return 0;   // a pair frame draws it again into the comparison, one target bound
#endif
        w=rt_->img->real_width(); h=rt_->img->real_height();
    }
    if (sun_light_frame_==r_.frame && !into.drawable(r_.frame)) { sun_draw_kind_=SunDrawLate; return 0; }   // after the cut
    if (sun_light_frame_!=r_.frame || w!=into.width() || h!=into.height()) { sun_draw_kind_=SunDrawMissed; return 0; }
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
// layers come with the view at identity and their lights already turned by the world's).
uint32_t sun_layer_draw(const VertexDecl &decl,bool translated) {
    sun_layer_=false; eye_layer_=false; sun_layer_kind_=false;
    // VR (look_eyes.inl): the game's layer draw into its own picture is copied into both eyes, and that copy writes the
    // share into both eyes' sun pictures (the draw into its own picture keeps the same light, with no share beside it).
    const bool eyes=stereo_.mode==1 && look_in_eyes() && eyes_sun_frame_==r_.frame;
    if (sun_own_state_!=SunOwnOn || sun_light_frame_!=r_.frame || sun_fixed_kept_ || body_scope_actor_ || independent_view_target_ || translated || ps_ ||
        decl.rhw || !rs_[D3DRS_LIGHTING] || (stereo_.mode && !eyes))
        return 0;
    if (!rs_[D3DRS_ALPHABLENDENABLE] || rs_[D3DRS_SRCBLEND]!=D3DBLEND_SRCALPHA || rs_[D3DRS_DESTBLEND]!=D3DBLEND_INVSRCALPHA ||
        rs_[D3DRS_BLENDOP]!=D3DBLENDOP_ADD || !rs_[D3DRS_ZENABLE] || rs_[D3DRS_ZWRITEENABLE])
        return 0;
#ifdef XI12_ACTOR_HANDOFF
    if (drawing_flare_ || drawing_flare_tint_ || drawing_halo_) return 0;
#endif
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
    sun_layer_kind_=true;
    if (!look_used_.sun_layers) return 0;   // (the kind found first: "sun gamelayers off" hides them either way)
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
        const double zl=sqrt(double(zone.direction[0])*zone.direction[0]+double(zone.direction[1])*zone.direction[1]+double(zone.direction[2])*zone.direction[2]);
        for (unsigned i=0;i<n;++i) {
            const double len=sqrt(double(set[i].direction[0])*set[i].direction[0]+double(set[i].direction[1])*set[i].direction[1]+double(set[i].direction[2])*set[i].direction[2]);
            if (!set[i].directional || !(len>0) || !(zl>0)) continue;
            const double c=(set[i].direction[0]*zone.direction[0]+set[i].direction[1]*zone.direction[1]+set[i].direction[2]*zone.direction[2])/(len*zl);
            const float off=float(acos((std::min)(1.0,(std::max)(-1.0,c)))*180/3.14159265358979323846);
            if (off<sun_layer_miss_off_) { sun_layer_miss_off_=off; sun_layer_miss_share_=float(sun_body_brightness(set[i].diffuse)/(std::max)(sun_body_brightness(zone.diffuse),1e-6)); }
        }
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
#ifdef XI12_ACTOR_HANDOFF
SunBodyPool sun_body_pool_;
uint64_t sun_bodies_link_=0,sun_bodies_seen_=0,sun_bodies_rays_=0;   // the helper's builds and bodies' rays at the last log line
double sun_bodies_ms_=0;
void look_bodies_frame(look::Slot &slot) {
    if (scenery_) sun_body_pool_.frame(r_,r_.look_link,scenery_->actor_color,scenery_->registry,sun_eye_,slot);
}
#endif

// The world picture as a copy source the helper takes: one plain 8-bit BGRA level.
static bool helper_source(const D3D12_RESOURCE_DESC &d) {
    return (d.Format==DXGI_FORMAT_B8G8R8A8_UNORM || d.Format==DXGI_FORMAT_B8G8R8X8_UNORM) && d.MipLevels==1 &&
        d.DepthOrArraySize==1 && d.SampleDesc.Count==1;
}
void helper_drop() {
    // Every picture of a set is let go once the graphics card is past this frame. (The right eye's picture before effects and
    // effects mask, and either set's paint, were freed at once, with this frame still drawing them: the graphics card hung
    // when the headset's DLSS mode was changed under path tracing.)
    const auto later=[&](Microsoft::WRL::ComPtr<ID3D12Resource> &t) { if (t) r_.release_later(t.Detach()); };
    const auto drop_set=[&](LookLink::Textures &s) {
        later(s.colour); later(s.motion); later(s.depth); later(s.result); later(s.sun_term); later(s.sun_depth); later(s.sun_surface);
        later(s.sun_lamps); later(s.effects); later(s.before); later(s.paint); later(s.between);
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
    helper_size_[0]=helper_size_[1]=helper_result_[0]=helper_result_[1]=0; helper_format_=DXGI_FORMAT_UNKNOWN; helper_sr_mode_=0;
}

// At Present, once the next frame's look and world size are settled: a new try, the lazy start, the link's checks, and
// the shared textures following the world picture's size and format (a new generation).
void helper_frame_end(const LookOptions &want) {
    LookLink &link=r_.look_link;
    if (look_.helper_serial!=helper_serial_) { helper_serial_=look_.helper_serial; helper_rearm_=true; helper_auto_tries_=0; }
    // Stopped (it owed an answer for a second, or it ended): a new try by itself a minute later, three times at most
    // since the last one asked for, so one stall of the PC does not cost the lighting for the rest of the session.
    // A helper of another XIris version refuses every start: no new try of either kind until the game restarts.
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
            helper_sun_logged_=look::PartOff;
            log("native: look helper: a new try");
        }
    }
    if (want.helper && link.state()==LookLink::Off) {
        static const unsigned debug=cfg_int("d3d12_debug")?1u:0u;
        link.start(r_.dev,r_.own_fence(),helper_dir()+L"\\xiris-helper.exe",debug,nvidia_dir());
    }
    if (link.state()!=LookLink::Off) link.poll();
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
            log("native: look helper: the sun %s (0x%08X)",state==look::PartReady ? "can be ray-traced there" : state==look::PartFailed ? "is unavailable there" : "is off",result);
        }
        link.between_status(state,result);
        if (state!=helper_between_logged_) {
            helper_between_logged_=state;
            log("native: look helper: %s frame generation %s (0x%08X)",upscaler_name(helper_framegen_by_),state==look::PartReady ? "in use" :
                state==look::PartFailed ? "failed; the real frames instead" : state==look::PartStalled ? "made, but its last evaluate was refused" :
                "off",result);
        }
    }
    helper_sr_armed_=helper_sr_armed_ || want.dlss;
    if (!want.helper) { helper_gate_="off"; return; }
    if (want.look && (stereo_.mode || stereo_.producer.configured())) { eyes_publish(want); return; }   // VR: the eyes' (look_eyes.inl)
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
    const uint32_t key=traced_key | (want.view==ViewBetween || framegen_on(want) ? look::GenerationBetween |
        (made-1)<<look::GenerationBetweenShift | (want.framegen_by==UpscalerFsr ? look::GenerationBetweenFsr : 0u) : 0u);
    if (helper_tex_.generation && helper_size_[0]==w && helper_size_[1]==h && helper_result_[0]==rw && helper_result_[1]==rh &&
        helper_sr_mode_==mode && helper_format_==d.Format && !helper_sr_retry_ && helper_sr_published_==helper_sr_armed_ &&
        helper_traced_key_==key && helper_upscaler_==want.upscaler) return;
    helper_drop();   // the old textures go once our GPU is past every frame that used them
    look::Generation g{};
    g.colour_format=d.Format; g.render_width=w; g.render_height=h; g.result_width=rw; g.result_height=rh;
    g.result_format=DXGI_FORMAT_R8G8B8A8_UNORM;
    g.dlss=mode;
    g.sun=1;
    g.before=key | (want.upscaler==UpscalerFsr ? look::GenerationFsr : 0u);
    if (!link.publish(g,helper_tex_)) return;
    helper_traced_key_=key; helper_upscaler_=want.upscaler; helper_framegen_by_=want.framegen_by;
    helper_size_[0]=w; helper_size_[1]=h; helper_result_[0]=rw; helper_result_[1]=rh; helper_format_=d.Format; helper_sr_mode_=mode;
    helper_sr_published_=helper_sr_armed_; helper_sr_retry_=false;
    D3D12_SHADER_RESOURCE_VIEW_DESC s{};
    s.Format=DXGI_FORMAT_R8G8B8A8_UNORM; s.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;
    s.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; s.Texture2D.MipLevels=1;
    helper_result_srv_=r_.srv_cpu.alloc();
    r_.dev->CreateShaderResourceView(helper_tex_.result.Get(),&s,r_.srv_cpu.at(helper_result_srv_));
    if (helper_tex_.between) {
        helper_between_srv_=r_.srv_cpu.alloc();
        r_.dev->CreateShaderResourceView(helper_tex_.between.Get(),&s,r_.srv_cpu.at(helper_between_srv_));
    }
    for (unsigned i=0;i<look::max_between-1;++i)
        if (helper_tex_.between_more[i]) {
            helper_between_more_srv_[i]=r_.srv_cpu.alloc();
            r_.dev->CreateShaderResourceView(helper_tex_.between_more[i].Get(),&s,r_.srv_cpu.at(helper_between_more_srv_[i]));
        }
    log("native: look helper: shared pictures %ux%u, result %ux%u, %s mode %u%s (generation %llu)",w,h,rw,rh,upscaler_name(want.upscaler),mode,
        helper_tex_.between ? ", frame generation's check" : "",static_cast<unsigned long long>(helper_tex_.generation));
}

// The frame's light for the helper, the same for every view (the flat view, or both eyes): set once `slot.sun`,
// `slot.sun_own`, `slot.motion_valid` and `slot.lamp_direct` are (the left eye's in VR).
void helper_slot_light(look::Slot &slot) {
    if (slot.sun_own && look_used_.view==ViewSunOnly) slot.sun_view=2;
    if (slot.sun_own && look_used_.view==ViewNoSun) slot.sun_view=3;
    memcpy(slot.sun_light,sun_ray_,sizeof slot.sun_light);   // (the game's direction unless the crawl's try-outs shape it)
    slot.sun_jitter[0]=jitter_now_[0]; slot.sun_jitter[1]=jitter_now_[1];
    slot.depth_step=world_depth_ && (world_depth_->format==D3DFMT_D16 || world_depth_->format==D3DFMT_D16_LOCKABLE) ? 1.f/65535 : 1.f/16777216;
    slot.scene_frame=sun_scene_frame_;
    slot.sun_strength=look_used_.sun_strength;
    slot.sun_turned=look_used_.sun_turned ? look_used_.sun_turned_gate : 0.f;   // the turned faces' rule, its gate
    slot.eye=look_used_.eyes; slot.eye_strength=look_used_.eyes_strength; slot.eye_speed=look_used_.eyes_speed;   // eyes that adapt
    slot.sun_soft=slot.sun_own && look_used_.sun_soft ? look_used_.sun_size : 0.f;   // soft shadow edges, with our own light
    // Contact shading (ambient occlusion), with our own light; one line at each change (cost runs split by it).
    slot.ao_strength=slot.sun_own && look_used_.ao ? look_used_.ao_strength : 0.f;
    slot.ao_radius=look_used_.ao_radius; slot.ao_view=(look_used_.ao_view ? 1u : 0u) | (look_used_.ao_bodies ? 0u : 2u);   // (bit 1: characters left out)
    slot.plant_pass=slot.sun_own ? 1.f-look_used_.plant_self : 0.f;   // (look_effective: 1 without trees casting)
    // Lens-edge lighting, in the headset's eyes only: the tangent of the angle it starts at.
    slot.edge=(stereo_.mode || stereo_.producer.configured()) && look_used_.vr_edge>0 ? std::tan(look_used_.vr_edge*3.14159265f/180) : 0.f;
    slot.fog_colour=scenery_ ? scenery_->color.fog_colour() : 0u;   // (the true picture's fog)
    if (scenery_) scenery_->color.fog_table(slot.traced_fog);       // (... and each area's own)
    // Path tracing (flat, and in the headset each eye), and what the true picture shares with it: the picture before
    // effects, the painted colours' check and the least light (minimum brightness).
    // Not where the zone's own fixed light is kept as the game draws it (lamps_indoors: caves, indoor zones): that light
    // is no sun to trace, and today's light does not trace it either, so today's picture stands there.
    // Nor under the check view of where no sky is seen, which tints today's picture.
    slot.traced=look_used_.traced && look_used_.view!=ViewClosed && helper_tex_.before!=nullptr && !sun_fixed_kept_ ? 1u : 0u;
    slot.paint_out=slot.sun_own ? 1.f-look_used_.paint_shade : 0.f;   // (the rays read the painted colours as the picture draws them)
    slot.traced_flags=(helper_tex_.before!=nullptr && effects_before_frame_==r_.frame ? uint32_t(look::TracedBefore) : 0u) |
                      (look_used_.traced_surfaces ? uint32_t(look::TracedSurfaces) : 0u) |
                      (look_used_.traced_screen ? uint32_t(look::TracedScreen) : 0u) |
                      uint32_t((look_used_.traced_sky>0 ? look_used_.traced_sky<1 ? look_used_.traced_sky : 1.f : 0.f)*255.f+.5f)<<look::TracedSkyShift |
                      (bounce_ff_frame_==r_.frame && bounce_ff_.closed[0]>0 && bounce_ff_.closed[0]<=0.5f ?   // (closed-in places, where drawn so)
                           uint32_t(bounce_ff_.closed[0]*100000.f+.5f)<<look::TracedClosedShift : 0u);
    for (int i=0;i<3;++i) slot.traced_least[i]=bounce_least_[i];
    slot.traced_set[look::TracedBounce]=look_used_.bounce_strength; slot.traced_set[look::TracedBounces]=float(look_used_.traced_bounces);
    slot.traced_set[look::TracedView]=float(look_used_.traced_view); slot.traced_set[look::TracedCharacters]=look_used_.traced_characters;
    slot.traced_set[look::TracedLamps]=float(look_used_.traced_lamps); slot.traced_set[look::TracedPreset]=float(look_used_.traced_preset);
    slot.traced_set[look::TracedShine]=look_used_.traced_shine; slot.traced_set[look::TracedRough]=look_used_.traced_rough;
    if ((slot.ao_strength>0)!=ao_said_) {
        ao_said_=!ao_said_;
        log("native: contact shading: %s from frame %llu",ao_said_ ? "on" : "off",static_cast<unsigned long long>(r_.frame));
    }
    // Light shafts: the sun's or moon's light in the air, in its colour as we shade with it (a zone's fixed light, a
    // cave's, casts none).
    slot.shaft_strength=slot.sun && sun_celestial_ && look_used_.shafts ? look_used_.shaft_strength : 0.f;
    for (unsigned i=0;i<3;++i) slot.shaft_colour[i]=sun_light_diffuse_[i]*sun_fade_*night_moon_;
    // The air: ground mist in the shafts' walk (so it needs the same light: a zone lit by the sun or moon), and how thick
    // the air is: by the dial, the game's own fog range against kAirFogEnd (a clear day's), between a third and four times.
    slot.mist=slot.sun && sun_celestial_ ? look_used_.mist : 0.f;
    slot.air_thick=1.f;
    if (float end=0.f; look_used_.air_fog>0.f && scenery_ && scenery_->color.fog_range(end) && end>1.f) {
        constexpr float kAirFogEnd=300.f;   // (East Ronfaure and Lower Jeuno on a clear morning: 301)
        const float by_fog=kAirFogEnd/end;
        slot.air_thick=1.f+look_used_.air_fog*((by_fog<1.f/3 ? 1.f/3 : by_fog>4.f ? 4.f : by_fog)-1.f);
    }
    // Screen streaks: painted on the picture, not in the world; in the headset each eye gathers its own toward the sun's
    // place in that eye (at the sky's distance the two agree).
    slot.streaks=slot.sun && sun_celestial_ ? look_used_.streaks : 0.f;
    // The game's own sky by height: the rings of the dome it drew this frame (device.cpp's sky_dome_strip), from the
    // horizon up; none without a dome this frame (indoors).
    slot.sky_rings=slot.sky_spare=0;
    if (sky_rings_frame_==r_.frame && sky_ring_count_>=2 && look_used_.traced_dome) {
        SkyRing rings[16];
        std::copy(sky_rings_,sky_rings_+sky_ring_count_,rings);
        std::sort(rings,rings+sky_ring_count_,[](const SkyRing &a,const SkyRing &b) { return a.height<b.height; });
        for (unsigned i=0;i<sky_ring_count_;++i) { slot.sky_height[i]=rings[i].height; slot.sky_colour[i]=rings[i].colour; }
        slot.sky_rings=sky_ring_count_;
    }
    slot.halos=look_used_.halos; slot.between=0;   // halos round lamps and torches (frame generation: the flat hand-off's own)
    // Water's mirror for path tracing: the nearest sixteen pieces of the water's surface in reach of the main view.
    slot.water=0.f; slot.water_count=0;
    if (look_used_.traced && look_used_.traced_water>0.f && scenery_) {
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
    if (slot.traced && !slot.sun_view && !slot.bounce_view) traced_frame_=r_.frame;   // (the helper's own rule: a check view stops it)
    // (HandoffEnd first after the queue's wait, before the buffer copies recorded from here)
    if (r_.frame_times) { r_.gpu_mark_first(FrameTimes::HandoffEnd); r_.frame_times->handoff(slot.n); }
}

// At the cut, after the motion picture, before W: the gate, then list A (the world picture, motion and depth into the
// shared textures), the hand-off, and list B begins. W is then made from the helper's result.
// DLSS's effects mask (look_protocol.hpp version 32, flat): at the game's first effect draw into the world picture this
// frame (effect_scope_, the game's effect dispatch), the picture as it is then is copied into the helper's colour (it is
// overwritten at the hand-off; the queue waits for the helper's last job before anything after it); at the hand-off, where
// the finished picture differs from it becomes the mask DLSS takes as its bias-current-colour mask: those pixels follow
// this frame instead of a history whose motion is the surface's behind the spell. No effect this frame: the mask is clear.
int effect_scope_=0;                                   // inside the game's effect dispatch (effect_order_dispatch)
// Path tracing and the true picture (version 34) light every pixel of ours themselves, so what the game's effects added
// is laid over their light: the picture before effects goes to the generation's own "before" texture (where it has one;
// else into the colour, as before), and a frame without effects takes its copy at the hand-off.
uint64_t effects_before_frame_=0, effects_seen_frame_=0, effects_views_generation_=0;
UINT effects_before_srv_=UINT_MAX, effects_rtv_=UINT_MAX;
uint32_t effects_masked_=0, effects_handoffs_=0;   // hand-offs with a mask drawn, of all, since the last line
bool look_traced_wanted() const { return (look_used_.traced || look_used_.view==ViewTruth) && helper_tex_.before!=nullptr; }
ID3D12Resource *effects_before_texture() const { return helper_tex_.before ? helper_tex_.before.Get() : helper_tex_.colour.Get(); }
void look_effects_before(bool effect=true) {
    if (effect) effects_seen_frame_=r_.frame;
    if (effects_before_frame_==r_.frame || !world_picture_ || !world_picture_->res) return;
    if (!(look_used_.dlss_effects && helper_tex_.effects && helper_tex_.colour) && !look_traced_wanted()) return;
    ID3D12Resource *into=effects_before_texture();
    const D3D12_RESOURCE_DESC d=world_picture_->res->GetDesc();
    if (!into || helper_size_[0]!=UINT(d.Width) || helper_size_[1]!=d.Height || helper_format_!=d.Format) return;   // (the hand-off's own test)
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
        drawn=look_passes_.mask(rtv,helper_size_[0],helper_size_[1],r_.srv_cpu.at(world_picture_->srv),r_.srv_cpu.at(effects_before_srv_),4.f);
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
void helper_round_trip() {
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
    else if (helper_usable(why)) {
        flush_ui();
        r_.ensure_open();
        if (r_.frame_times) r_.frame_times->gpu_mark(r_.list,FrameTimes::HandoffBegin);
        if (look_traced_wanted()) look_effects_before(false);   // (no effect this frame: the picture as it is now)
        effects_mask_pass();   // (before the colour is overwritten: it holds the picture before the effects)
        r_.transition(world_picture_->res,world_picture_->state,D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_RESOURCE_STATES colour=D3D12_RESOURCE_STATE_COMMON;
        r_.transition(helper_tex_.colour.Get(),colour,D3D12_RESOURCE_STATE_COPY_DEST);
        r_.list->CopyResource(helper_tex_.colour.Get(),world_picture_->res);
        r_.transition(helper_tex_.colour.Get(),colour,D3D12_RESOURCE_STATE_COMMON);
        look::Slot slot{};
        slot.motion_valid=motion_made_frame_==r_.frame && motion_.copy_out(helper_tex_.motion.Get(),helper_tex_.depth.Get(),w,h);
        // the sun check view. The helper draws the sun pass's classes where the pass runs, and keeps DLSS off
        // them (and starts it afresh after); this slot asks for it as usual.
        // With our own sun light also the sun-only (2) and no-sun (3) views, the same way (below, once it is known to draw).
        slot.sun_view=look_used_.view==ViewSun ? 1u : 0u;
        slot.mode=look_used_.helper==HelperMark ? look::ModeMark : look::ModeCopy;
        slot.generation=helper_tex_.generation;
        slot.render_width=w; slot.render_height=h; slot.output_width=rt_->width(); slot.output_height=rt_->height();
        // DLSS this frame, with the shift every world draw got (x right, y down, render pixels; the test flip negates it).
        slot.sr=look_used_.dlss!=0;
        slot.jitter[0]=look_used_.dlss_flip&1 ? -jitter_now_[0] : jitter_now_[0];
        slot.jitter[1]=look_used_.dlss_flip&2 ? -jitter_now_[1] : jitter_now_[1];
        // DLSS's reset: the motion starts fresh, or the helper's last picture is not last frame's (a gap in hand-offs).
        slot.reset=motion_fresh_now_ || !slot.motion_valid || helper_last_frame_+1!=r_.frame;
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
        helper_slot_light(slot);
        // Frame generation: its check view (the first made frame), or its frames on screen (not under another check view):
        // as many as asked for, the pictures hold and the card allows.
        unsigned made=look_used_.view ? 1u : (std::min)((std::max)(look_used_.framegen,1u),helper_tex_.between_count());
        if (const unsigned most=r_.look_link.between_most(); most && made>most) made=most;
        slot.between=(look_used_.view==ViewBetween || (presenter_.running() && !look_used_.view)) && helper_tex_.between ? made : 0u;
        framegen_count_=slot.between;
#ifdef XI12_ACTOR_HANDOFF
        if (slot.sun && look_used_.sun_characters) look_bodies_frame(slot);   // this frame's bodies cast too
        else sun_body_pool_.idle(r_.frame);   // none cast: what was kept for kSunBodyKeepFrames goes
#endif
        if (look_used_.sun && sun_light_frame_==r_.frame) {   // (otherwise look_sun_frame said why)
            sun_frames_+=slot.sun;
            sun_state(slot.sun ? "traced" : !helper_tex_.sun_term ? "waiting for its shared pictures" : !slot.motion_valid ?
                      "no motion picture this frame" : !sun_targets_.written(r_.frame) ? "our scenery did not draw this frame" :
                      "its pictures are another size");
        }
        // Bounce light's two pictures go back to the helper (its job writes them).
        bounce_ff_frame_=UINT64_MAX;
        for (unsigned i=0;i<2;++i)
            if (bounce_pictures_[i]) r_.transition(bounce_pictures_[i].Get(),bounce_states_[i],D3D12_RESOURCE_STATE_COMMON);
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
            log("native: frame generation off after %llu frames shown, %llu of them made, %llu made frames skipped (the screen behind), %llu withheld (NVIDIA's word);"
                " the interface over made frames from its layers %llu times (%llu draws into them), from the difference %llu times;"
                " names moved with their places %llu times",
                static_cast<unsigned long long>(presenter_.shown()+presenter_.made_shown()),
                static_cast<unsigned long long>(presenter_.made_shown()),static_cast<unsigned long long>(presenter_.skipped()),static_cast<unsigned long long>(presenter_.withheld()),
                static_cast<unsigned long long>(framegen_layer_frames_),static_cast<unsigned long long>(framegen_layer_draws_),
                static_cast<unsigned long long>(framegen_mask_frames_),static_cast<unsigned long long>(framegen_names_moved_));
            presenter_.stop();
            framegen_made_frame_=false;
            for (auto &l:framegen_layer_) framegen_layer_free(l);
            for (auto &l:framegen_menu_layer_) framegen_layer_free(l);
        }
        return;
    }
    if (!presenter_.running() && !framegen_failed_) {
        if (presenter_.start(r_)) {
            log("native: frame generation on: the screen on its own queue and thread"); framegen_logged_=r_.frame; framegen_vrr_next_=0;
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
bool framegen_vrr_reflex_=false;
// Frame generation's names: this frame's names (their places and rectangles, look_frame.inl) with each one's step from
// where its place stood last frame to where it stands now, in window pixels (last frame's minus this frame's), through the
// main camera of both frames. A place last frame within 2 units is the same name's. None after a cut, or without last
// frame's camera.
uint64_t framegen_names_moved_=0;
bool framegen_name_steps(LookPasses::MovedNames &steps, UINT w, UINT h) const {
    steps.count=0;
    if (name_anchors_.empty() || framegen_cut_ || motion_now_.frame!=r_.frame || motion_before_.frame+1!=r_.frame) return false;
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
            look_passes_.window(made.rtv_handle(this,0),w,h,r_.srv_cpu.at(between_srv[i]),helper_result_[0],helper_result_[1],
                layer ? &names : nullptr,look_used_.resize!=0,nullptr,look_used_.sharpen,layers ? over : nullptr,moving ? &moved : nullptr,
                outlined ? &outline : nullptr);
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
    // A check (framegen-made.flag beside the renderer, read twice a second at 60): only made frames on screen, the last also
    // shown in its real frame's place, so a picture of the screen is always a made frame as it is finished for the screen.
    static const std::wstring made_flag=dll_dir()+L"\\framegen-made.flag";
    if ((r_.frame%30)==0) framegen_made_only_=GetFileAttributesW(made_flag.c_str())!=INVALID_FILE_ATTRIBUTES;
    if (framegen_made_only_ && shown) real_res=made_res[shown-1];
    const double interval=game_time_.interval();
    r_.present_shown([&](uint64_t ready) { presenter_.show(made_res,shown,real_res,ready,interval,skip); });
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

// For /look status.
std::string helper_report() const {
    const LookLink &link=r_.look_link;
    if (!look_used_.helper) return {};
    if (link.state()==LookLink::Dead) return std::string(" Helper: stopped after a failure (")+link.why()+(link.other_version() ?
        "); not tried again until the game restarts." : "); /look helper on tries again.");
    if (link.state()==LookLink::Starting) return " Helper: starting.";
    if (look_used_.dlss && helper_sr_published_ && !strcmp(helper_gate_,"the helper is opening new pictures"))
        return std::string(" ")+upscaler_name(look_used_.upscaler)+": being made (a few seconds; the plain picture meanwhile).";
    // Not in use, unless only because DLSS is not running in an upscale mode: then DLSS's own state says why.
    if (strcmp(helper_gate_,"in use") && !(look_used_.dlss && !strcmp(helper_gate_,dlss_not_running_)))
        return std::string(" Helper: not in use: ")+helper_gate_+".";
    std::string s;
    long state; unsigned result;
    char text[200];
    if (look_used_.dlss) {
        link.sr_status(state,result);
        const bool fsr=look_used_.upscaler==UpscalerFsr;
        static const char *modes[DlssModes]={"off","DLAA","Quality","Balanced","Performance"};
        static const char *words[DlssModes]={"off","dlaa","quality","balanced","performance"};
        const uint32_t m=look_used_.dlss<DlssModes ? look_used_.dlss : 0;
        const char *mode=fsr && m==DlssDlaa ? "Native AA" : modes[m], *name=upscaler_name(look_used_.upscaler);
        if (state==look::PartReady && helper_sr_mode_==look_used_.dlss)
            snprintf(text,sizeof text," %s: %s, %ux%u to %ux%u%s.",name,mode,helper_size_[0],helper_size_[1],helper_result_[0],
                     helper_result_[1],fsr ? "" : helper_sr_mode_==DlssPerformance ? " (preset M)" : " (preset K)");
        else if (state==look::PartStalled)
            snprintf(text,sizeof text," %s: %s made, but its last evaluate was refused (code 0x%08X); the plain picture until one "
                     "works. /look dlss %s makes it again.",name,mode,result,words[m]);
        else if (state==look::PartFailed)
            snprintf(text,sizeof text," %s: failed (code 0x%08X); the plain picture instead. /look dlss %s tries again.",name,result,words[m]);
        else snprintf(text,sizeof text," %s: being made.",name);
        s+=text;
    }
    if (look_used_.view==ViewBetween) {   // frame generation's check
        link.between_status(state,result);
        if (state==look::PartReady) snprintf(text,sizeof text," Frame generation's check: only NVIDIA's made frames on screen, each "
                                             "halfway between the helper's last two pictures.");
        else if (state==look::PartFailed) snprintf(text,sizeof text," Frame generation's check: frame generation failed (code 0x%08X); the "
                                                   "real frames instead.",result);
        else if (state==look::PartStalled) snprintf(text,sizeof text," Frame generation's check: NVIDIA refused its last evaluate (code "
                                                    "0x%08X); the real frames until one works.",result);
        else snprintf(text,sizeof text," Frame generation's check: being made.");
        s+=text;
    }
    if (look_used_.sun) {
        unsigned casters,assets;
        link.sun_status(state,result,casters,assets);
        if (state==look::PartReady && strcmp(sun_why_,"traced")) snprintf(text,sizeof text," Sun shadows: on, not traced: %s.",sun_why_);
        else if (state==look::PartReady && casters) snprintf(text,sizeof text," Sun shadows: on, ray-traced (%u casters near you, %u shapes built).",casters,assets);
        else if (state==look::PartReady) snprintf(text,sizeof text," Sun shadows: on, the scene being built (%u shapes so far).",assets);
        else if (state==look::PartFailed) snprintf(text,sizeof text," Sun shadows: unavailable in the helper (code 0x%08X).",result);
        else snprintf(text,sizeof text," Sun shadows: starting.");
        s+=text;
        // the view has something to show only while the pass runs; otherwise the helper gives the picture.
        if (look_used_.view==ViewSun && state==look::PartReady && !strcmp(sun_why_,"traced"))
            s+=" The sun check view: each pixel coloured by what the sun pass did there, with no DLSS meanwhile (its "
               "counts once a second in xiris-helper.log).";
        else if (look_used_.view==ViewSun)
            s+=" The sun check view: nothing to show while the sun pass is not running (the picture meanwhile).";
        // Our own light, once the sun pass has decided it (until then the sun's own line says what it waits for).
        const bool own_in_use=look_used_.sun_own && sun_own_state_==SunOwnOn;
        if (look_used_.sun_own && sun_own_state_>=SunOwnNoShaders)
            s+=" Our own sun and moon light: unavailable (today's sun meanwhile; the log says why).";
        else if (own_in_use)
            s+=look_used_.sun_rock==RockFlat ? " Our own sun and moon light: on, each face lit by its own facing." :
               " Our own sun and moon light: on, the game's rounded light, gone where a face turns from it.";
        // The sun-only and no-sun views, the same way (look_effective keeps them for our own light only; the helper gets
        // them only in a frame our own light draws).
        const bool own_view=look_used_.view==ViewSunOnly || look_used_.view==ViewNoSun;
        if (own_view && own_in_use && state==look::PartReady && !strcmp(sun_why_,"traced"))
            s+=look_used_.view==ViewSunOnly ?
                " The sun-only view: our sun or moon light alone where it reaches (shadows, caves and covered places black), with "
                "no DLSS meanwhile." :
                " The no-sun view: everything but the sun or moon, with no DLSS meanwhile.";
        else if (own_view)
            s+=" The sun-only or no-sun view: nothing to show while the sun pass is not running (the picture meanwhile).";
        if (look_used_.sun_bounce) { s+=" Bounce light: "; s+=bounce_why_; s+="."; }
    }
    if (!s.empty()) return s;
    return look_used_.helper==HelperMark ? " Helper: in use (the copy, with its marked corner)." : " Helper: in use (the copy).";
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
    const char *sun_state=!want.sun ? "off" : sun==look::PartFailed ? "unavailable" : !strcmp(sun_why_,"traced") ? "on" :
        sun==look::PartReady ? "waiting" : "starting";
    const char *sun_own=!want.sun_own ? "off" : sun_own_state_>=SunOwnNoShaders ? "unavailable" :
        sun_own_state_==SunOwnOn && !strcmp(sun_state,"on") ? "on" : "waiting";
    const char *bounce=!want.sun_bounce ? "off" : !strcmp(sun_own,"on") ? bounce_why_ : "waiting for Enhanced Sun & Moon Lighting";
    // E_NOTIMPL: the helper found no ray tracing tier 1.1 (look_scene.cpp); NGX's 0xBAD00001: no DLSS on this card.
    const char *rt=sun==look::PartReady ? "yes" : sun==look::PartFailed ? "no" : "unknown";
    const char *rt_why=sun!=look::PartFailed ? "" : sun_code==0x80004001u ? "this graphics card or its driver cannot ray trace" :
        "the helper's ray tracing did not start";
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
    const char *traced=!want.look || !look_.traced ? "off" : traced_frame_+1==r_.frame ? "on" :
        !want.traced ? (needs.empty() ? "starting" : needs.c_str()) :
        sun_fixed_kept_ ? "not in caves and indoor zones that keep the game's light" :
        want.view && want.view!=ViewBounce ? "a diagnostic view is shown" : "starting";
    char s[2048];
    snprintf(s,sizeof s,"state_look=%s\nstate_look_reason=%s\nstate_helper=%s\nstate_dlss=%s\nstate_dlss_code=0x%08X\n"
        "state_sun=%s\nstate_sun_code=0x%08X\nstate_sun_why=%s\nstate_sun_casters=%u\n"
        "state_sun_shapes=%u\nstate_sun_cutouts=%u\nstate_sun_overflow=%u\nstate_sun_smooth=%s\nstate_world=%ux%u\nstate_window=%ux%u\nstate_gameshadows=%s\n"
        "state_detail=%s\nstate_dlss_mode=%u\nstate_fallback=%s\nstate_sun_own=%s\nstate_bounce=%s\nstate_bounce_lamps=%u\n"
        "state_vr=%u\nstate_rt=%s\nstate_rt_why=%s\nstate_dlss_available=%s\nstate_dlss_why=%s\nstate_traced=%s\n"
        "state_upscaler=%s\nstate_fsr_available=%s\nstate_fsr_why=%s\n",
        want.look ? "on" : "off",look_off_reason_ ? look_off_reason_ : "",helper,dlss,sr_code,sun_state,sun_code,
        sun_why_,casters,shapes,sun_stats_.sent_cutouts,sun_stats_.overflow,sun_smooth_state(want).c_str(),
        world_picture_ ? world_picture_->real_width() : 0u,world_picture_ ? world_picture_->real_height() : 0u,
        backbuffer_ ? backbuffer_->width() : 0u,backbuffer_ ? backbuffer_->height() : 0u,
        legacy_shadows_state(),scenery_detail_state(),want.dlss,look_fallback_ ? look_fallback_ : "",sun_own,bounce,
        (want.sun_bounce && want.bounce_lamps) || want.lamps_own ? bounce_lamps_sent_ : 0u,
        headset ? 1u : 0u,rt,rt_why,dlss_available,dlss_why,traced,want.upscaler==UpscalerFsr ? "fsr" : "dlss",fsr_available,fsr_why);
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
    return std::string(s)+fg+shown+"state_helper_why="+helper_why+"\n"+"state_regen="+regen_state+"\n"+"state_materials="+(scenery_ ? scenery_->color.material_state() : std::string("off"))+"\n"+
        "state_timing="+(timing_why ? "off" : "on")+"\nstate_timing_why="+(timing_why ? timing_why : "")+"\n"+
        "state_smooth="+std::to_string(GameTime::routines_on())+" of "+std::to_string(GameTime::routines_present())+"\n"+
        // (this zone's light is the sun or moon: Original Lighting in Indoor Zones does nothing here)
        "state_zone_sky="+(sun_celestial_ ? "1" : "0")+"\n"+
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
// our own light draws this frame. Only on the game's arc (its z exactly 0) and above the horizon; otherwise the game's.
void look_shape_sun(const D3DVECTOR &d,bool own,const DirectX::XMFLOAT3 &eye,uint64_t epoch) {
    float fade=1.f,ray[3]{d.x,d.y,d.z};
    bool shaped=false;
    const float length=sqrtf(d.x*d.x+d.y*d.y);
    const D3DMATRIX &v=xf_[0];
    if (own && d.z==0.f && length>0 && d.y>=0) {
        constexpr float degrees=57.2957795f;
        const float along=atan2f(d.y,d.x)*degrees,height=90.f-fabsf(along-90.f);
        // The hand-over: the game swings its light over the top to the other horizon in most of a second, and brings
        // the new light's colour up before the swing has ended. A turn of more than 0.1 degrees in one frame is that
        // swing (the light creeps under 0.01 a frame; the stepped clock's whole catch-up is 0.09), until it has settled.
        const bool follows=sun_along_>=0 && sun_held_epoch_==epoch && r_.frame-sun_held_frame_<=30;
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
        float use=along;
        const float forward[3]{v._13,v._23,v._33},now[3]{eye.x,eye.y,eye.z};
        if (look_used_.sun_hold) {
            // It moves only as the camera does: 0.15 degrees for each degree the view turns and 0.1 for each unit it
            // travels; never more than 10 degrees behind (from there it follows at the game's speed). A new zone, a
            // pause or a jump of the game's light (the hand-over, a set clock) starts it at the game's.
            float turned=0,moved=0;
            for (int i=0;i<3;++i) {
                turned+=(forward[i]-sun_held_forward_[i])*(forward[i]-sun_held_forward_[i]);
                moved+=(now[i]-sun_held_eye_[i])*(now[i]-sun_held_eye_[i]);
            }
            turned=sqrtf(turned)*degrees; moved=sqrtf(moved);
            if (sun_held_<0 || sun_held_epoch_!=epoch || r_.frame-sun_held_frame_>30 || fabsf(along-sun_held_)>12.f) sun_held_=along;
            else {
                float gap=along-sun_held_;
                if (fabsf(gap)>10.f) { sun_held_=along-copysignf(10.f,gap); gap=along-sun_held_; }
                sun_held_+=copysignf((std::min)(fabsf(gap),turned*0.15f+moved*0.1f),gap);
            }
            use=sun_held_;
        } else sun_held_=-1.f;
        memcpy(sun_held_forward_,forward,sizeof forward); memcpy(sun_held_eye_,now,sizeof now);
        sun_held_frame_=r_.frame; sun_held_epoch_=epoch;
        use=90.f+(use-90.f)*look_used_.sun_path;
        if (90.f-fabsf(use-90.f)<look_used_.sun_lowest) use=use<90.f ? look_used_.sun_lowest : 180.f-look_used_.sun_lowest;
        if (use!=along) { ray[0]=cosf(use/degrees)*length; ray[1]=sinf(use/degrees)*length; shaped=true; }
        if (look_used_.sun_tilt!=0.f) {   // the path turned toward the south (-z): the light travels north as it comes down
            const float tilt=look_used_.sun_tilt/degrees,down=ray[1];
            ray[1]=down*cosf(tilt); ray[2]=down*sinf(tilt); shaped=true;
        }
    } else { sun_held_=-1.f; sun_along_=-1.f; sun_swinging_=false; }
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
        if (state!=look::PartReady) { sun_state(state==look::PartFailed ? "unavailable in the helper" : "the helper has no sun pass"); return false; }
    }
    if (sun_link_!=link.serial() || !sun_assets_) {   // a new helper: its ring is new, every asset goes again
        sun_assets_=std::make_unique<RtAssets>(*this,r_,true);
        sun_service_.host(link.scene(),link.pid());
        sun_link_=link.serial();
    }
    {
        static const double tick_ms=[] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1000.0/double(f.QuadPart); }();
        LARGE_INTEGER started,ended;
        QueryPerformanceCounter(&started);
        // The texture level's bias the helper takes for cut-outs: our cut-outs' own sampler, this frame's bias.
        sun_assets_->ray_textures(look_traced_wanted() && look_used_.traced_shine>0);   // (the mirror ray reads textures)
        sun_stats_=sun_assets_->publish_sun(scene,sun_service_,eye,look_used_.sun_cutouts!=0,scenery_->color.base_sampler(false,look_main_shift().bias,false));   // (rays: no anisotropy)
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
    const bool arc=d.z==0.f,sunlike=arc || sun_sky_seen_;
    sun_areas_=!arc && sun_sky_seen_;
    sun_all_on_=own_state==SunOwnOn && look_used_.sun_all && sunlike;
    sun_layer_darkness_=own_state==SunOwnOn ? look_used_.sun_darkness : 0.f;
    look_shape_sun(d,own_state==SunOwnOn,eye,scene.epoch);
    {   // darker nights: outdoors (the zone's light on the arc), with our own light; lamps keep theirs
        const auto &arc=environment_.celestial_frame();
        if (arc.calls && arc.used>=0) night_clock_=arc.used;
        const float dark=d.z==0.f && own_state==SunOwnOn && night_clock_>=0 ?
            look_used_.night*look_night_share(float(night_clock_%5184000)/3600.f) : 0.f;
        night_ambient_=1.f-0.75f*dark; night_moon_=1.f-0.35f*dark;
    }
    look_bounce_frame(scene,light,own_state==SunOwnOn,sunlike);
    sun_celestial_=sunlike;
    sun_fixed_kept_=look_used_.lamps_indoors && own_state==SunOwnOn && !sun_celestial_;
    if (sun_fixed_kept_!=sun_fixed_said_) {
        sun_fixed_said_=sun_fixed_kept_;
        log("native: lamps indoors: %s from frame %llu",sun_fixed_kept_ ? "this zone's light is not the sun or moon: kept as the game draws it "
            "(not traced), lamps and torches ours" : "off (the zone's light traced as a sun, or the switch off)",static_cast<unsigned long long>(r_.frame));
    }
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
        if (look_used_.sun_characters)   // what took its share since the last line
            log("native: sun: characters: %llu lit character draws took their sun share since the last line (%llu of them the "
                "game's own); more into the world picture were drawn as before: %llu after the cut, %llu without the sun's "
                "pictures (none that frame, another size or no depth)",
                static_cast<unsigned long long>(sun_body_draws_[SunDrawShare]),static_cast<unsigned long long>(sun_body_stock_draws_),
                static_cast<unsigned long long>(sun_body_draws_[SunDrawLate]),static_cast<unsigned long long>(sun_body_draws_[SunDrawMissed]));
        if (look_used_.sun_bounce && sun_assets_)   // bounce light: what it is doing, its light, the surface colours it bounces off
        {
            log("native: bounce light: %s; the sun or moon (%.3f %.3f %.3f), the sky (%.3f %.3f %.3f); the finest grid's first cell "
                "(%d %d %d) at %.2f units; %u surface textures averaged in this zone, %u of them black, %u mid grey",bounce_why_,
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
            if (scenery_ && scenery_->registry.lamps && (look_used_.lamps_place || look_used_.lamps_add)) {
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
            lamps_moved_least_=lamps_added_least_=UINT32_MAX; lamps_moved_most_=lamps_added_most_=0;
            lamp_list_due_=look_used_.lamps_balls!=0;
            light_centre_switches_=bounce_cells_moved_=0;
        }
        if (sun_own_state_==SunOwnOn && look_used_.sun_layers)   // the game's sun-lit scenery layers that took their share since the last line
            log("native: sun: layers: %llu of the game's sun-lit scenery layer draws took their sun share since the last line; %llu more "
                "draws of their kind had no light that is the zone light's copy and kept the game's light (the nearest directional "
                "light among them: %.2f degrees off the zone light's direction, %.2f of its brightness)",
                static_cast<unsigned long long>(sun_layer_draws_),static_cast<unsigned long long>(sun_layer_misses_),
                sun_layer_misses_ && sun_layer_miss_off_<360.f ? sun_layer_miss_off_ : 0.f,sun_layer_misses_ ? sun_layer_miss_share_ : 0.f);
        if (layers_hidden_) { log("native: sun: layers: %llu of the game's layer draws not drawn since the last line (\"sun gamelayers off\", the default)", static_cast<unsigned long long>(layers_hidden_)); layers_hidden_=0; }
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
#ifdef XI12_ACTOR_HANDOFF
        if (look_used_.sun_characters) {   // what cast since the last line, what was left out and why, the helper's builds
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
#endif
    }
    return true;
}
void helper_teardown() {   // after the renderer's wait_idle
    if (helper_frames_) log("native: look helper: %llu frames wanted it, %llu handed off",static_cast<unsigned long long>(helper_frames_),
        static_cast<unsigned long long>(helper_handoffs_));
    helper_drop();
#ifdef XI12_ACTOR_HANDOFF
    sun_body_pool_.release(r_);
#endif
    sun_assets_.reset();
    sun_service_.host(nullptr,0);
    sun_link_=0;
    sun_targets_.release();
    bounce_release();
    r_.look_link.stop();
}
