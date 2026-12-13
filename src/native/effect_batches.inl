// Camera-facing VuAnm batches bake six vertices per particle in game-view space. Keep
// the native placement/clock once and carry its particle centres into the eye shader.
static inline uintptr_t effect_batch_kind=0,effect_batch_callback=0,effect_batch_callback_site=0;
static inline uint32_t effect_batch_callback_saved=0;
uintptr_t effect_batch_element_=0;
std::vector<DirectX::XMFLOAT3> effect_batch_centres_;
VertexDecl effect_batch_decl_;
D3D12_VERTEX_BUFFER_VIEW effect_batch_view_{};
UINT effect_batch_draw_start_=0;
bool stereo_effect_batch_=false;
uint64_t effect_batch_calls_=0,effect_batch_draws_=0,effect_batch_particles_=0,effect_batch_rejects_=0;

static void __cdecl effect_batch_vertex(uintptr_t matrix,const float *point,uintptr_t element) {
    reinterpret_cast<void(__cdecl *)(uintptr_t,const float *,uintptr_t)>(effect_batch_callback)(matrix,point,element);
    if(auto *self=active_scenery_device;self && self->effect_batch_element_==element) {
        const DirectX::XMFLOAT3 centre{point[0],point[1],point[2]};
        // Exactly the original strip order v0,v0,v1,v2,v3,v3, including degenerates.
        for(unsigned i=0;i<6;++i) self->effect_batch_centres_.push_back(centre);
    }
}
void effect_batch_begin(uintptr_t element) {
    const auto flags=*reinterpret_cast<const uint32_t *>(element+0x10c);
    if(!(flags&1) || (flags&0x1c0)) return;
    effect_batch_element_=element;effect_batch_centres_.clear();++effect_batch_calls_;
    const auto particles=*reinterpret_cast<const int16_t *>(element+0x1d8);
    if(particles>0) effect_batch_centres_.reserve(size_t(particles)*6);
}
void effect_batch_end() {
    effect_batch_particles_+=effect_batch_centres_.size()/6;effect_batch_element_=0;
}
void install_effect_batches(const ClientText &t) {
    const auto kind=t.find("83 EC 10 53 55 8B E9 33 DB 8B 85 04 01 00 00 3B C3 0F 84 ?? ?? ?? ?? 56 8B 30 8A 85 DC 01 00 00");
    const auto site=t.find("55 68 ?? ?? ?? ?? 8D 8D 94 01 00 00 A3 ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B CE 89 44 24 1C");
    const auto callback=site?*reinterpret_cast<const uint32_t *>(site+2):0;
    if(!kind || !site || site<kind || site-kind>0x300 ||
       !t.matches(kind+0x78,"68 52 01 00 00 0F BF 56 02") ||
       !t.matches(kind+0x2c5,"52 6A 01 E8") ||
       !t.matches(callback,"8B 44 24 08 83 EC 0C 8B 08 53 8B 5C 24 14 55 56 8B 35") ||
       !decl_from_fvf(0x152,effect_batch_decl_)) {
        log("native: baked batch eye contract missing; original path retained");return;
    }
    uint64_t hash=1469598103934665603ull;effect_batch_decl_.stream_mask=0;
    for(auto &e:effect_batch_decl_.elems) {
        if(e.reg==3) { e.stream=15;e.offset=0; }
        effect_batch_decl_.stream_mask|=1u<<e.stream;hash=fnv1a(&e,sizeof e,hash);
    }
    effect_batch_decl_.hash=fnv1a(&effect_batch_decl_.rhw,sizeof(effect_batch_decl_.rhw),hash);
    effect_batch_kind=kind;effect_batch_callback=callback;
    effect_batch_callback_site=site+2;effect_batch_callback_saved=callback;
    const uint32_t hook=uint32_t(uintptr_t(&effect_batch_vertex));
    if(!game::write_code(site+2,&hook,4)) { remove_effect_batches();return; }
    stereo_.eye_texcoords=true; // same two camera-to-eye rotations; no larger constant block.
    log("native: baked batch eye orientation installed");
}
void remove_effect_batches() {
    if(effect_batch_callback_site) game::write_code(effect_batch_callback_site,&effect_batch_callback_saved,4);
    effect_batch_kind=effect_batch_callback=effect_batch_callback_site=0;effect_batch_element_=0;
    effect_batch_centres_.clear();effect_batch_decl_={};stereo_effect_batch_=false;
    log("native: baked batch calls=%llu particles=%llu draws=%llu rejected=%llu",effect_batch_calls_,effect_batch_particles_,effect_batch_draws_,effect_batch_rejects_);
}
bool prepare_effect_batch(D3DPRIMITIVETYPE type,UINT primitive_count) {
#ifdef XI12_SCENE_DEBUG
    if(scenery_ && scenery_->inspection.effect_batches==0) return false;
#endif
    if(!effect_batch_element_ || effect_batch_centres_.empty() || up_ || vs_!=0x152 || ps_ ||
       type!=D3DPT_TRIANGLESTRIP || rs_[D3DRS_LIGHTING]) return false;
    // The verified native drawer submits identity WORLD/VIEW and ordinary UVs. Repurposing
    // its unused normal is limited to that contract; unsupported packets keep their original path.
    for(const auto *m:{&xf_[0],&xf_[10]}) for(unsigned r=0;r<4;++r) for(unsigned c=0;c<4;++c)
        if(m->m[r][c]!=(r==c?1.f:0.f)) { ++effect_batch_rejects_;return false; }
    for(unsigned s=0;s<4 && tss_[s][D3DTSS_COLOROP]!=D3DTOP_DISABLE;++s)
        if(tss_[s][D3DTSS_TEXCOORDINDEX]&0xffff0000u) { ++effect_batch_rejects_;return false; }
    const size_t count=effect_batch_centres_.size();
    if(!effect_batch_draw_start_ || size_t(primitive_count)+3>count || !streams_[0].vb || !streams_[0].stride) {
        ++effect_batch_rejects_;return false;
    }
    // Native first vertex is stream base + 1. Preserve that addressing for both inputs.
    const size_t base=effect_batch_draw_start_-1,total=base+count;
    if(total*streams_[0].stride>streams_[0].vb->buf.size) { ++effect_batch_rejects_;return false; }
    const auto bytes=UINT(total*sizeof(DirectX::XMFLOAT3));auto a=r_.upload(bytes,16);
    memcpy(a.cpu+base*sizeof(DirectX::XMFLOAT3),effect_batch_centres_.data(),count*sizeof(DirectX::XMFLOAT3));
    effect_batch_view_={a.gpu,bytes,sizeof(DirectX::XMFLOAT3)};++effect_batch_draws_;
#ifdef XI12_SCENE_DEBUG
    dump_effect_batch(base);
#endif
    return true;
}

