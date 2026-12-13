// Native CMoLfdElem projection, screen-rectangle admission and LFD resource draw for each eye.
// The game element, its delayed count and the camera flash accumulator remain the flat view's values.
uintptr_t flare_draw_ = 0, flare_parent_ = 0, flare_camera_ = 0, flare_far_ = 0, flare_normalize_ = 0;
uintptr_t flare_color_ = 0, flare_resource_draw_ = 0, flare_processor_slot_ = 0, flare_project_ = 0;
uintptr_t flare_app_slot_ = 0;
uintptr_t flare_viewport_ = 0, flare_tint_ = 0, flare_flash_site_ = 0;
struct FlarePatch { uintptr_t site = 0; uint8_t saved[5]{}; } flare_patches_[3];
Microsoft::WRL::ComPtr<ID3D12Resource> flare_tint_buffer_;
Microsoft::WRL::ComPtr<ID3D12RootSignature> flare_tint_root_;
Microsoft::WRL::ComPtr<ID3D12PipelineState> flare_tint_pipeline_;
D3D12_RESOURCE_STATES flare_tint_state_ = D3D12_RESOURCE_STATE_COMMON;
uint64_t flare_frame_ = UINT64_MAX;
uint32_t flare_baseline_ = 0, flare_viewport_data_[6]{};
bool flare_processor_checked_ = false;
bool native_flare_drawing_ = false, native_flash_drawing_ = false, drawing_flare_ = false, drawing_flare_tint_ = false;
const CharacterEyeAnswer *flare_answer_ = nullptr;
unsigned flare_eye_ = 0;
bool flare_gpu_alpha_ = true;
D3D12_GPU_VIRTUAL_ADDRESS flare_tint_address_ = 0;
#ifdef XI12_SCENE_DEBUG
uint32_t flare_reference_tint_[2]{};
#endif
#ifdef XI12_SCENE_DEBUG
bool flare_trace_ = false;
unsigned flare_draw_count_ = 0;
#endif
bool flare_enabled() {
    if (!flare_draw_ || !stereo_.mode || !eye_visibility_) return false;
#ifdef XI12_SCENE_DEBUG
    if (scenery_ && !scenery_->inspection.flare_consumer) return false;
#endif
    if (!flare_processor_checked_) {
        flare_processor_checked_=true;
        const auto processor=*reinterpret_cast<const uintptr_t *>(flare_processor_slot_);
        const auto method=processor?*reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(processor)+0x80):0;
        const auto text=ClientText::loaded(reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll")));
        EyeProcessor contract;
        if (!processor || !discover_eye_processor(text,*reinterpret_cast<const uintptr_t *>(processor),contract) || method!=contract.flare) {
            log("native: eye flare loaded processor projection contract unavailable; original path retained (reduced eye coverage)");
            remove_eye_flares();return false;
        }
        flare_project_=contract.flare;
        log("native: eye flare native processor %s contract verified; aligned matrices and padded XYZ",contract.sse?"SSE":"x87");
    }
    return true;
}
static uint32_t *__fastcall flare_viewport(uintptr_t stack, void *) {
    auto &d = *active_scenery_device;
    if (d.drawing_flare_) return d.flare_viewport_data_;
    return reinterpret_cast<uint32_t *(__thiscall *)(uintptr_t)>(d.flare_viewport_)(stack);
}
static void __fastcall flare_tint(uintptr_t camera, void *) {
    auto &d = *active_scenery_device;
    // The private flash precedes the original feedback pass, just as the original flash does.
    if (d.flare_frame_ == d.r_.frame && d.flare_enabled()) d.draw_eye_flare_tint(camera);
    reinterpret_cast<void(__thiscall *)(uintptr_t)>(d.flare_tint_)(camera);
}
bool init_flare_tint() {
    static const char cs[] = R"(
ByteAddressBuffer count : register(t0);
RWByteAddressBuffer tint : register(u0);
cbuffer Input : register(b0) { uint eye; uint color; float glare; };
[numthreads(1,1,1)] void main() {
 precise float f = glare * 0.5; f = f * (count.Load(0) >> 3); f = f * (1.0/128.0);
 uint prior = tint.Load(eye * 4), result = prior & 0xff000000;
 [unroll] for (uint shift=0; shift<24; shift+=8) {
  uint channel = min(255, ((prior >> shift) & 255) + uint(((color >> shift) & 255) * f));
  result |= channel << shift;
 }
 tint.Store(eye * 4,result);
})";
    Microsoft::WRL::ComPtr<ID3DBlob> code, error, sig;
    if (FAILED(D3DCompile(cs,sizeof(cs)-1,"eye flare glare",nullptr,nullptr,"main","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&error))) {
        log("native: eye flare compute shader: %s",error?static_cast<const char *>(error->GetBufferPointer()):"failed"); return false;
    }
    D3D12_ROOT_PARAMETER p[3]{};
    p[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_SRV;
    p[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_UAV;
    p[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;p[2].Constants.Num32BitValues=3;
    D3D12_ROOT_SIGNATURE_DESC rs{};rs.NumParameters=3;rs.pParameters=p;
    if (FAILED(D3D12SerializeRootSignature(&rs,D3D_ROOT_SIGNATURE_VERSION_1,&sig,nullptr)) ||
        FAILED(r_.dev->CreateRootSignature(0,sig->GetBufferPointer(),sig->GetBufferSize(),IID_PPV_ARGS(&flare_tint_root_)))) return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC ps{};ps.pRootSignature=flare_tint_root_.Get();ps.CS={code->GetBufferPointer(),code->GetBufferSize()};
    if (FAILED(r_.dev->CreateComputePipelineState(&ps,IID_PPV_ARGS(&flare_tint_pipeline_)))) return false;
    D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC resource{};resource.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;resource.Width=8;
    resource.Height=resource.DepthOrArraySize=resource.MipLevels=resource.SampleDesc.Count=1;
    resource.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;resource.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    return SUCCEEDED(r_.dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&resource,flare_tint_state_,nullptr,IID_PPV_ARGS(&flare_tint_buffer_)));
}
void begin_eye_flare() {
    if (flare_frame_==r_.frame) return;
    flush_ui();if (r_.eye_commands) r_.submit();r_.ensure_open();
    flare_frame_=r_.frame;
    const auto app=*reinterpret_cast<const uintptr_t *>(flare_app_slot_);
    flare_baseline_=*reinterpret_cast<const uint32_t *>(app+0x324);
#ifdef XI12_SCENE_DEBUG
    flare_reference_tint_[0]=flare_reference_tint_[1]=flare_baseline_;
#endif
    const auto data=r_.upload(8,4);memcpy(data.cpu,&flare_baseline_,4);memcpy(data.cpu+4,&flare_baseline_,4);
    r_.transition(flare_tint_buffer_.Get(),flare_tint_state_,D3D12_RESOURCE_STATE_COPY_DEST);
    r_.list->CopyBufferRegion(flare_tint_buffer_.Get(),0,data.res,data.offset,8);
}
// The device's whole state, kept around the flares' own draws: one D3DSBT_ALL block made once and captured again each
// time. Made and freed at every use it cost 40 to 60 us (about 530 map entries), 0.1 to 0.3 ms a frame in the headset.
// Made anew when the game has defined another light (a whole block holds the lights defined when it was made).
DWORD flare_saved_=0;
DWORD flare_save() {
    const auto it=blocks_.find(flare_saved_);
    size_t lights=0; for (const auto &l:lights_) lights+=l.defined;
    if (it!=blocks_.end() && it->second->lights.size()==lights && SUCCEEDED(CaptureStateBlock(flare_saved_))) return flare_saved_;
    if (it!=blocks_.end()) DeleteStateBlock(flare_saved_);
    flare_saved_=0; CreateStateBlock(D3DSBT_ALL,&flare_saved_);
    return flare_saved_;
}
// After its last apply: the references it holds let go, as deleting it did (nothing the game frees is kept alive by it).
void flare_restored() {
    const auto it=blocks_.find(flare_saved_); if (it==blocks_.end()) return;
    auto &b=*it->second;
    for (auto &t:b.textures) if (t.second) { t.second->Release(); t.second=nullptr; }
    for (auto &v:b.streams) if (v.second.first) { v.second.first->Release(); v.second.first=nullptr; }
    if (b.indices) { b.indices->Release(); b.indices=nullptr; }
}
void draw_eye_flare(uintptr_t element) {
    using namespace DirectX;
    const auto camera=reinterpret_cast<uintptr_t(__cdecl *)()>(flare_camera_)();
    flush_ui();if (r_.eye_commands) r_.submit();r_.ensure_open();
    const auto saved_target=independent_view_target_;
    const DWORD saved_state=flare_save();
    const auto parent=reinterpret_cast<const XMFLOAT4X4 *(__thiscall *)(uintptr_t)>(flare_parent_)(element);
    const auto processor=*reinterpret_cast<const uintptr_t *>(flare_processor_slot_);
    XMFLOAT3 centres[2];stereo_.scenery_eye_centers(camera_view_,centres);
    for (unsigned eye=0;eye<2;++eye) {
        independent_view_target_=saved_target;
        SceneryTarget target;alignas(16) XMFLOAT4X4 view,projection;Image depth;
        if (!stereo_.scenery_view(eye,camera_view_,target,view,projection) || !stereo_.visibility_depth(eye,depth)) continue;
        // SSE reads a full 16 bytes from input XYZ even for count=1. Supply
        // real padding rather than reading beyond an XMFLOAT3 stack object.
        const auto native_point=*reinterpret_cast<const XMFLOAT3 *>(element+0x54);
        alignas(16) XMFLOAT4 point{native_point.x,native_point.y,native_point.z,0},screen{};
        if (parent && camera) {
            // Same direction-to-far-plane construction, now relative to the current eye.
            point={centres[eye].x-parent->_41,centres[eye].y-parent->_42,centres[eye].z-parent->_43,0};
            reinterpret_cast<void(__thiscall *)(XMFLOAT3 *)>(flare_normalize_)(reinterpret_cast<XMFLOAT3 *>(&point));
            const float far_distance=-reinterpret_cast<float(__cdecl *)()>(flare_far_)();
            point.x*=far_distance;point.y*=far_distance;point.z*=far_distance;
        }
        using Project=void(__thiscall *)(uintptr_t,const XMFLOAT4 *,XMFLOAT3 *,unsigned,const XMFLOAT4X4 *,const XMFLOAT4X4 *,float,float);
        reinterpret_cast<Project>(flare_project_)(processor,&point,reinterpret_cast<XMFLOAT3 *>(&screen),1,&view,&projection,float(target.width)*.5f,float(target.height)*.5f);
        const float dx=float(target.width)*(1.f/32),dy=float(target.height)*(1.f/32);
        const float rect[4]{screen.x-dx,screen.y-dy,screen.x+dx,screen.y+dy};
        const auto answer=eye_visibility_->flare(element,eye,rect,screen.z,depth);
#ifdef XI12_SCENE_DEBUG
        if (flare_trace_ && answer && r_.frame%30==0) log("native: eye-flare frame=%llu element=%08x eye=%u screen=%.9g,%.9g,%.9g state=%u late=%llu:%u baseline=%08x",r_.frame,unsigned(element),eye,screen.x,screen.y,screen.z,unsigned(answer->state),answer->late_frame,answer->late_count,flare_baseline_);
#endif
        const auto handle=*reinterpret_cast<const uintptr_t *>(element+0x104);
        if (!answer || answer->state!=CharacterEyeAnswer::Conditional || !handle) continue;
        const auto resource=*reinterpret_cast<const uintptr_t *>(handle);
        if (!resource) continue;
        independent_view_target_=&target;drawing_flare_=true;flare_eye_=eye;flare_answer_=answer;
        flare_viewport_data_[2]=target.width;flare_viewport_data_[3]=target.height;
        uint32_t color;
        reinterpret_cast<void *(__thiscall *)(uintptr_t,uint32_t *,float)>(flare_color_)(element+0xf8,&color,
            *reinterpret_cast<const float *>(element+0x138)**reinterpret_cast<const float *>(element+0x134));
        flare_gpu_alpha_=true;
        int visibility=256;
#ifdef XI12_SCENE_DEBUG
        if (scenery_ && scenery_->inspection.flare_consumer==2) {flare_gpu_alpha_=false;visibility=int(answer->late_count);}
#endif
        SetRenderState(D3DRS_TEXTUREFACTOR,color);
        invalidate_owned_state();eye_condition(answer);
#ifdef XI12_SCENE_DEBUG
        flare_draw_count_=0;
#endif
        reinterpret_cast<void(__thiscall *)(uintptr_t,int,float,float,float,float,int)>(flare_resource_draw_)
            (resource,visibility,screen.x,screen.y,float(target.width)-screen.x,float(target.height)-screen.y,0);
        flush_ui();eye_condition(nullptr);drawing_flare_=false;
        independent_view_target_=saved_target;ApplyStateBlock(saved_state);
#ifdef XI12_SCENE_DEBUG
        if (flare_trace_ && r_.frame%30==0) log("native: eye-flare-submissions frame=%llu eye=%u groups=%u quads=%u draws=%u color=%08x gpu=%u",r_.frame,eye,unsigned(*reinterpret_cast<const uint8_t *>(resource+0x35)),unsigned(*reinterpret_cast<const uint8_t *>(resource+0x36)),flare_draw_count_,color,unsigned(flare_gpu_alpha_));
#endif
        // Preserve native accumulation order and saturation before the final flash alpha is applied.
        const double x=(double(target.width/2)-screen.x)/double(target.width/2), y=(double(target.height/2)-screen.y)/double(target.height/2);
        const float glare=float((std::max)(0.0,1-sqrt(x*x+y*y)*double(0.6666666865348816f)));
        const auto tint=*reinterpret_cast<const uint32_t *>(element+0x19c);
        struct {uint32_t eye,color;float glare;} input{eye,tint?tint:0x80808080,glare};
#ifdef XI12_SCENE_DEBUG
        if (!flare_gpu_alpha_) {
            const double g=(std::max)(0.0,1-sqrt(x*x+y*y)*double(0.6666666865348816f));
            const double f=g*.5*double(answer->late_count>>3)*(1.0/128);
            auto &prior=flare_reference_tint_[eye];uint32_t out=prior&0xff000000;
            for (unsigned shift=0;shift<24;shift+=8)
                out|=(std::min)(255u,((prior>>shift)&255)+uint32_t(double((input.color>>shift)&255)*f))<<shift;
            prior=out;continue;
        }
#endif
        if (r_.eye_commands) r_.submit();r_.ensure_open();
        r_.transition(flare_tint_buffer_.Get(),flare_tint_state_,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        auto list=r_.list;list->SetPipelineState(flare_tint_pipeline_.Get());list->SetComputeRootSignature(flare_tint_root_.Get());
        list->SetComputeRootShaderResourceView(0,answer->predicate->GetGPUVirtualAddress()+answer->offset);
        list->SetComputeRootUnorderedAccessView(1,flare_tint_buffer_->GetGPUVirtualAddress());
        list->SetComputeRoot32BitConstants(2,3,&input,0);list->Dispatch(1,1,1);
        D3D12_RESOURCE_BARRIER barrier{};barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_UAV;barrier.UAV.pResource=flare_tint_buffer_.Get();list->ResourceBarrier(1,&barrier);
        invalidate_owned_state();
    }
    drawing_flare_=false;flare_answer_=nullptr;independent_view_target_=saved_target;
    ApplyStateBlock(saved_state);flare_restored();invalidate_owned_state();
}
void draw_eye_flare_tint(uintptr_t camera) {
    flush_ui();if (r_.eye_commands) r_.submit();r_.ensure_open();
    r_.transition(flare_tint_buffer_.Get(),flare_tint_state_,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    flare_tint_address_=flare_tint_buffer_->GetGPUVirtualAddress();
#ifdef XI12_SCENE_DEBUG
    if (scenery_ && scenery_->inspection.flare_consumer==2) {
        const auto data=r_.upload(8,4);memcpy(data.cpu,flare_reference_tint_,8);flare_tint_address_=data.gpu;
    }
#endif
    const auto saved_target=independent_view_target_;
    const DWORD saved_state=flare_save();
    SetVertexShader(D3DFVF_XYZRHW|D3DFVF_DIFFUSE);SetPixelShader(0);
    SetRenderState(D3DRS_ZENABLE,FALSE);SetRenderState(D3DRS_ZWRITEENABLE,FALSE);SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE);
    SetRenderState(D3DRS_ALPHATESTENABLE,FALSE);SetRenderState(D3DRS_ALPHABLENDENABLE,TRUE);
    SetRenderState(D3DRS_SRCBLEND,D3DBLEND_SRCALPHA);SetRenderState(D3DRS_DESTBLEND,D3DBLEND_ONE);
    SetRenderState(D3DRS_FOGENABLE,FALSE);SetRenderState(D3DRS_LIGHTING,FALSE);
    SetTextureStageState(0,D3DTSS_COLOROP,D3DTOP_SELECTARG1);SetTextureStageState(0,D3DTSS_COLORARG1,D3DTA_DIFFUSE);
    SetTextureStageState(0,D3DTSS_ALPHAOP,D3DTOP_SELECTARG1);SetTextureStageState(0,D3DTSS_ALPHAARG1,D3DTA_DIFFUSE);
    SetTextureStageState(1,D3DTSS_COLOROP,D3DTOP_DISABLE);
#ifdef XI12_SCENE_DEBUG
    if (flare_trace_ && r_.frame%30==0) log("native: eye-flare-tint frame=%llu native=%08x baseline=%08x mode=%u cpu_reference=%08x,%08x",r_.frame,*reinterpret_cast<const uint32_t *>(camera+0x324),flare_baseline_,unsigned(scenery_->inspection.flare_consumer),flare_reference_tint_[0],flare_reference_tint_[1]);
#endif
    const auto alpha=(std::min)(255u,unsigned(*reinterpret_cast<const uint8_t *>(camera+0x327))*2);
    struct Vertex {float x,y,z,w;uint32_t color;};
    drawing_flare_tint_=true;
    for (unsigned eye=0;eye<2;++eye) {
        SceneryTarget target;DirectX::XMFLOAT4X4 view,projection;
        if (!stereo_.scenery_view(eye,camera_view_,target,view,projection)) continue;
        independent_view_target_=&target;flare_eye_=eye;invalidate_owned_state();
        const Vertex quad[4]{{0,0,0,1,alpha<<24},{float(target.width),0,0,1,alpha<<24},
            {0,float(target.height),0,1,alpha<<24},{float(target.width),float(target.height),0,1,alpha<<24}};
        DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,quad,sizeof(Vertex));flush_ui();
    }
    drawing_flare_tint_=false;independent_view_target_=saved_target;
    ApplyStateBlock(saved_state);flare_restored();invalidate_owned_state();
}
void install_eye_flares(const ClientText &text) {
    if (!cfg_int("native.vr_flare_visibility",1) || (!stereo_.mode && !stereo_.producer.configured()) || r_.glow_root==UINT_MAX) return;
    const auto draw=text.find("83 EC 3C 8D 44 24 10 56 8B F1 57 51 D9 86 38 01 00 00 D8 8E 34 01 00 00 8D 8E F8 00 00 00");
    const auto tint=text.find("83 EC 20 53 55 8B E9 33 DB 38 9D 26 03 00 00 75 14 38 9D 25 03 00 00");
    const auto post=text.find("8B CE E8 ?? ?? ?? ?? A0 ?? ?? ?? ?? 3C 80 73 ?? 8A 8E 22 03 00 00");
    if (!draw || !tint || !post || text.branch(post+2)!=tint ||
        !text.matches(draw+0x10d,"8B 0D ?? ?? ?? ?? D9 80 C4 0D 00 00") ||
        !text.matches(draw+0x143,"FF 92 80 00 00 00") ||
        !text.matches(draw+0x20c,"8D 8E 7F 01 00 00 E8") ||
        !text.matches(tint+0x25b,"6A 14 68 ?? ?? ?? ?? 6A 02 6A 05 E8")) {
        log("native: per-eye flare projection/draw/post contracts unavailable; original path retained");return;
    }
    flare_parent_=text.branch(draw+0x30);flare_camera_=text.branch(draw+0x3d);
    flare_normalize_=text.branch(draw+0xbf);flare_far_=text.branch(draw+0xc4);flare_color_=text.branch(draw+0x22);
    flare_resource_draw_=text.branch(draw+0x2b1);flare_processor_slot_=text.data_operand(draw+0x10f);
    flare_app_slot_=text.matches(flare_far_,"A1 ?? ?? ?? ?? D9 80 E0 02 00 00 C3")?text.data_operand(flare_far_+1):0;
    const auto resource=flare_resource_draw_,viewport=text.branch(resource+0x46);
    // The processor does not exist at install time. Validate its actual vtable
    // cohort once, on first use; do not search for x87 and reject a valid SSE table.
    if (!flare_app_slot_ || !flare_parent_ || !flare_camera_ || !flare_normalize_ || !flare_far_ || !flare_color_ || !resource || !viewport || !flare_processor_slot_ ||
        text.branch(resource+0x63)!=viewport || !text.matches(viewport,"33 C0 8A 81 58 01 00 00 8D 04 40 8D 84 C1 98 00 00 00 C3") ||
        !init_flare_tint()) {
        log("native: per-eye flare helper/GPU contracts unavailable; original path retained");return;
    }
    flare_project_=0;flare_processor_checked_=false;flare_viewport_=viewport;flare_tint_=tint;flare_flash_site_=tint+0x266;
    const uintptr_t sites[3]{resource+0x46,resource+0x63,post+2};
    const uintptr_t hooks[3]{uintptr_t(&flare_viewport),uintptr_t(&flare_viewport),uintptr_t(&flare_tint)};
    for (unsigned i=0;i<3;++i) {
        auto &patch=flare_patches_[i];memcpy(patch.saved,reinterpret_cast<const void *>(sites[i]),5);
        uint8_t code[5]{0xe8};const auto relative=uint32_t(hooks[i]-sites[i]-5);memcpy(code+1,&relative,4);
        if (!game::write_code(sites[i],code,5)) {remove_eye_flares();return;}patch.site=sites[i];
    }
    flare_draw_=draw;
#ifdef XI12_SCENE_DEBUG
    flare_trace_=cfg_int("native.vr_flare_trace",0)!=0;
#endif
    log("native: per-eye flare native projection/admission, LFD rays/sprites and private glare enabled");
}
void remove_eye_flares() {
    for (auto &patch:flare_patches_) if(patch.site) {game::write_code(patch.site,patch.saved,5);patch.site=0;}
    flare_draw_=flare_flash_site_=0;flare_frame_=UINT64_MAX;
}

