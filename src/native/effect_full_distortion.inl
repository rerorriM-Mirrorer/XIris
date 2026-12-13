// The full-scene distortion subclasses share one native copy but have different UV offsets.
// Capture each eye at that exact copy, then draw native geometry once into each independent eye.
// No effect interpreter, allocation/history updater or native class drawer is replayed.
static inline uintptr_t full_distortion_kinds[3]{},full_distortion_drawer=0;
static inline DistortionPatch full_distortion_patch{};
uintptr_t full_distortion_element_=0;
unsigned full_distortion_kind_=0;
bool full_distortion_ready_=false,full_distortion_consumer_=false;
bool full_distortion_unsupported_logged_=false;
Image *full_distortion_original_=nullptr;
uint64_t full_distortion_frame_=UINT64_MAX,full_distortion_pairs_=0,full_distortion_draws_=0,full_distortion_rejects_=0;
#ifdef XI12_SCENE_DEBUG
uint64_t full_distortion_dump_frame_[3]{UINT64_MAX,UINT64_MAX,UINT64_MAX};
uint64_t full_distortion_pair_frame_[3]{UINT64_MAX,UINT64_MAX,UINT64_MAX};
uint64_t full_distortion_native_commands_=0,full_distortion_eye_commands_=0;
Microsoft::WRL::ComPtr<IDirect3DTexture8> full_distortion_post_[2];
#endif
Microsoft::WRL::ComPtr<IDirect3DTexture8> full_distortion_source_[2],full_distortion_crop_[2];
std::vector<uint8_t> full_distortion_vertices_;
static void __fastcall full_distortion_copy(uintptr_t stream,void *,int a,int b,int c,int d,int e) {
    reinterpret_cast<void(__thiscall *)(uintptr_t,int,int,int,int,int)>(full_distortion_drawer)(stream,a,b,c,d,e);
    if(auto *self=active_scenery_device;self && self->full_distortion_element_) self->capture_full_distortion();
}
void install_full_distortion(const ClientText &t) {
    const auto helper=t.find("83 EC 10 A1 ?? ?? ?? ?? 53 56 57 D9 80 C4 0D 00 00 83 EC 08");
    const auto model=t.find("83 EC 1C 53 55 56 57 8B F9 89 7C 24 14 8B 87 FC 00 00 00 85 C0");
    const auto morph=t.find("83 EC 08 55 8B E9 56 8B 85 04 01 00 00 85 C0 0F 84 ?? ?? ?? ?? 85 C0");
    const auto ring=t.find("83 EC 2C 53 55 8B E9 56 57 0F BE 85 B4 01 00 00 8D 4C 00 02");
    const auto copy=t.find("8B 0D ?? ?? ?? ?? 6A FF 57 6A 05 6A 02 57 E8 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? 57 57 E8");
    if(!helper || !model || !morph || !ring || !copy || copy<helper || copy-helper>0x400 ||
       t.branch(model+0x16e)!=helper || t.branch(morph+0x79)!=helper || t.branch(ring+0x1ca)!=helper ||
       !t.matches(t.branch(copy+14),"53 56 57 8B F9 E8 ?? ?? ?? ?? 8B D8 C1 E0 05")) {
        log("native: full distortion contract missing; original path retained");return;
    }
    auto &p=full_distortion_patch;p.site=copy+14;p.size=5;memcpy(p.saved.data(),reinterpret_cast<const void *>(p.site),5);
    uint8_t patch[5]{0xe8};const uint32_t rel=uint32_t(uintptr_t(&full_distortion_copy)-p.site-5);memcpy(patch+1,&rel,4);
    full_distortion_drawer=t.branch(p.site);
    if(!game::write_code(p.site,patch,5)) {p={};full_distortion_drawer=0;return;}
    full_distortion_kinds[0]=model;full_distortion_kinds[1]=morph;full_distortion_kinds[2]=ring;
    log("native: full-scene distortion eye recipe installed");
}
void remove_full_distortion() {
    auto &p=full_distortion_patch;if(p.site) {game::write_code(p.site,p.saved.data(),p.size);p={};}
    for(auto &kind:full_distortion_kinds)kind=0;full_distortion_drawer=0;
    full_distortion_element_=0;full_distortion_ready_=full_distortion_consumer_=false;full_distortion_original_=nullptr;
    for(auto &t:full_distortion_source_)t.Reset();for(auto &t:full_distortion_crop_)t.Reset();
    full_distortion_vertices_.clear();
#ifdef XI12_SCENE_DEBUG
    for(auto &t:full_distortion_post_)t.Reset();
#endif
    log("native: full distortion pairs=%llu eye_draws=%llu rejected=%llu",full_distortion_pairs_,full_distortion_draws_,full_distortion_rejects_);
#ifdef XI12_SCENE_DEBUG
    log("native: full distortion actual native_commands=%llu eye_commands=%llu",full_distortion_native_commands_,full_distortion_eye_commands_);
#endif
}
bool full_distortion_begin(uintptr_t element,uintptr_t fn) {
    if(!full_distortion_kinds[0] || !stereo_.mode || independent_view_target_)return false;
#ifdef XI12_SCENE_DEBUG
    if(scenery_ && scenery_->inspection.effect_full_distortion==0)return false;
#endif
    for(unsigned i=0;i<3;++i)if(full_distortion_kinds[i] && fn==full_distortion_kinds[i]) {
        full_distortion_element_=element;full_distortion_kind_=i;full_distortion_ready_=false;return true;
    }
    return false;
}
void full_distortion_end() {
#ifdef XI12_SCENE_DEBUG
    // Explicit draw-dump observation only: exact same-eye pixels before and after this class,
    // including all Ring strips. No other effect class or clock update runs between these images.
    if(dump_ && full_distortion_ready_ && full_distortion_dump_frame_[full_distortion_kind_]==r_.frame &&
       full_distortion_pair_frame_[full_distortion_kind_]!=r_.frame) {
        const auto frame=r_.frame;
        full_distortion_pair_frame_[full_distortion_kind_]=frame;
        for(unsigned eye=0;eye<2;++eye) {
            if(!distortion_texture(full_distortion_post_[eye],stereo_.width,stereo_.height,D3DFMT_A8R8G8B8) ||
               !stereo_.snapshot_eye(eye,static_cast<Texture8 *>(full_distortion_post_[eye].Get())->img))continue;
            for(unsigned stage=0;stage<2;++stage) {
                auto &img=static_cast<Texture8 *>((stage?full_distortion_post_[eye]:full_distortion_source_[eye]).Get())->img;
                if(img.shadow.empty()) {img.shadow.resize(1);img.shadow[0].resize(size_t(img.width)*img.height*4);}
                img.readback(this,0);
                const auto name=dll_dir()+L"\\full-pair-"+std::to_wstring(frame)+L"-"+std::to_wstring(full_distortion_kind_)+L"-"+std::to_wstring(eye)+L"-"+std::to_wstring(stage)+L".bgra";
                if(FILE *f=_wfopen(name.c_str(),L"wb")) {const uint32_t size[2]{img.width,img.height};fwrite(size,8,1,f);fwrite(img.shadow[0].data(),img.shadow[0].size(),1,f);fclose(f);}
            }
        }
        invalidate_owned_state();
    }
#endif
    full_distortion_element_=0;full_distortion_ready_=full_distortion_consumer_=false;full_distortion_original_=nullptr;
}
void capture_full_distortion() {
    full_distortion_ready_=false;
    if(!stereo_selected_ || !stereo_scene_ || !stereo_scene_depth_ || !tex_[0] || !rt_->container || rt_->subresource() ||
       rt_->width()!=256 || rt_->height()!=256 || vs_!=0x144 || ps_ ||
       image_of(tex_[0])!=static_cast<Surface8 *>(stereo_scene_.Get())->img || rs_[D3DRS_ZENABLE] ||
       rs_[D3DRS_ZWRITEENABLE] || rs_[D3DRS_ALPHABLENDENABLE] || tss_[1][D3DTSS_COLOROP]!=D3DTOP_DISABLE ||
       rt_->img->format!=D3DFMT_A8R8G8B8) {++full_distortion_rejects_;return;}
    struct Vertex {float x,y,z,w;DWORD diffuse;float u,v;};D3DMATRIX ident;identity(ident);
    for(unsigned eye=0;eye<2;++eye) {
        SceneryTarget to;DirectX::XMFLOAT4X4 view,projection;
        if(!stereo_.scenery_view(eye,camera_view_,to,view,projection)) {++full_distortion_rejects_;return;}
        uint32_t cw,ch;copy_size(to.width,to.height,cw,ch);   // the game's 256 x 256 at the eye's scale
        if(!distortion_texture(full_distortion_source_[eye],to.width,to.height,D3DFMT_A8R8G8B8) ||
           !distortion_texture(full_distortion_crop_[eye],cw,ch,D3DFMT_A8R8G8B8)) {++full_distortion_rejects_;return;}
        auto &source=static_cast<Texture8 *>(full_distortion_source_[eye].Get())->img;
        if(!stereo_.snapshot_eye(eye,source)) {++full_distortion_rejects_;return;}
        auto &crop=static_cast<Texture8 *>(full_distortion_crop_[eye].Get())->img;
        r_.transition(crop.res,crop.state,D3D12_RESOURCE_STATE_RENDER_TARGET);
        SceneryTarget target;target.width=cw;target.height=ch;target.color=crop.res->GetDesc().Format;target.rtv=crop.rtv_handle(this,0);target.view_id=eye+1;
        const float u0=-.5f/to.width,u1=1+u0,v0=1-.5f/to.height,v1=v0-1;
        const float x=float(cw),y=float(ch);
        const Vertex vertices[4]{{0,0,0,1,0,u0,v0},{x,0,0,1,0,u1,v0},{0,y,0,1,0,u0,v1},{x,y,0,1,0,u1,v1}};
        if(!effect_recipe_draw(target,full_distortion_source_[eye].Get(),ident,xf_[1],0x144,
            [&]{draw_up(D3DPT_TRIANGLESTRIP,2,vertices,sizeof(Vertex));})) {++full_distortion_rejects_;return;}
    }
    full_distortion_original_=rt_->img;full_distortion_frame_=r_.frame;full_distortion_ready_=true;++full_distortion_pairs_;
}
bool full_distortion_consumer(D3DPRIMITIVETYPE type,UINT start,UINT prims,const void *data=nullptr,UINT stride=0) {
    if(independent_view_target_ || !full_distortion_element_ || !full_distortion_ready_ || full_distortion_frame_!=r_.frame ||
       rt_!=stereo_scene_.Get() || ds_!=stereo_scene_depth_.Get() || !prims ||
       image_of(tex_[full_distortion_kind_==0?1:0])!=full_distortion_original_)return false;
    if(vs_!=0x152 || ps_ || rs_[D3DRS_LIGHTING] ||
       (type!=D3DPT_TRIANGLELIST && type!=D3DPT_TRIANGLESTRIP && type!=D3DPT_TRIANGLEFAN)) {
        ++full_distortion_rejects_;
        if(!full_distortion_unsupported_logged_) {
            full_distortion_unsupported_logged_=true;
            log("native: full distortion packet unsupported kind=%u vs=%x ps=%x lighting=%lu; original path retained, reduced eye coverage",full_distortion_kind_,vs_,ps_,rs_[D3DRS_LIGHTING]);
        }
        return false;
    }
    if(data)return stride==36;
    return streams_[0].stride==36 && stream_vertices(start,index_count(type,prims));
}
void finish_full_distortion(D3DPRIMITIVETYPE type,UINT start,UINT prims,const void *data=nullptr) {
    using namespace DirectX;
    const auto count=index_count(type,prims);full_distortion_vertices_.resize(size_t(count)*36);
    const uint8_t *source=data ? static_cast<const uint8_t *>(data)+size_t(start)*36 : stream_vertices(start,count);
    const auto world=XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&xf_[10]));
    const auto view=XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&xf_[0]));
    const auto native=world*view,inverse=XMMatrixInverse(nullptr,XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&camera_view_)));
    const auto flags=*reinterpret_cast<const uint32_t *>(full_distortion_element_+0x10c);
    const float offset=full_distortion_kind_==0?*reinterpret_cast<const float *>(full_distortion_element_+0x194):
        full_distortion_kind_==1?-*reinterpret_cast<const float *>(full_distortion_element_+0x1c0):0;
    const unsigned stage=full_distortion_kind_==0?1:0;