#ifdef XI12_SCENE_DEBUG
uint64_t effect_batch_dump_frame_=UINT64_MAX;
void dump_effect_batch(size_t base) {
    if(!dump_ || effect_batch_dump_frame_==r_.frame) return;
    const uint8_t *source=stream_vertices(UINT(base),UINT(effect_batch_centres_.size()));
    if(!source) return;
    const auto path=dll_dir()+L"\\batch-recipe-"+std::to_wstring(r_.frame)+L".json";
    if(FILE *f=_wfopen(path.c_str(),L"w")) {
        fprintf(f,"{\"frame\":%llu,\"element\":%u,\"base\":%zu,\"start\":%u,\"projection\":[",r_.frame,unsigned(effect_batch_element_),base,effect_batch_draw_start_);
        auto matrix=[&](const D3DMATRIX &m) { const float *v=&m._11;for(unsigned i=0;i<16;++i) fprintf(f,"%s%.9g",i?",":"",v[i]); };
        matrix(xf_[1]);fprintf(f,"],\"eye_clip\":[[");matrix(stereo_.clip[0]);fprintf(f,"],[");matrix(stereo_.clip[1]);
        fprintf(f,"]],\"rotation_rows\":[");matrix(stereo_.texture_rotations);fprintf(f,"],\"centres\":[");
        bool first=true;for(const auto &v:effect_batch_centres_) {fprintf(f,"%s[%.9g,%.9g,%.9g]",first?"":",",v.x,v.y,v.z);first=false;}
        fprintf(f,"],\"vertices\":[");first=true;
        for(size_t i=0;i<effect_batch_centres_.size();++i) {float p[3];memcpy(p,source+i*streams_[0].stride,sizeof p);fprintf(f,"%s[%.9g,%.9g,%.9g]",first?"":",",p[0],p[1],p[2]);first=false;}
        fprintf(f,"]}");fclose(f);effect_batch_dump_frame_=r_.frame;
    }
}
#endif
