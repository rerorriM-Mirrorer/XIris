// Spells' heat haze in runs (issue 116). Included inside Device.
// Fire IV, Comet, songs and the other effects built on the game's diamond distortion (VuDist) draw it as steps, one a
// particle: a copy of the world into the game's 256 x 256 picture, then a fan reading that picture back over the world.
// Each draw waits on the one before (the copy reads what the last fan wrote), and one Comet makes thousands. The steps are
// held as they come (replay_take, from look_size_game_picture) and drawn at the next draw of another kind, Present, a
// clear, a copy or a lock (replay_flush): each exactly as the game draws it, but recorded from our own state, with one root
// signature, constant block and vertex buffer for the run, set again only where a step differs. Steps that blend nothing
// into the world are left out. And the game's own call for a particle is not made when its walk's last call made the same
// step (the repeat hook below): that step is held again. native.distortion_replay = 0: the game's draws one by one.
// Off in the headset (the eyes draw the scene twice).
struct ReplayVertex { float pos[4]; float uv[2]; uint32_t colour; float fog; };   // the passes' input (32 bytes; fog: 1 none)
struct ReplayCopy {
    Image *picture=nullptr;
    float alpha=0;           // the texture factor's alpha (the picture's alpha)
    float fog=1, fog_colour[3]{};   // its fog (one factor: a screen-pixel draw's depth is its w), 1 none
    ReplayVertex quad[6]{};  // its triangles in the picture's real pixels
};
struct ReplayStep {
    ReplayCopy copy;
    ReplayVertex fan[12]{};  // the fan's four triangles in clip space, as the fixed-function vertex shader puts them
    float alpha=0;           // its texture factor's alpha
    float fog_colour[3]{};
    float sampler=0, alpha_func=0, alpha_ref=0;   // how it reads the picture (address u * 3 + v), its alpha test (0: none)
    D3D12_VIEWPORT vp{}; D3D12_RECT sc{};
    bool still=false;        // it blends nothing into the world (alpha 0 everywhere, or an alpha test that never passes)
};
std::vector<ReplayStep> replay_steps_;
ReplayCopy replay_copy_;     // the last copy, while held without its fan
bool replay_copy_held_=false, replay_took_=false, replay_failed_=false;
bool replay_mixed_=false;    // a held copy filled other texels of the picture than the one before it
std::map<std::string,uint64_t> replay_why_;   // the draws that looked like a step and were not, by reason
uint64_t replay_runs_=0, replay_steps_n_=0, replay_most_=0, replay_still_=0, replay_lost_=0;
Microsoft::WRL::ComPtr<ID3D12RootSignature> replay_root_;
Microsoft::WRL::ComPtr<ID3D12PipelineState> replay_fan_pso_, replay_copy_pso_;
DXGI_FORMAT replay_made_[3]{};   // the formats the passes were made for: world, depth, picture
// This draw's corners (DrawPrimitive's, set around prepare()), and our copy of them out of upload memory
const uint8_t *replay_vertices_=nullptr; UINT replay_stride_=0, replay_prims_=0; D3DPRIMITIVETYPE replay_type_=D3DPT_POINTLIST;
alignas(16) uint8_t replay_corners_[256]{};

