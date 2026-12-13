// Device's pure raster consumers for the native skeleton shine/refraction inputs.
// The scheduler, colour/UV drives, pose and native special-material globals are never replayed.
std::unordered_map<uint64_t,Microsoft::WRL::ComPtr<IDirect3DTexture8>> actor_refraction_targets_;
uint64_t actor_shine_draws_=0,actor_refraction_draws_=0;
bool capture_actor_refraction(const ActorView &view,ActorMaterialEffects &effects) {
    if (!effects.refract || effects.refraction) return true;
    const auto &to=view.target;
    auto &texture=actor_refraction_targets_[uint64_t(to.width)<<32|to.height];
    if (!texture && FAILED(CreateTexture(to.width,to.height,1,D3DUSAGE_RENDERTARGET,D3DFMT_A8R8G8B8,D3DPOOL_DEFAULT,&texture))) return false;
    auto &destination=static_cast<Texture8 *>(texture.Get())->img;
    flush_ui();if(r_.eye_commands)r_.submit();r_.ensure_open();
    if (to.view_id) {
        if(!stereo_.snapshot_eye(to.view_id-1,destination))return false;
    } else {
        Image *source=rt_?rt_->img:nullptr;
#ifdef XI12_SCENE_DEBUG
        if(scenery_ && scenery_->comparison.res && to.rtv.ptr==scenery_->comparison.rtv_handle(this,0).ptr)
            source=&scenery_->comparison;
#endif
        if(!source || source->real_width()!=to.width || source->real_height()!=to.height)return false;
        // The body is drawn next into this same view target through its own binding, which does not transition it
        // (the caller made it a render target once). Leave it as found, as the eye snapshot does (error 538).
        const auto state=source->state;
        if (source->wide()!=destination.wide()) {   // (an HDR world's float world picture: the copy takes its format)
            if (!destination.reback(this,destination.width,destination.height,source->wide())) return false;
            dirty_=DIRTY_ALL; memset(last_srvs_,0,sizeof last_srvs_);
        }
        copy_image(*source,destination);
        r_.transition(source->res,source->state,state);
    }
    effects.refraction=texture.Get();invalidate_owned_state();return true;
}
bool draw_actor_material_effects(const ActorPartDraw &part,const ActorPass *passes,unsigned count,const ActorMaterialEffects &effects) {
    using namespace DirectX;
    if(!effects.shine && !effects.refraction)return true;
    const DWORD states[]{D3DRS_LIGHTING,D3DRS_ALPHAFUNC,D3DRS_ZWRITEENABLE,D3DRS_SHADEMODE,
        D3DRS_WRAP0,D3DRS_ALPHABLENDENABLE,D3DRS_SRCBLEND,D3DRS_DESTBLEND,D3DRS_TEXTUREFACTOR};
    DWORD saved[std::size(states)],stage[2][32];for(unsigned i=0;i<std::size(states);++i)saved[i]=rs_[states[i]];
    memcpy(stage,tss_,sizeof stage);
    const auto old0=tex_[0],old1=tex_[1];const auto transform=xf_[2];
    const auto emit=[&] {
        dirty_|=DIRTY_ALL;bound_pso_=nullptr;
        for(unsigned i=0;i<count;++i) {
            const auto &pass=passes[i];
            if(!prepare(pass.type,0,part.streams[pass.mirror]))return false;
            draw_indexed(pass.count,pass.first,0);
        }
        return true;
    };
    rs_[D3DRS_ALPHAFUNC]=D3DCMP_ALWAYS;rs_[D3DRS_ZWRITEENABLE]=FALSE;
    rs_[D3DRS_SRCBLEND]=D3DBLEND_SRCALPHA;rs_[D3DRS_DESTBLEND]=D3DBLEND_ONE;
    tss_[0][D3DTSS_ADDRESSU]=tss_[0][D3DTSS_ADDRESSV]=D3DTADDRESS_WRAP;
    tss_[1][D3DTSS_COLOROP]=D3DTOP_MODULATE2X;
    tss_[1][D3DTSS_COLORARG1]=tss_[1][D3DTSS_ALPHAARG1]=D3DTA_CURRENT;
    tss_[1][D3DTSS_COLORARG2]=tss_[1][D3DTSS_ALPHAARG2]=D3DTA_TFACTOR;
    bool ok=true;
    if(effects.shine) {
        if(effects.wrap_shine)rs_[D3DRS_WRAP0]=7;
        rs_[D3DRS_LIGHTING]=FALSE;rs_[D3DRS_ALPHABLENDENABLE]=TRUE;
        rs_[D3DRS_TEXTUREFACTOR]=effects.color;
        // The inverse CURRENT view cancels camera-space normal generation, retaining world normals.
        XMFLOAT4X4 inverse;XMStoreFloat4x4(&inverse,XMMatrixInverse(nullptr,XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&xf_[0]))));
        inverse._41=inverse._42=inverse._43=0;
        XMFLOAT4X4 matrix;XMStoreFloat4x4(&matrix,XMLoadFloat4x4(&inverse)*XMMatrixScaling(.5f,.5f,.5f)*XMMatrixTranslation(.5f+effects.u,.5f+effects.v,.5f));
        memcpy(&xf_[2],&matrix,64);tex_[0]=effects.shine;
        tss_[0][D3DTSS_COLOROP]=tss_[0][D3DTSS_ALPHAOP]=D3DTOP_MODULATE2X;
        tss_[0][D3DTSS_COLORARG1]=tss_[0][D3DTSS_ALPHAARG1]=D3DTA_TEXTURE;
        tss_[0][D3DTSS_COLORARG2]=tss_[0][D3DTSS_ALPHAARG2]=D3DTA_DIFFUSE;
        tss_[0][D3DTSS_TEXCOORDINDEX]=D3DTSS_TCI_CAMERASPACENORMAL;
        tss_[0][D3DTSS_TEXTURETRANSFORMFLAGS]=D3DTTFF_COUNT2;
        tss_[1][D3DTSS_ALPHAOP]=D3DTOP_MODULATE2X;
        ok=emit();if(ok)++actor_shine_draws_;
    }
    if(ok && effects.refraction) {
        rs_[D3DRS_WRAP0]=saved[4];
        // Native refraction inherits the base batch's lighting and colour argument (including untextured heads).
        rs_[D3DRS_LIGHTING]=saved[0];rs_[D3DRS_SHADEMODE]=D3DSHADE_FLAT;
        rs_[D3DRS_TEXTUREFACTOR]=effects.refraction_factor;
        rs_[D3DRS_ALPHABLENDENABLE]=(effects.refraction_factor>>24)!=128;
        const auto projection=xf_[1];
        // the body is drawn with the main view's camera shift, so its lookup into the copy of the
        // picture takes the same clip-space shift (zero elsewhere: exactly today's matrix).
        const auto *target=independent_view_target_;
        auto to_clip=XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&projection));
        if(target && (target->jitter[0] || target->jitter[1]) && target->width && target->height)
            to_clip=to_clip*XMMatrixTranslation(2*target->jitter[0]/target->width,-2*target->jitter[1]/target->height,0);
        XMFLOAT4X4 matrix;XMStoreFloat4x4(&matrix,to_clip*XMMatrixScaling(.5f,-.5f,.5f)*XMMatrixTranslation(.5f,.5f,.5f));
        // Native +26f60 adds the projected offset AFTER the screen mapping, without its half/Y-flip.
        matrix._41+=effects.level*projection._11;matrix._42+=effects.level*projection._22;
        memcpy(&xf_[2],&matrix,64);tex_[0]=effects.refraction;
        tss_[0][D3DTSS_COLOROP]=D3DTOP_SELECTARG1;tss_[0][D3DTSS_COLORARG1]=effects.shine?D3DTA_TEXTURE:stage[0][D3DTSS_COLORARG1];
        // The native shine restore does not restore stage0's arguments. Refraction inherits that state.
        tss_[0][D3DTSS_ALPHAOP]=D3DTOP_MODULATE2X;tss_[0][D3DTSS_ALPHAARG1]=D3DTA_TEXTURE;
        tss_[0][D3DTSS_ALPHAARG2]=effects.shine?D3DTA_DIFFUSE:D3DTA_TFACTOR;
        tss_[0][D3DTSS_TEXCOORDINDEX]=D3DTSS_TCI_CAMERASPACEPOSITION;
        tss_[0][D3DTSS_TEXTURETRANSFORMFLAGS]=D3DTTFF_COUNT4|D3DTTFF_PROJECTED;
        tss_[1][D3DTSS_ALPHAOP]=D3DTOP_MODULATE4X;
        ok=emit();if(ok)++actor_refraction_draws_;
    }
    for(unsigned i=0;i<std::size(states);++i)rs_[states[i]]=saved[i];
    memcpy(tss_,stage,sizeof stage);tex_[0]=old0;tex_[1]=old1;xf_[2]=transform;
    invalidate_owned_state();return ok;
}