#ifdef XI12_SCENE_DEBUG
    const bool save=dump_ && full_distortion_dump_frame_[full_distortion_kind_]!=r_.frame;
    if(save) {
        full_distortion_dump_frame_[full_distortion_kind_]=r_.frame;
        const auto name=dll_dir()+L"\\full-distortion-"+std::to_wstring(r_.frame)+L"-"+std::to_wstring(full_distortion_kind_)+L".json";
        if(FILE *f=_wfopen(name.c_str(),L"w")) {
            fprintf(f,"{\"frame\":%llu,\"kind\":%u,\"element\":%u,\"offset\":%.9g,\"source_width\":%u,\"source_height\":%u,\"world_view\":[",r_.frame,full_distortion_kind_,unsigned(full_distortion_element_),offset,vp_.Width,vp_.Height);
            XMFLOAT4X4 n;XMStoreFloat4x4(&n,native);for(unsigned i=0;i<16;++i)fprintf(f,"%s%.9g",i?",":"",reinterpret_cast<float *>(&n)[i]);
            fprintf(f,"],\"projection\":[");for(unsigned i=0;i<16;++i)fprintf(f,"%s%.9g",i?",":"",reinterpret_cast<float *>(&xf_[1])[i]);
            fprintf(f,"],\"vertices\":[");for(unsigned i=0;i<count;++i) {const float *v=reinterpret_cast<const float *>(source+size_t(i)*36);fprintf(f,"%s[%.9g,%.9g,%.9g,%.9g,%.9g]",i?",":"",v[0],v[1],v[2],v[7],v[8]);}fprintf(f,"]}");fclose(f);
        }
    }