static bool replay_on() { static const bool on=cfg_int("native.distortion_replay",1)!=0; return on; }
bool replay_held() const { return replay_copy_held_ || !replay_steps_.empty(); }
// DrawPrimitive's corners from stream 0, where they fit in its buffer (cleared after the draw's prepare()).
void replay_stash(UINT start,D3DPRIMITIVETYPE type,UINT prims) {
    replay_vertices_=replay_on() ? stream_vertices(start,index_count(type,prims)) : nullptr;
    if (replay_vertices_) { replay_stride_=streams_[0].stride; replay_prims_=prims; replay_type_=type; }
}
// The draw's corners, read once out of upload memory (a dynamic buffer's slice: write-combined, a plain read uncached).
const uint8_t *replay_corners() {
    if (!replay_vertices_ || !replay_stride_) return nullptr;
    const size_t n=replay_type_==D3DPT_TRIANGLELIST ? size_t(replay_prims_)*3 : size_t(replay_prims_)+2,size=n*replay_stride_;
    if (size>sizeof replay_corners_) return nullptr;   // (no step's: a step's draws have 6 corners)
    upload_copy(replay_vertices_,replay_corners_,size);
    return replay_corners_;
}
void replay_miss(const char *what) {
    if (++replay_why_[what]==1)   // each reason once, with the draw's states
        log("native: spell distortion: not a step (%s) in frame %llu: blend %lu %lu %lu %lu atest %lu fog %lu %lu %lu z %lu %lu %lu bias %lu "
            "stencil %lu func %lu ops %lu %lu %lu mask %lx fill %lu light %lu cull %lu cwrite %lx vs %lx ps %lx stage0 %lu %lu %lu %lu %lu %lu stage1 %lu "
            "tci %lu ttf %lu address %lu %lu filter %lu %lu %lu alpha func %lu ref %lu",
            what,r_.frame,rs_[D3DRS_ALPHABLENDENABLE],rs_[D3DRS_SRCBLEND],rs_[D3DRS_DESTBLEND],rs_[D3DRS_BLENDOP],rs_[D3DRS_ALPHATESTENABLE],
            rs_[D3DRS_FOGENABLE],rs_[D3DRS_FOGTABLEMODE],rs_[D3DRS_FOGVERTEXMODE],rs_[D3DRS_ZENABLE],rs_[D3DRS_ZWRITEENABLE],rs_[D3DRS_ZFUNC],
            rs_[D3DRS_ZBIAS],rs_[D3DRS_STENCILENABLE],rs_[D3DRS_STENCILFUNC],rs_[D3DRS_STENCILFAIL],rs_[D3DRS_STENCILZFAIL],rs_[D3DRS_STENCILPASS],
            rs_[D3DRS_STENCILWRITEMASK],rs_[D3DRS_FILLMODE],rs_[D3DRS_LIGHTING],rs_[D3DRS_CULLMODE],rs_[D3DRS_COLORWRITEENABLE],vs_,ps_,
            tss_[0][D3DTSS_COLOROP],tss_[0][D3DTSS_COLORARG1],tss_[0][D3DTSS_COLORARG2],tss_[0][D3DTSS_ALPHAOP],tss_[0][D3DTSS_ALPHAARG1],
            tss_[0][D3DTSS_ALPHAARG2],tss_[1][D3DTSS_COLOROP],tss_[0][D3DTSS_TEXCOORDINDEX],tss_[0][D3DTSS_TEXTURETRANSFORMFLAGS],
            tss_[0][D3DTSS_ADDRESSU],tss_[0][D3DTSS_ADDRESSV],tss_[0][D3DTSS_MAGFILTER],tss_[0][D3DTSS_MINFILTER],tss_[0][D3DTSS_MIPFILTER],
            rs_[D3DRS_ALPHAFUNC],rs_[D3DRS_ALPHAREF]);
}
// Stencil that changes nothing: off, or always passing and writing nothing.
bool replay_stencil_inert() const {
    return !rs_[D3DRS_STENCILENABLE] || (rs_[D3DRS_STENCILFUNC]==D3DCMP_ALWAYS && (!(rs_[D3DRS_STENCILWRITEMASK]&0xff) ||
        (rs_[D3DRS_STENCILFAIL]==D3DSTENCILOP_KEEP && rs_[D3DRS_STENCILZFAIL]==D3DSTENCILOP_KEEP && rs_[D3DRS_STENCILPASS]==D3DSTENCILOP_KEEP)));
}
// The fixed-function fog factor at view depth `fd` (pipeline.cpp's vertex shader; 1 none). Table or vertex fog alike;
// neither: the specular alpha, 0 here (the steps' corners carry no specular).
float replay_fog(float fd) const {
    if (!rs_[D3DRS_FOGENABLE]) return 1;
    const DWORD table=rs_[D3DRS_FOGTABLEMODE],mode=table!=D3DFOG_NONE ? table : rs_[D3DRS_FOGVERTEXMODE];
    if (mode==D3DFOG_NONE) return 0;
    const float start=f32(rs_[D3DRS_FOGSTART]),end=f32(rs_[D3DRS_FOGEND]),density=f32(rs_[D3DRS_FOGDENSITY]);
    const auto sat=[](float x){ return x<0 ? 0.f : x>1 ? 1.f : x; };
    if (mode==D3DFOG_EXP) return sat(std::exp(-density*fd));
    if (mode==D3DFOG_EXP2) return sat(std::exp(-(density*fd)*(density*fd)));
    return end!=start ? sat((end-fd)/(end-start)) : fd<start ? 1.f : 0.f;
}
bool replay_sampling(bool mirrored) const {   // stage 0 reads its own coordinates, bilinear, mirrored (or wrapped or clamped)
    const auto ok=[&](DWORD a){ return a==D3DTADDRESS_MIRROR || (!mirrored && (a==D3DTADDRESS_WRAP || a==D3DTADDRESS_CLAMP)); };
    return !tss_[0][D3DTSS_TEXCOORDINDEX] && !(tss_[0][D3DTSS_TEXTURETRANSFORMFLAGS]&D3DTTFF_PROJECTED) && ok(tss_[0][D3DTSS_ADDRESSU]) &&
        ok(tss_[0][D3DTSS_ADDRESSV]) && tss_[0][D3DTSS_MAGFILTER]==D3DTEXF_LINEAR && tss_[0][D3DTSS_MINFILTER]==D3DTEXF_LINEAR;
}
// Stage 0's coordinates as the fixed-function vertex shader gives them: through the texture matrix when it has one.
void replay_uv(float *uv) const {
    if (!tss_[0][D3DTSS_TEXTURETRANSFORMFLAGS]) return;
    const D3DMATRIX &m=xf_[2]; const float u=uv[0],v=uv[1];
    uv[0]=u*m._11+v*m._21+m._31; uv[1]=u*m._12+v*m._22+m._32;
}
// The alpha test on one alpha (pipeline.cpp's emit_alpha_test): true when it passes.
bool replay_alpha_passes(float alpha) const {
    const DWORD f=rs_[D3DRS_ALPHATESTENABLE] ? rs_[D3DRS_ALPHAFUNC] : 0;
    if (!f || f==D3DCMP_ALWAYS) return true;
    const float a=std::floor((std::min)(1.f,(std::max)(0.f,alpha))*255+.5f),r=float(rs_[D3DRS_ALPHAREF]&0xff);
    switch (f) {
    case D3DCMP_LESS: return a<r; case D3DCMP_EQUAL: return a==r; case D3DCMP_LESSEQUAL: return a<=r;
    case D3DCMP_GREATER: return a>r; case D3DCMP_NOTEQUAL: return a!=r; case D3DCMP_GREATEREQUAL: return a>=r;
    default: return false;
    }
}

// The copy into the game's picture (corners `v`): nullptr when it is a step's (else why not), `c` filled.
const char *replay_copy(const uint8_t *v,ReplayCopy &c) {
    Image *pic=rt_->img;
    if (vs_!=(D3DFVF_XYZRHW|D3DFVF_DIFFUSE|D3DFVF_TEX1) || ps_) return "copy: shaders";
    if (!v || replay_stride_<28 || replay_prims_!=2 || (replay_type_!=D3DPT_TRIANGLELIST && replay_type_!=D3DPT_TRIANGLESTRIP)) return "copy: its triangles";
    if (vp_.X || vp_.Y || vp_.Width!=pic->width || vp_.Height!=pic->height || !pic->res) return "copy: viewport";
    if (rs_[D3DRS_ALPHABLENDENABLE]) return "copy: blending";
    if (!replay_alpha_passes(float(rs_[D3DRS_TEXTUREFACTOR]>>24)/255.f)) return "copy: its alpha fails the alpha test";
    if (rs_[D3DRS_ZENABLE]) return "copy: depth test";
    if (!replay_stencil_inert()) return "copy: stencil";
    if ((rs_[D3DRS_COLORWRITEENABLE]&15)!=15 || rs_[D3DRS_FILLMODE]!=D3DFILL_SOLID) return "copy: colour mask or fill";
    if (tss_[0][D3DTSS_COLOROP]!=D3DTOP_SELECTARG1 || tss_[0][D3DTSS_COLORARG1]!=D3DTA_TEXTURE ||
        tss_[0][D3DTSS_ALPHAOP]!=D3DTOP_SELECTARG2 || tss_[0][D3DTSS_ALPHAARG2]!=D3DTA_TFACTOR || !replay_sampling(true) ||
        tss_[1][D3DTSS_COLOROP]!=D3DTOP_DISABLE) return "copy: texture stages";
    const UINT n=replay_type_==D3DPT_TRIANGLELIST?6:4;
    float pos[6][2],uv[6][2],rhw[6];
    for (UINT i=0;i<n;++i) {
        const uint8_t *p=v+size_t(i)*replay_stride_;
        float f[4]; memcpy(f,p,16); memcpy(uv[i],p+20,8); replay_uv(uv[i]);
        pos[i][0]=f[0]; pos[i][1]=f[1]; rhw[i]=f[3];
        if (!std::isfinite(f[0]) || !std::isfinite(f[1]) || !std::isfinite(uv[i][0]) || !std::isfinite(uv[i][1])) return "copy: a corner not finite";
    }
    // the world's uv over the picture: affine (the same w at every corner, drawn here with none), checked at every corner
    const float dx1=pos[1][0]-pos[0][0],dy1=pos[1][1]-pos[0][1],dx2=pos[2][0]-pos[0][0],dy2=pos[2][1]-pos[0][1];
    const float det=dx1*dy2-dx2*dy1;
    if (std::abs(det)<1e-3f) return "copy: its corners in a line";
    float map[6];
    for (UINT a=0;a<2;++a) {
        const float d1=uv[1][a]-uv[0][a],d2=uv[2][a]-uv[0][a];
        const float ka=(d1*dy2-d2*dy1)/det,kb=(dx1*d2-dx2*d1)/det;
        map[a*3]=ka; map[a*3+1]=kb; map[a*3+2]=uv[0][a]-ka*pos[0][0]-kb*pos[0][1];
    }
    for (UINT i=0;i<n;++i) {
        if (!(std::abs(rhw[i]-rhw[0])<=1e-6f*std::abs(rhw[0]))) return "copy: not flat";
        for (UINT a=0;a<2;++a)
            if (!(std::abs(map[a*3]*pos[i][0]+map[a*3+1]*pos[i][1]+map[a*3+2]-uv[i][a])<2e-5f)) return "copy: not affine";
    }
    c.picture=pic; c.alpha=float(rs_[D3DRS_TEXTUREFACTOR]>>24)/255.f;
    c.fog=replay_fog(std::abs(rhw[0]!=0 ? 1/rhw[0] : 1.f)); color4(rs_[D3DRS_FOGCOLOR],c.fog_colour);
    // a game pixel x lands at x * scale + 0.5 real pixels (pipeline.cpp's screen-pixel mapping with device.cpp's viewport)
    const float scale[2]{float(pic->real_width())/float(pic->width),float(pic->real_height())/float(pic->height)};
    static const UINT strip[6]{0,1,2,2,1,3};
    for (UINT k=0;k<6;++k) {
        const UINT i=n==6?k:strip[k];
        c.quad[k]={{pos[i][0]*scale[0]+.5f,pos[i][1]*scale[1]+.5f,0,1},{uv[i][0],uv[i][1]},0,1};
    }
    return nullptr;
}