#endif
    for(unsigned eye=0;eye<2;++eye) {
        SceneryTarget target;XMFLOAT4X4 eye_view,projection,matrix;
        if(!stereo_.scenery_view(eye,camera_view_,target,eye_view,projection)) {++full_distortion_rejects_;continue;}
        const auto delta=inverse*XMLoadFloat4x4(&eye_view);auto m=native*delta;
        if(effect_camera_flags()&4)m=native*effect_camera_map(flags,false,native.r[3],delta);
        else if((flags&1) && !(flags&0x1c0)) {m=native;m.r[3]=XMVector3TransformCoord(native.r[3],delta);}
        XMStoreFloat4x4(&matrix,m);
        const auto uv_matrix=m*XMLoadFloat4x4(&projection);
        memcpy(full_distortion_vertices_.data(),source,size_t(count)*36);
        for(unsigned i=0;i<count;++i) {
            auto *v=reinterpret_cast<float *>(full_distortion_vertices_.data()+size_t(i)*36);
            const auto q=XMVector4Transform(XMVectorSet(v[0]+offset,v[1]+offset,v[2],1),uv_matrix);
            const float w=std::abs(XMVectorGetW(q)),inv=w>0?1.f/w:1.f;
            v[7]=(1+XMVectorGetX(q)*inv)*.5f+.5f/target.width;
            v[8]=(1+XMVectorGetY(q)*inv)*.5f-.5f/target.height;
        }
        if(effect_depth_enabled() && !(flags&0x400000)) {
            const auto p=stereo_.effect_projection(eye,XMVectorGetZ(native.r[3]),matrix._43,
                *reinterpret_cast<const float *>(full_distortion_element_+0x128),effect_depth_rule);
            memcpy(&projection,&p,64);
        }
        if(effect_recipe_draw(target,full_distortion_crop_[eye].Get(),*reinterpret_cast<D3DMATRIX *>(&matrix),
           *reinterpret_cast<D3DMATRIX *>(&projection),0x152,
           [&]{draw_up(type,prims,full_distortion_vertices_.data(),36);},stage))++full_distortion_draws_;
        else ++full_distortion_rejects_;
    }
#ifdef XI12_SCENE_DEBUG
    if(save) {
        for(unsigned i=0;i<3;++i) {
            auto &img=i<2?static_cast<Texture8 *>(full_distortion_crop_[i].Get())->img:*full_distortion_original_;
            if(img.shadow.empty()) {img.shadow.resize(1);img.shadow[0].resize(size_t(img.width)*img.height*4);}
            img.readback(this,0);
            const auto name=dll_dir()+L"\\full-distortion-"+std::to_wstring(full_distortion_dump_frame_[full_distortion_kind_])+L"-"+std::to_wstring(full_distortion_kind_)+L"-"+std::to_wstring(i)+L".bgra";
            if(FILE *f=_wfopen(name.c_str(),L"wb")) {const uint32_t size[2]{img.width,img.height};fwrite(size,8,1,f);fwrite(img.shadow[0].data(),img.shadow[0].size(),1,f);fclose(f);}
        }
        invalidate_owned_state();
    }
#endif
}