// The fan reading the held copy back over the world (corners `v`): nullptr when it is a step's (else why not), `s` filled.
const char *replay_fan(const uint8_t *v,ReplayStep &s) {
    Image *w=rt_->img,*d=ds_?ds_->img:nullptr;
    if (d!=world_depth_ || !w->res || !d->res || d->real_width()<w->real_width() || d->real_height()<w->real_height()) return "fan: its depth";
    if (vs_!=(D3DFVF_XYZ|D3DFVF_DIFFUSE|D3DFVF_TEX1) || ps_ || sun_draw_mask_) return "fan: shaders";
    if (!v || replay_stride_<24 || replay_type_!=D3DPT_TRIANGLEFAN || replay_prims_!=4) return "fan: its triangles";
    if (!rs_[D3DRS_ALPHABLENDENABLE] || rs_[D3DRS_SRCBLEND]!=D3DBLEND_SRCALPHA || rs_[D3DRS_DESTBLEND]!=D3DBLEND_INVSRCALPHA ||
        rs_[D3DRS_BLENDOP]!=D3DBLENDOP_ADD) return "fan: blending";
    if (rs_[D3DRS_LIGHTING]) return "fan: lighting";
    if (rs_[D3DRS_ZENABLE]!=D3DZB_TRUE || rs_[D3DRS_ZWRITEENABLE] || rs_[D3DRS_ZFUNC]!=D3DCMP_LESSEQUAL || rs_[D3DRS_ZBIAS]) return "fan: depth states";
    if (!replay_stencil_inert()) return "fan: stencil";
    if (rs_[D3DRS_CULLMODE]!=D3DCULL_NONE || (rs_[D3DRS_COLORWRITEENABLE]&15)!=15 || rs_[D3DRS_FILLMODE]!=D3DFILL_SOLID) return "fan: raster states";
    if (tss_[0][D3DTSS_COLOROP]!=D3DTOP_MODULATE2X || tss_[0][D3DTSS_COLORARG1]!=D3DTA_TEXTURE || (tss_[0][D3DTSS_COLORARG2]!=D3DTA_DIFFUSE && tss_[0][D3DTSS_COLORARG2]!=D3DTA_CURRENT) ||   // diffuse, or current (the same on stage 0)
        tss_[0][D3DTSS_ALPHAOP]!=D3DTOP_MODULATE4X || tss_[0][D3DTSS_ALPHAARG1]!=D3DTA_DIFFUSE || tss_[0][D3DTSS_ALPHAARG2]!=D3DTA_TFACTOR ||
        tss_[1][D3DTSS_COLOROP]!=D3DTOP_DISABLE) return "fan: texture stages";
    if (!replay_sampling(false)) return "fan: its picture's sampling";
    // where the fixed-function path puts it: world, view and projection, half a real pixel and the camera shift (device.cpp
    // VSCommon), the game's viewport at the picture's real size (bind_targets)
    const float sx=look_scale(w->res_w,w->width),sy=look_scale(w->res_h,w->height);
    D3D12_VIEWPORT vp{vp_.X*sx,vp_.Y*sy,vp_.Width*sx,vp_.Height*sy,vp_.MinZ,vp_.MaxZ};
    if (vp.MaxDepth<vp.MinDepth) std::swap(vp.MaxDepth,vp.MinDepth);
    const D3D12_RECT sc{look_map(LONG(vp_.X),w->res_w,w->width,false),look_map(LONG(vp_.Y),w->res_h,w->height,false),
        look_map(LONG(vp_.X+vp_.Width),w->res_w,w->width,true),look_map(LONG(vp_.Y+vp_.Height),w->res_h,w->height,true)};
    const float hp[2]{(1.f+2*shift_bound_[0])/(float((std::max)(1ul,vp_.Width))*sx),-(1.f+2*shift_bound_[1])/(float((std::max)(1ul,vp_.Height))*sy)};
    using namespace DirectX;
    D3DMATRIX wvm; mul(xf_[10],xf_[0],wvm);
    const XMMATRIX wv=XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&wvm)),pr=XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&xf_[1]));
    ReplayVertex fan[6];
    for (UINT i=0;i<6;++i) {
        const uint8_t *p=v+size_t(i)*replay_stride_;
        float xyz[3],uv[2]; uint32_t colour; memcpy(xyz,p,12); memcpy(&colour,p+12,4); memcpy(uv,p+16,8); replay_uv(uv);
        const XMVECTOR view=XMVector4Transform(XMVectorSet(xyz[0],xyz[1],xyz[2],1),wv);
        XMFLOAT4 q; XMStoreFloat4(&q,XMVector4Transform(view,pr));
        if (!(q.w>1e-6f) || !std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z) || !std::isfinite(uv[0]) || !std::isfinite(uv[1]))
            return "fan: a corner behind the camera";
        q.x+=hp[0]*q.w; q.y+=hp[1]*q.w;
        fan[i]={{q.x,q.y,q.z,q.w},{uv[0],uv[1]},colour,replay_fog(std::abs(XMVectorGetZ(view)))};
    }
    static const UINT tri[12]{0,1,2,0,2,3,0,3,4,0,4,5};
    for (UINT k=0;k<12;++k) s.fan[k]=fan[tri[k]];
    s.alpha=float(rs_[D3DRS_TEXTUREFACTOR]>>24)/255.f; s.vp=vp; s.sc=sc; color4(rs_[D3DRS_FOGCOLOR],s.fog_colour);
    const auto mode=[](DWORD x){ return x==D3DTADDRESS_WRAP ? 0 : x==D3DTADDRESS_CLAMP ? 2 : 1; };
    s.sampler=float(mode(tss_[0][D3DTSS_ADDRESSU])*3+mode(tss_[0][D3DTSS_ADDRESSV]));
    if (rs_[D3DRS_ALPHATESTENABLE] && rs_[D3DRS_ALPHAFUNC]!=D3DCMP_ALWAYS) { s.alpha_func=float(rs_[D3DRS_ALPHAFUNC]); s.alpha_ref=float(rs_[D3DRS_ALPHAREF]&0xff); }
    // A pixel's alpha lies between its corners' (interpolated), times the factor, times 4 (MODULATE4X): under 8/4096
    // everywhere it reaches the blend as 0 (the card: (floor(a * 4096) * 255 + 2047) >> 12), and the blend leaves the
    // world as it was, (S * 0 + D * 255 + 127) / 255 = D (as measured on an NVIDIA card). (9/4096 still
    // makes 0: the one below it is the margin for the interpolation's rounding.)
    float most=0;
    for (UINT i=0;i<6;++i) most=(std::max)(most,float(fan[i].colour>>24)/255.f);
    const float a=(std::min)(1.f,(std::max)(0.f,most*s.alpha*4));
    s.still=a*4096<8 || s.alpha_func==float(D3DCMP_NEVER);
    return nullptr;
}

// From look_size_game_picture, before this draw binds anything: true when it is held (not drawn now).
bool replay_take(bool into) {
    if (!replay_on() || replay_failed_) return false;
    replay_hooks();
    if (stereo_.mode || independent_view_target_ || !world_picture_ || !world_depth_) { replay_flush(); return false; }
    if (into && image_of(tex_[0])==world_picture_) {
        ReplayCopy c;
        if (const char *why=replay_copy(replay_corners(),c)) { replay_miss(why); replay_flush(); return false; }
        // A run binds one picture. Its copies may fill other parts of it (each song particle fills its own); the steps are
        // drawn in the game's order all the same.
        if (replay_held() && c.picture!=replay_copy_.picture) replay_flush();
        if (replay_held()) for (UINT k=0;k<6 && !replay_mixed_;++k) replay_mixed_=memcmp(c.quad[k].pos,replay_copy_.quad[k].pos,sizeof c.quad[k].pos)!=0;
        if (!replay_held() && !replay_prepare(c.picture)) { replay_failed_=true; log("native: spell distortion: its passes could not be made; the game's draws instead"); return false; }
        replay_copy_=c; replay_copy_held_=true;
        return true;
    }
    if (!into && replay_copy_held_ && rt_->img==world_picture_ && image_of(tex_[0])==replay_copy_.picture) {
        ReplayStep s;
        if (const char *why=replay_fan(replay_corners(),s)) { replay_miss(why); replay_flush(); return false; }
        s.copy=replay_copy_; replay_copy_held_=false;
        replay_steps_.push_back(s);
        return true;
    }
    replay_flush();
    return false;
}

bool replay_prepare(Image *picture) {
    Image *w=world_picture_,*d=world_depth_;
    if (!w || !w->res || !d || !d->res || !picture || !picture->res) return false;
    const DXGI_FORMAT f[3]{w->res->GetDesc().Format,res_dsv_format(d),picture->res->GetDesc().Format};
    if (replay_fan_pso_ && !memcmp(f,replay_made_,sizeof f)) return true;
    if (!replay_root_) {
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,2,0,0,0};   // the world, the game's picture
        D3D12_ROOT_PARAMETER p[2]{};
        p[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[0].Constants={0,0,20}; p[0].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
        p[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[1].DescriptorTable={1,&range}; p[1].ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
        // as the game's copy: bilinear, mirrored, the one level (s0); the fan's own way, by address u * 3 + v (s1-s9)
        static const D3D12_TEXTURE_ADDRESS_MODE modes[3]{D3D12_TEXTURE_ADDRESS_MODE_WRAP,D3D12_TEXTURE_ADDRESS_MODE_MIRROR,D3D12_TEXTURE_ADDRESS_MODE_CLAMP};
        D3D12_STATIC_SAMPLER_DESC sd[10]{};
        for (UINT k=0;k<10;++k) {
            sd[k].Filter=D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT; sd[k].MaxAnisotropy=1; sd[k].ComparisonFunc=D3D12_COMPARISON_FUNC_NEVER;
            sd[k].ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL; sd[k].ShaderRegister=k; sd[k].MaxLOD=D3D12_FLOAT32_MAX;
            sd[k].AddressU=k ? modes[(k-1)/3] : D3D12_TEXTURE_ADDRESS_MODE_MIRROR; sd[k].AddressV=k ? modes[(k-1)%3] : D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
            sd[k].AddressW=D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
        }
        const D3D12_ROOT_SIGNATURE_DESC desc{2,p,10,sd,D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        Microsoft::WRL::ComPtr<ID3DBlob> blob,error;
        if (FAILED(D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error)) ||
            FAILED(r_.dev->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&replay_root_)))) return false;
    }
    const D3D12_INPUT_ELEMENT_DESC layout[4]{{"POS",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"UV",0,DXGI_FORMAT_R32G32_FLOAT,0,16,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"COL",0,DXGI_FORMAT_B8G8R8A8_UNORM,0,24,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"FOG",0,DXGI_FORMAT_R32_FLOAT,0,28,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
    p.pRootSignature=replay_root_.Get(); p.SampleMask=UINT_MAX; p.SampleDesc.Count=1; p.NumRenderTargets=1; p.InputLayout={layout,4};
    p.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID; p.RasterizerState.CullMode=D3D12_CULL_MODE_NONE; p.RasterizerState.DepthClipEnable=TRUE;
    p.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    auto &bt=p.BlendState.RenderTarget[0];
    bt.RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_ALL;
    // the fan: over the world by its alpha (colour and alpha alike, as Pipeline::get), tested against the world's depth
    p.VS={kReplayVsFan,sizeof kReplayVsFan}; p.PS={kReplayPsFan,sizeof kReplayPsFan};
    p.RTVFormats[0]=f[0]; p.DSVFormat=f[1];
    bt.BlendEnable=TRUE; bt.SrcBlend=bt.SrcBlendAlpha=D3D12_BLEND_SRC_ALPHA; bt.DestBlend=bt.DestBlendAlpha=D3D12_BLEND_INV_SRC_ALPHA;
    bt.BlendOp=bt.BlendOpAlpha=D3D12_BLEND_OP_ADD;
    p.DepthStencilState.DepthEnable=TRUE; p.DepthStencilState.DepthWriteMask=D3D12_DEPTH_WRITE_MASK_ZERO;
    p.DepthStencilState.DepthFunc=D3D12_COMPARISON_FUNC_LESS_EQUAL;
    replay_fan_pso_.Reset(); replay_copy_pso_.Reset();
    if (FAILED(r_.dev->CreateGraphicsPipelineState(&p,IID_PPV_ARGS(&replay_fan_pso_)))) return false;
    // the copy into the picture: straight
    bt.BlendEnable=FALSE; p.DepthStencilState=D3D12_DEPTH_STENCIL_DESC{}; p.DSVFormat=DXGI_FORMAT_UNKNOWN;
    p.VS={kReplayVsCopy,sizeof kReplayVsCopy}; p.PS={kReplayPsCopy,sizeof kReplayPsCopy}; p.RTVFormats[0]=f[2];
    if (FAILED(r_.dev->CreateGraphicsPipelineState(&p,IID_PPV_ARGS(&replay_copy_pso_)))) { replay_fan_pso_.Reset(); return false; }
    memcpy(replay_made_,f,sizeof f);
    log("native: spell distortion: passes made (world %u, depth %u, picture %u)",unsigned(f[0]),unsigned(f[1]),unsigned(f[2]));
    return true;
}
// A step's constants (distort_replay.hlsl's cbuffer Step); `pic` the picture's real size.
static void replay_constants(const ReplayCopy &c,const ReplayStep *s,UINT pw,UINT ph,float (&k)[20]) {
    const float x[20]{c.alpha,s ? s->alpha : 0.f,0,0, float(pw),float(ph),0,0, c.fog_colour[0],c.fog_colour[1],c.fog_colour[2],c.fog,
        s ? s->fog_colour[0] : 0.f,s ? s->fog_colour[1] : 0.f,s ? s->fog_colour[2] : 0.f,s ? s->sampler : 0.f, s ? s->alpha_func : 0.f,s ? s->alpha_ref : 0.f,0,0};
    memcpy(k,x,sizeof x);
}
// A copy with no fan after it: into its picture from the world as it is now.
void replay_copy_from(const ReplayCopy &c,Image *w) {
    const UploadAlloc q=r_.upload(sizeof c.quad,256);
    if (!q.cpu) { ++replay_lost_; return; }
    memcpy(q.cpu,c.quad,sizeof c.quad);
    r_.transition(w->res,w->state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    r_.transition(c.picture->res,c.picture->state,D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto *l=r_.list; Image *pic=c.picture;
    const D3D12_CPU_DESCRIPTOR_HANDLE views[2]{r_.srv_cpu.at(w->srv),r_.srv_cpu.at(pic->srv)},rtv=pic->rtv_handle(this,0);
    const UINT pw=pic->real_width(),ph=pic->real_height();
    const D3D12_VIEWPORT v{0,0,float(pw),float(ph),0,1}; const D3D12_RECT sc{0,0,LONG(pw),LONG(ph)};
    float k[20]; replay_constants(c,nullptr,pw,ph,k);
    l->SetGraphicsRootSignature(replay_root_.Get()); l->SetGraphicsRootDescriptorTable(1,r_.gpu_srv_table(views,2));
    l->OMSetRenderTargets(1,&rtv,FALSE,nullptr); l->RSSetViewports(1,&v); l->RSSetScissorRects(1,&sc);
    l->SetPipelineState(replay_copy_pso_.Get()); l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    l->SetGraphicsRoot32BitConstants(0,20,k,0);
    const D3D12_VERTEX_BUFFER_VIEW view{q.gpu,UINT(sizeof c.quad),UINT(sizeof(ReplayVertex))}; l->IASetVertexBuffers(0,1,&view);
    l->DrawInstanced(6,1,0,0);
}
// The steps as the game draws them: each step's copy into `pic` from `w`, then its fan read from `pic` blended over `w`
// with the world's depth tested, both in place. False when not drawn (no room for the vertices).
bool replay_draw(const std::vector<ReplayStep> &steps,Image *w,Image *pic) {
    // the vertices first (a step's copy quad, then its fan: 18), a distinct step's once, in pieces of 64 KB at most
    constexpr UINT per=UINT(sizeof(ReplayVertex))*18,most=65536/per;
    std::vector<UINT> first(steps.size());   // a step's first vertex in its piece
    std::vector<D3D12_GPU_VIRTUAL_ADDRESS> piece(steps.size());
    UploadAlloc a{}; UINT used=most;
    for (size_t i=0;i<steps.size();++i) {
        if (i && !memcmp(steps[i].fan,steps[i-1].fan,sizeof steps[i].fan) && !memcmp(steps[i].copy.quad,steps[i-1].copy.quad,sizeof steps[i].copy.quad)) {
            first[i]=first[i-1]; piece[i]=piece[i-1]; continue;
        }
        if (used==most) { a=r_.upload(UINT64(per)*most,256); used=0; if (!a.cpu) return false; }
        uint8_t *at=a.cpu+SIZE_T(per)*used;
        memcpy(at,steps[i].copy.quad,sizeof steps[i].copy.quad); memcpy(at+sizeof steps[i].copy.quad,steps[i].fan,sizeof steps[i].fan);
        first[i]=used*18; piece[i]=a.gpu; ++used;
    }
    r_.ensure_open();
    auto *l=r_.list;
    l->SetGraphicsRootSignature(replay_root_.Get()); l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D12_CPU_DESCRIPTOR_HANDLE views[2]{r_.srv_cpu.at(w->srv),r_.srv_cpu.at(pic->srv)};
    l->SetGraphicsRootDescriptorTable(1,r_.gpu_srv_table(views,2));
    r_.transition(world_depth_->res,world_depth_->state,D3D12_RESOURCE_STATE_DEPTH_WRITE);
    const D3D12_CPU_DESCRIPTOR_HANDLE to_pic=pic->rtv_handle(this,0),to_world=w->rtv_handle(this,0),depth=world_depth_->dsv_handle(this);
    const UINT pw=pic->real_width(),ph=pic->real_height();
    const D3D12_VIEWPORT pv{0,0,float(pw),float(ph),0,1}; const D3D12_RECT ps{0,0,LONG(pw),LONG(ph)};
    float set[20]{}; bool any=false; D3D12_GPU_VIRTUAL_ADDRESS bound=0;
    for (size_t i=0;i<steps.size();++i) {
        const ReplayStep &s=steps[i];
        float c[20]; replay_constants(s.copy,&s,pw,ph,c);
        if (!any || memcmp(c,set,sizeof c)) { l->SetGraphicsRoot32BitConstants(0,20,c,0); memcpy(set,c,sizeof c); any=true; }
        if (piece[i]!=bound) { const D3D12_VERTEX_BUFFER_VIEW vb{piece[i],per*most,UINT(sizeof(ReplayVertex))}; l->IASetVertexBuffers(0,1,&vb); bound=piece[i]; }
        D3D12_RESOURCE_BARRIER b[2]{}; UINT n=0;
        const auto turn=[&](Image *x,D3D12_RESOURCE_STATES state){
            if (x->state==state) return;
            b[n].Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b[n].Transition={x->res,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,x->state,state};
            x->state=state; ++n;
        };
        turn(w,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE); turn(pic,D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (n) { l->ResourceBarrier(n,b); n=0; }
        l->OMSetRenderTargets(1,&to_pic,FALSE,nullptr); l->RSSetViewports(1,&pv); l->RSSetScissorRects(1,&ps);
        l->SetPipelineState(replay_copy_pso_.Get()); l->DrawInstanced(6,1,first[i],0);
        turn(pic,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE); turn(w,D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (n) l->ResourceBarrier(n,b);
        l->OMSetRenderTargets(1,&to_world,FALSE,&depth); l->RSSetViewports(1,&s.vp); l->RSSetScissorRects(1,&s.sc);
        l->SetPipelineState(replay_fan_pso_.Get()); l->DrawInstanced(12,1,first[i]+6,0);
    }
    return true;
}

// The repeat hook. VuDist (FFXiMain 0x10043120 in build 0x6A7297F5) walks its particles and calls the diamond's drawer
// once a particle (0x100430e0: the element's matrix moved to the particle's point, then the drawer 0x10042700, which
// puts the element's own matrix back first): every call of a walk makes the same step. A call the same as the last in
// the same walk (same element, the last call made exactly one held step and nothing came between) is not made; its
// step is held again (each still changes the world, so each is still drawn).
static inline game::Detour replay_walk_patch_, replay_particle_patch_;
static inline Device *replay_device_=nullptr;
uint64_t replay_walk_=0, replay_rep_walk_=UINT64_MAX, replay_flushes_=0, replay_rep_flushes_=0, replay_repeats_=0;
uintptr_t replay_rep_element_=0; size_t replay_rep_size_=0;
static uint32_t __fastcall replay_walk_hook(uintptr_t element,void *) {
    if (Device *d=replay_device_) ++d->replay_walk_;
    const uint32_t r=reinterpret_cast<uint32_t(__thiscall *)(uintptr_t)>(replay_walk_patch_.trampoline)(element);
    if (Device *d=replay_device_) ++d->replay_walk_;   // (a repeat never spans two walks)
    return r;
}
static uint32_t __cdecl replay_particle_hook(uintptr_t matrix,const float *pos,uintptr_t element) {
    Device *d=replay_device_;
    if (d && d->replay_same_call(element)) { d->replay_repeat(); return 0; }   // (the walker reads nothing back)
    const size_t before=d ? d->replay_steps_.size() : 0; const uint64_t flushes=d ? d->replay_flushes_ : 0;
    const uint32_t r=reinterpret_cast<uint32_t(__cdecl *)(uintptr_t,const float *,uintptr_t)>(replay_particle_patch_.trampoline)(matrix,pos,element);
    if (d) d->replay_called(element,before,flushes);
    return r;
}
bool replay_same_call(uintptr_t element) const {
    // (not the particle's point: the drawer moves the element's matrix back from its own copy, +0x60 to +0xa0 in
    // 0x10045d50, over the point the call wrote at +0xd0; every call of a walk made the same step in an audit of 3 million)
    return replay_rep_walk_==replay_walk_ && element==replay_rep_element_ &&
        replay_steps_.size()==replay_rep_size_ && replay_flushes_==replay_rep_flushes_ && !replay_copy_held_ && replay_rep_size_;
}
void replay_repeat() { const ReplayStep s=replay_steps_.back(); replay_steps_.push_back(s); ++replay_rep_size_; ++replay_repeats_; }
void replay_called(uintptr_t element,size_t before,uint64_t flushes) {
    if (replay_flushes_==flushes && replay_steps_.size()==before+1 && !replay_copy_held_) {   // the call made exactly one held step
        replay_rep_walk_=replay_walk_; replay_rep_element_=element; replay_rep_size_=replay_steps_.size(); replay_rep_flushes_=replay_flushes_;
    }
    else replay_rep_walk_=UINT64_MAX;
}
void replay_hooks() {   // once, from the first draw the replay sees
    static bool tried=false;
    if (tried) return;
    tried=true;
    const ClientText t=ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
    const uintptr_t walk=t.find("51 A1 ?? ?? ?? ?? 53 8B D9 55 8B 88 90 0A 00 00 56 57 8B AC 88 10 0A 00 00");
    const uintptr_t particle=walk && t.matches(walk+0x3b,"68") ? *reinterpret_cast<const uint32_t *>(walk+0x3c) : 0;
    if (!particle || !t.matches(walk+0x40,"8D 8B 98 01 00 00 E8") ||
        !t.matches(particle,"56 8B 74 24 10 8B CE E8 ?? ?? ?? ?? 8B 44 24 0C 8B 08 89 8E D0 00 00 00 8B 50 04 89 96 D4 00 00 00 8B 40 08 89 86 D8 00 00 00 8B CE 5E E9")) {
        log("native: spell distortion: VuDist's walk not found; each particle's call made"); return;
    }
    replay_device_=this;
    if (!game::install(replay_walk_patch_,walk,reinterpret_cast<void *>(&replay_walk_hook),6) ||
        !game::install(replay_particle_patch_,particle,reinterpret_cast<void *>(&replay_particle_hook),5)) {
        game::remove(replay_walk_patch_); replay_device_=nullptr; log("native: spell distortion: could not hook VuDist; each particle's call made"); return;
    }
    log("native: spell distortion: VuDist at %08x, its particle call at %08x",unsigned(walk),unsigned(particle));
}

// Draws what is held: before anything else reads or writes the world or the picture.
void replay_flush() {
    if (!replay_held()) return;
    ++replay_flushes_;
    std::vector<ReplayStep> steps; steps.swap(replay_steps_);
    bool dangling=replay_copy_held_;
    const bool mixed=replay_mixed_;
    replay_copy_held_=false; replay_mixed_=false;
    Image *w=world_picture_;
    if (!w || !w->res || !world_depth_ || !world_depth_->res) { replay_lost_+=steps.size(); return; }
    r_.ensure_open();
    ++replay_runs_; replay_steps_n_+=steps.size(); replay_most_=(std::max)(replay_most_,uint64_t(steps.size()));
    // The steps that blend nothing go, when every copy of the run fills the same texels: their copies only fill the
    // picture, which the next step's copy fills again. When the last is one, its copy is the run's dangling copy (unless a
    // copy is held after it already, which follows it).
    if (!steps.empty() && !mixed) {
        if (steps.back().still && !dangling) { replay_copy_=steps.back().copy; dangling=true; }
        const size_t before=steps.size();
        steps.erase(std::remove_if(steps.begin(),steps.end(),[](const ReplayStep &x){ return x.still; }),steps.end());
        replay_still_+=before-steps.size();
    }
    // shortcut: a run with no room for its vertices is lost (one frame's haze), upgrade if the log shows any lost
    if (!steps.empty() && !replay_draw(steps,w,steps.back().copy.picture)) replay_lost_+=steps.size();
    if (dangling) replay_copy_from(replay_copy_,w);   // (the picture as the game leaves it)
    // Return the emptied storage for the next group. Keep any new pending steps intact.
    steps.clear();
    if (replay_steps_.empty()) steps.swap(replay_steps_);
    invalidate_owned_state();
}
void replay_teardown() {
    if (replay_runs_ || !replay_why_.empty())
        log("native: spell distortion: %llu runs, %llu steps (%llu held again without the game's call, %llu blending nothing left out, "
            "%llu lost), %llu in the longest run",replay_runs_,replay_steps_n_,replay_repeats_,replay_still_,replay_lost_,replay_most_);
    for (const auto &[why,n]:replay_why_) log("native: spell distortion: %llu draws not a step (%s)",n,why.c_str());
    if (replay_device_==this) { game::remove(replay_particle_patch_); game::remove(replay_walk_patch_); replay_device_=nullptr; }
}
