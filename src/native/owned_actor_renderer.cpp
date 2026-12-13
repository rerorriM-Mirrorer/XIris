#include "owned_actor_renderer.hpp"
#include "actor_outlines.hpp"
#include "look_motion.hpp"
#include "xi.hpp"
#include <atomic>

// Other programs' outlines (xiris_outline_api.h; exported by d3d8.def). The first few lists and refusals are logged.
extern "C" void __cdecl XIrisSetActorOutlinesV1(const char *source,const XIrisActorOutline *entries,uint32_t count) {
    using xi12::native::ActorOutlines;
    const auto result=xi12::native::actor_outlines().set(source,entries,count);
    static std::atomic<unsigned> logged{0};
    if((result==ActorOutlines::Result::First || result==ActorOutlines::Result::Refused) && logged++<16)
        xi12::log(result==ActorOutlines::Result::First ? "native: outlines: %.64s sent a list of %u characters"
            : "native: outlines: a list from %.64s refused (%u entries; no name, too long, or too many callers)",source ? source : "(no name)",count);
}

namespace xi12::native {
namespace {
void swap_outputs(OwnedActorGpuOutput &a,OwnedActorGpuOutput &b) {
    std::swap(a.renderer,b.renderer); std::swap(a.mesh,b.mesh); std::swap(a.buffer,b.buffer); std::swap(a.state,b.state);
}
const DirectX::XMFLOAT4X4 identity{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
}
void OwnedActorRenderer::init(Device &device,Renderer &renderer,uint32_t entity,bool suppress_body,bool all,
    std::shared_ptr<OwnedActorGpuSkin> gpu_skin) {
    device_=&device;r_=&renderer;entity_=entity;suppress_body_=suppress_body;all_=all;
    gpu_skin_=std::move(gpu_skin);
}
void OwnedActorRenderer::shutdown() {
    for(auto &[key,entry]:entries_)entry.renderer->shutdown();
    entries_.clear();actors_.clear();body_actor_=nullptr;set_frame_=UINT64_MAX;
    if (r_ && streams_.cpu) r_->dyn_free(streams_,size_class_);
    streams_={}; parts_.clear(); assets_.reset(); deformation_.reset(); passes_ready_=false;
    if(device_ && shown_frame_!=UINT64_MAX) motion_forget(device_,this);   // no record may outlive the buffers
    gpu_output_.reset();gpu_spare_.reset();gpu_skin_.reset();shown_buffer_=nullptr;shown_frame_=UINT64_MAX;
    material_tick_=main_frame_=UINT64_MAX; main_actor_=0;
    views_={}; observed_actor_=0; main_key_=main_generation_=0;
}
void OwnedActorRenderer::sync(const SceneRegistry &scene) {
    if(set_frame_==scene.frame)return;
    set_frame_=scene.frame;actors_.clear();body_actor_=nullptr;
    for(auto it=entries_.begin();it!=entries_.end();) {
        const auto found=scene.objects.find(it->first);
        if(found==scene.objects.end() || found->second.generation!=it->second.generation) {
            it->second.renderer->shutdown();it=entries_.erase(it);
        } else ++it;
    }
    for(const auto &[key,object]:scene.actor_objects) {
        const auto &o=*object;
        if(!o.entity_id || !o.owned_assets)continue;
        auto found=entries_.find(key);
        if(found==entries_.end()) {
            auto renderer=std::make_unique<OwnedActorRenderer>();
            renderer->init(*device_,*r_,o.entity_id,suppress_body_,false,gpu_skin_);
            renderer->source_key_=key;
            found=entries_.emplace(key,Entry{o.generation,std::move(renderer)}).first;
        }
        if(o.actor)actors_.emplace(o.actor,found->second.renderer.get());
    }
}
OwnedActorRenderer *OwnedActorRenderer::find_actor(uintptr_t actor) const {
    const auto found=actors_.find(actor);return found==actors_.end()?nullptr:found->second;
}
unsigned OwnedActorRenderer::covered_eyes(const SceneRegistry &scene,uintptr_t actor) const {
    if(all_) {const auto *entry=find_actor(actor);return entry?entry->covered_eyes(scene,actor):0;}
    // Off-camera loaded bodies are covered; budget/distance releases need the VR extra.
    if(!actor || actor!=observed_actor_ || !source_key_)return 0;
    const auto found=scene.objects.find(source_key_);
    if(found==scene.objects.end() || found->second.actor!=actor || !owned_actor_eye_visible(scene,found->second) ||
        found->second.owned_assets!=assets_ || found->second.owned_deformation!=deformation_)return 0;
    return owned_actor_eye_mask(views_[1],views_[2],scene.frame,found->second.owned_pose_tick,material_tick_);
}
const SceneObject *OwnedActorRenderer::prepare(const SceneRegistry &scene,bool main_view) {
    if (!entity_ || !scene.schedule_actor_pose) return nullptr;
    const SceneObject *object=nullptr;
    if(source_key_) {const auto found=scene.objects.find(source_key_);if(found!=scene.objects.end())object=&found->second;}
    else for (const auto &[key,o] : scene.actor_objects) if (o->entity_id==entity_) {object=o;break;}
    observed_actor_=object?object->actor:0;
    if (!object || !(main_view ? owned_actor_current(scene,*object) : owned_actor_eye_visible(scene,*object))) return nullptr;
    const auto &o=*object;
    if (deformation_!=o.owned_deformation || assets_!=o.owned_assets) {
        const auto &assets=*o.owned_assets; const auto &deformation=*o.owned_deformation;
        const bool gpu=bool(deformation.gpu_pose);
        if(gpu && !gpu_skin_)return nullptr;
        if (deformation.parts.size()!=assets.parts.size()) return nullptr;
        size_t bytes=0;
        for (size_t p=0;p<assets.parts.size();++p) {
            const auto &part=assets.parts[p];
            if (!part.uv || !part.indices || !actor_declaration(device_,part.declaration)) return nullptr;
            for (unsigned m=0;m<part.mirrors;++m) {
                if ((!gpu || part.cloth) && (deformation.parts[p].positions[m].size()!=size_t(part.vertices)*3 ||
                    deformation.parts[p].normals[m].size()!=size_t(part.vertices)*3)) return nullptr;
                bytes+=size_t(part.vertices)*24;
            }
        }
        if (!bytes || bytes>UINT_MAX) return nullptr;
        r_->ensure_open();
        UINT size_class=0;UploadAlloc streams{};
        if(gpu) {
            if(gpu_spare_.buffer && !motion_keeps_previous(device_)) gpu_spare_.reset();   // motion off: one buffer
            if(motion_keeps_previous(device_) && gpu_output_.buffer && gpu_output_.buffer.Get()==shown_buffer_) {
                // Re-posed after the main view drew it this frame: this frame's record needs the buffer it now reuses.
                if(shown_frame_==scene.frame) motion_forget(device_,this);
                swap_outputs(gpu_output_,gpu_spare_);
            }
            if(!gpu_skin_->deform(*device_,*o.owned_assets,deformation,gpu_output_))return nullptr;
            streams.gpu=gpu_output_.buffer->GetGPUVirtualAddress();
        } else {
            streams=r_->dyn_alloc(UINT(bytes),size_class);if(!streams.cpu)return nullptr;
            if(shown_frame_==scene.frame) motion_forget(device_,this);   // this frame's record uses the buffers going now
            gpu_output_.reset();gpu_spare_.reset();
        }
        std::vector<ActorPartDraw> parts(assets.parts.size()); size_t offset=0;
        for (size_t p=0;p<assets.parts.size();++p) {
            const auto &source=assets.parts[p]; auto &part=parts[p];
            part.uv=static_cast<VertexBuffer8 *>(source.uv.Get());
            part.indices=static_cast<IndexBuffer8 *>(source.indices.Get()); part.declaration=source.declaration;
            for (unsigned m=0;m<source.mirrors;++m) {
                const auto &pose=deformation.parts[p];
                const std::vector<float> *data[]{&pose.positions[m],&pose.normals[m]};
                for (unsigned s=0;s<2;++s) {
                    const UINT size=source.vertices*12;
                    if(!gpu)memcpy(streams.cpu+offset,data[s]->data(),size);
                    part.streams[m][s]={streams.gpu+offset,size,12}; offset+=size;
                }
            }
        }
        if (streams_.cpu) r_->dyn_free(streams_,size_class_);
        streams_=streams; size_class_=size_class; parts_=std::move(parts); streams_bytes_=UINT(bytes);
        deformation_=o.owned_deformation; assets_=o.owned_assets; passes_ready_=false;
    }
    // A retained (released) publication has no tick; "not built yet" must not share that value.
    if (!passes_ready_ || material_tick_!=o.owned_materials->tick) {
        auto passes=owned_actor_passes(*assets_,*o.owned_materials);
        triangle_count_=0;
        for (size_t p=0;p<parts_.size();++p) {
            parts_[p].passes=std::move(passes[p]);
            for(const auto &pass:parts_[p].passes)triangle_count_+=pass.type==D3DPT_TRIANGLESTRIP?(pass.count>2?pass.count-2:0):pass.count/3;
        }
        material_tick_=o.owned_materials->tick; passes_ready_=true;
#ifdef XI12_SCENE_DEBUG
        {
            // Which parts draw a reflection pass, and how many recipes ask for the sky one (word 10) in all.
            unsigned sky=0,normal=0,asked=0; char parts[96]="";size_t used=0;
            for (size_t p=0;p<parts_.size();++p) {
                unsigned here=0;
                for(const auto &pass:parts_[p].passes) if(pass.environment) {
                    ++here; (pass.environment_coords==D3DTSS_TCI_CAMERASPACEREFLECTIONVECTOR?sky:normal)+=1;
                }
                if(here && used+8<sizeof parts) used+=snprintf(parts+used,sizeof parts-used,"%s%zu:%u",used?",":"",p,here);
            }
            for(const auto &part:assets_->parts) for(const auto &recipe:part.recipes) asked+=(recipe.authored[10]&0x7fffffff)!=0;
            const uint32_t summary=(sky<<20)^(normal<<10)^asked;
            if(summary!=logged_sky_ && (sky||normal||asked)) {
                logged_sky_=summary;
                log("native: body reflection id=%u sky=%u normal=%u sky_recipes=%u sky_map=%p sky_ready=%u parts=%s",
                    entity_,sky,normal,asked,static_cast<void *>(o.owned_materials->sky.Get()),unsigned(o.owned_materials->sky_transform_ready),parts);
            }
        }
#endif
    }
#ifdef XI12_SCENE_DEBUG
    if(gpu_skin_ && gpu_skin_->audit_entity==entity_ && deformation_->gpu_pose && gpu_output_.buffer) {
        gpu_skin_->audit_entity=0;gpu_skin_->audit(gpu_output_,*assets_,*deformation_);
    }
#endif
    return object;
}
bool OwnedActorRenderer::render(const SceneRegistry &scene,const SceneryTarget &target,
    const DirectX::XMFLOAT4X4 &view,const DirectX::XMFLOAT4X4 &projection) {
    if(all_) {
        sync(scene);bool rendered=false;
        for(auto &[key,entry]:entries_)rendered=entry.renderer->render(scene,target,view,projection)||rendered;
        return rendered;
    }
    if (target.view_id==0 && !in_place_actor_) return false;
    const auto *o=prepare(scene,target.view_id==0); if (!o) return false;
    if (target.view_id==0 && o->actor!=in_place_actor_) return false;
    // The parts the game draws now are those of the actor's model (+0x6B8); the object its draw call passes is the
    // game's draw wrapper, a different object (a check against that refused every frame).
    if (target.view_id==0 && !o->owned_assets_owner &&
        o->owned_assets_revision!=ActorHandoff::actor_parts_signature(uint32_t(o->actor))) { ++ledger_.main_stale; main_stale_frame_=scene.frame; return false; }
#ifdef XI12_SCENE_DEBUG
    if (target.view_id>0 && o->actor && !o->owned_assets_owner &&
        o->owned_assets_revision!=ActorHandoff::actor_parts_signature(uint32_t(o->actor))) ++ledger_.eyes_stale;
#endif
    uint32_t lamp_lights=0;   // the material's lights that came from lamps (L4a: never the body's sun)
    for(unsigned i=0;i<o->owned_materials->light_keys.size();++i) if(o->owned_materials->light_keys[i]) lamp_lights|=1u<<i;
    const ActorView actor_view{target,view,projection,lamp_lights};
#ifdef XI12_SCENE_DEBUG
    static const bool trace_visibility=cfg_int("native.vr_visibility_trace",0)!=0;
    if(trace_visibility && scene.frame<=12000) {
        uint64_t geometry=14695981039346656037ull;
        if(o->owned_deformation->gpu_pose)for(const auto value:o->owned_deformation->gpu_pose->matrices) {
            uint32_t bits;memcpy(&bits,&value,sizeof bits);geometry=(geometry^bits)*1099511628211ull;
        }
        for(const auto &part:o->owned_deformation->parts) for(const auto &positions:part.positions)
            for(const auto value:positions) {
                uint32_t bits;memcpy(&bits,&value,sizeof bits);geometry=(geometry^bits)*1099511628211ull;
            }
        const auto &position=o->owned_animation->inputs().state.position;
        log("native: eye depth writer frame=%llu view=%u actor=%08x id=%u pose_frame=%llu pose_tick=%llu "
            "look_frame=%llu geometry=%016llx geometry_source=%s position=[%.9g %.9g %.9g]",
            scene.frame,target.view_id,unsigned(o->actor),o->entity_id,o->owned_pose_frame,o->owned_pose_tick,
            o->look_step_frame,geometry,o->owned_deformation->gpu_pose?"palette+cloth":"CPU-vertices",position[0],position[1],position[2]);
    }
#endif
    // A fading body, or one with an aura outline, is drawn the game's way (offscreen, the outline from that picture,
    // then one blended quad); at alpha 0 the game draws nothing.
    const auto alpha=(target.view_id==1 || target.view_id==2)?actor_view_fade_alpha(scene,*o):owned_actor_alpha(o->actor);
    ActorEnvironment environment{o->owned_materials->environment_transform,o->owned_materials->sky_transform};
    if (alpha && !ActorHandoff::scene_draw(device_,o->owned_materials->material,parts_,actor_view,alpha,&environment,uint32_t(o->actor),
        o->invisible && target.view_id==0)) return false;
    if (target.view_id==0) {
        main_frame_=scene.frame;main_actor_=o->actor;main_key_=o->key;main_generation_=o->generation;
        main_pose_tick_=o->owned_pose_tick;main_material_tick_=material_tick_;main_model_=uint32_t(o->owned_assets_model);
        main_assets_owner_=o->owned_assets_owner;main_assets_revision_=o->owned_assets_revision;
        // what this draw took its positions from (the cut casts from exactly that, or not at all).
        main_alpha_=alpha; main_deformation_=deformation_.get();
        main_streams_=deformation_->gpu_pose && gpu_output_.buffer ? gpu_output_.buffer->GetGPUVirtualAddress() : streams_.gpu;
        if(auto *sink=alpha?motion_sink(device_):nullptr) {
            unsigned bias=0;   // the material's D3D8 depth bias (ZBIAS), as the body's draws use it
            for(unsigned i=0;i<scene::RenderCount;++i) if(scene::render_states[i]==D3DRS_ZBIAS) bias=o->owned_materials->material.state[i]&0x1F;
            record_motion(*sink,scene,bias);
            if(const auto ring=actor_outlines().find(uint32_t(o->actor),o->entity_id); ring.actor) record_ring(*sink,ring,bias);
        }
    }
    if (target.view_id<views_.size()) {
        unsigned passes=0; for (const auto &p:parts_) passes+=unsigned(p.passes.size());
        auto &v=views_[target.view_id];v={scene.frame,scene.actor_scene_ticks,o->owned_pose_tick,material_tick_,passes};
#ifdef XI12_SCENE_DEBUG
        v.view=view;v.projection=projection;
#endif
    }
    return true;
}
// The main view drew this body into the world picture. If its positions changed since the frame before, where it was
// shown too, its surfaces are recorded with both (the CPU skinning path keeps no previous positions: camera only).
void OwnedActorRenderer::record_motion(MotionSink &sink,const SceneRegistry &scene,unsigned bias) {
    ++sink.bodies;
    ID3D12Resource *current=deformation_ && deformation_->gpu_pose ? gpu_output_.buffer.Get() : nullptr;
    if(!current) { ++sink.bodies_cpu; shown_buffer_=nullptr; shown_frame_=UINT64_MAX; return; }
    if(shown_frame_+1!=scene.frame || !shown_buffer_) ++sink.bodies_unseen;
    else if(shown_buffer_!=current && gpu_spare_.buffer.Get()==shown_buffer_ && gpu_spare_.mesh==gpu_output_.mesh) {
        ++sink.bodies_moved;
        const auto base=current->GetGPUVirtualAddress(),before=gpu_spare_.buffer->GetGPUVirtualAddress();
        for(const auto &part:parts_) {
            if(part.passes.empty()) continue;
            const D3D12_INDEX_BUFFER_VIEW indices{part.indices->buf.gpu_address(device_),part.indices->buf.size,
                part.indices->format==D3DFMT_INDEX16?DXGI_FORMAT_R16_UINT:DXGI_FORMAT_R32_UINT};
            for(const auto &pass:part.passes) {
                if(pass.type!=D3DPT_TRIANGLELIST && pass.type!=D3DPT_TRIANGLESTRIP) continue;
                const auto now=part.streams[pass.mirror][0]; auto then=now; then.BufferLocation=now.BufferLocation-base+before;
                sink.draws.push_back({now,then,indices,pass.type==D3DPT_TRIANGLESTRIP?D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                    pass.first,pass.count,identity,identity,MotionCharacter,float(bias),this});
            }
        }
    }
    shown_buffer_=current; shown_frame_=scene.frame;
}
// A body another program asked to outline (actor_outlines.hpp): its surfaces as the main view drew them, for the rings'
// mask at the cut.
void OwnedActorRenderer::record_ring(MotionSink &sink,const XIrisActorOutline &ring,unsigned bias) {
    for(const auto &part:parts_) {
        if(part.passes.empty()) continue;
        const D3D12_INDEX_BUFFER_VIEW indices{part.indices->buf.gpu_address(device_),part.indices->buf.size,
            part.indices->format==D3DFMT_INDEX16?DXGI_FORMAT_R16_UINT:DXGI_FORMAT_R32_UINT};
        for(const auto &pass:part.passes) {
            if(pass.type!=D3DPT_TRIANGLELIST && pass.type!=D3DPT_TRIANGLESTRIP) continue;
            const auto now=part.streams[pass.mirror][0];
            MotionDraw d{now,now,indices,pass.type==D3DPT_TRIANGLESTRIP?D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                pass.first,pass.count,identity,identity,MotionCharacter,float(bias),this};
            d.ring=ring.argb;
            sink.rings.push_back(d);
        }
    }
    sink.ring_pixels=(std::max)(sink.ring_pixels,ring.pixels); sink.ring_samples=(std::max)(sink.ring_samples,ring.samples);
}
bool OwnedActorRenderer::render(const SceneRegistry &scene,Image &color,Image &depth,
    const DirectX::XMFLOAT4X4 &view,const DirectX::XMFLOAT4X4 &projection,unsigned view_id,const LookShift &shift) {
    r_->ensure_open();r_->transition(color.res,color.state,D3D12_RESOURCE_STATE_RENDER_TARGET);
    r_->transition(depth.res,depth.state,D3D12_RESOURCE_STATE_DEPTH_WRITE);
    SceneryTarget target{color.real_width(),color.real_height(),color.res->GetDesc().Format,depth.res->GetDesc().Format,
        color.rtv_handle(device_,0),depth.dsv_handle(device_),view_id};
    // Depth resources can be typeless; use their actual DSV format.
    switch(depth.format) {
        case D3DFMT_D16:target.depth=DXGI_FORMAT_D16_UNORM;break;
        case D3DFMT_D32:target.depth=DXGI_FORMAT_D32_FLOAT;break;
        default:target.depth=DXGI_FORMAT_D24_UNORM_S8_UINT;break;
    }
    target.jitter[0]=shift.x; target.jitter[1]=shift.y; target.mip_bias=shift.bias;   // (main view only)
    return render(scene,target,view,projection);
}
bool OwnedActorRenderer::render_eye_actor(const SceneRegistry &scene,uintptr_t actor,const SceneryTarget &target,const DirectX::XMFLOAT4X4 &view,const DirectX::XMFLOAT4X4 &projection,bool culled) {
    if(all_){sync(scene);auto *entry=find_actor(actor);return entry && entry->render_eye_actor(scene,actor,target,view,projection,culled);}
    if(culled) {
        const auto *o=prepare(scene,false);if(!o || o->actor!=actor)return false;
        auto &v=views_[target.view_id];v={scene.frame,scene.actor_scene_ticks,o->owned_pose_tick,material_tick_,0};v.culled=true;
#ifdef XI12_SCENE_DEBUG
        v.view=view;v.projection=projection;
#endif
        return true;
    }
    const auto found=scene.objects.find(source_key_);
    return found!=scene.objects.end() && found->second.actor==actor && render(scene,target,view,projection);
}
bool OwnedActorRenderer::render_main(const SceneRegistry &scene,uintptr_t actor,Image &color,Image &depth,
    const DirectX::XMFLOAT4X4 &view,const DirectX::XMFLOAT4X4 &projection,const LookShift &shift) {
    if(all_) {
        sync(scene);
        auto *entry=find_actor(actor);
        return entry && entry->render_main(scene,actor,color,depth,view,projection,shift);
    }
    // Once a frame: the game's main-camera draw of this body, not a repeat.
    if(!actor || (main_frame_==scene.frame && main_actor_==actor))return false;
    in_place_actor_=actor;
    const bool drawn=render(scene,color,depth,view,projection,0,shift);
    in_place_actor_=0;
    return drawn;
}
bool OwnedActorRenderer::covers_main(const SceneRegistry &scene,uintptr_t actor) const {
    if(all_) {const auto *entry=find_actor(actor);return entry && entry->covers_main(scene,actor);}
    if(!actor || actor!=main_actor_ || main_frame_!=scene.frame ||
        !views_[0].current(scene.frame,main_pose_tick_,main_material_tick_))return false;
    const auto found=scene.objects.find(main_key_);if(found==scene.objects.end())return false;
    const auto &o=found->second;
    return o.generation==main_generation_ && o.actor==actor && owned_actor_current(scene,o) &&
        o.owned_assets==assets_ && o.owned_deformation==deformation_ && o.owned_pose_tick==main_pose_tick_ &&
        o.owned_assets_model==main_model_ && o.owned_assets_owner==main_assets_owner_ && o.owned_assets_revision==main_assets_revision_ &&
        o.owned_materials->tick==main_material_tick_;
}
bool OwnedActorRenderer::body_coverage(const SceneRegistry &scene,uintptr_t actor,bool main_displayed,bool eyes) {
    if(all_) {
        body_actor_=find_actor(actor);
        return body_actor_ && body_actor_->body_coverage(scene,actor,main_displayed,eyes);
    }
    if(!suppress_body_ || !actor || actor!=observed_actor_)return false;
    const bool main=main_displayed && covers_main(scene,actor);
    const bool eyes_ready=main && (!eyes || covers_eyes(scene,actor));
    return ledger_.require(main,eyes_ready);
}
unsigned OwnedActorRenderer::sun_casters(const SceneRegistry &scene,std::vector<SunBodySource> &out,unsigned &reposed) {
    if(all_) {
        sync(scene);unsigned stale=0;
        for(auto &[key,entry]:entries_)stale+=entry.renderer->sun_casters(scene,out,reposed);
        return stale;
    }
    if(main_frame_!=scene.frame) return main_stale_frame_==scene.frame;
    if(!main_alpha_ || !deformation_ || !assets_ || parts_.empty()) return 0;
    // The buffer it was drawn from, still holding the drawn pose: no view skinned it again since (a re-pose swaps or
    // rewrites it).
    const bool gpu=deformation_->gpu_pose && gpu_output_.buffer && gpu_output_.mesh;
    const D3D12_GPU_VIRTUAL_ADDRESS base=gpu ? gpu_output_.buffer->GetGPUVirtualAddress() : streams_.gpu;
    if(deformation_.get()!=main_deformation_ || base!=main_streams_ || (!gpu && !streams_.res)) { ++reposed; return 0; }
    const auto found=scene.objects.find(main_key_);
    if(found==scene.objects.end() || found->second.generation!=main_generation_) return 0;
    if(found->second.invisible) return 0;   // an Invisible body casts no shadow, as in the game
    SunBodySource s;
    s.key=main_key_; s.generation=main_generation_; s.actor=found->second.actor;
    s.position={found->second.world._41,found->second.world._42,found->second.world._43};
    s.alpha=main_alpha_;
    if(gpu) { s.buffer=gpu_output_.buffer.Get(); s.state=&gpu_output_.state; s.bytes=gpu_output_.mesh->bytes; }
    else { s.buffer=streams_.res; s.offset=streams_.offset; s.bytes=streams_bytes_; }
    s.base=base; s.deformation=deformation_; s.assets=assets_; s.parts=&parts_;
    out.push_back(std::move(s));
    return 0;
}
#ifdef XI12_SCENE_DEBUG
void OwnedActorRenderer::dump_views(FILE *file) const {
    gpu_output_.dump(file);
    if(all_) {
        fprintf(file,",\"actor_consumers\":[");bool first=true;
        for(const auto &[key,entry]:entries_) {
            fprintf(file,"%s{\"key\":%llu,\"generation\":%llu,\"entity\":%u",first?"":",",key,entry.generation,entry.renderer->entity_);
            entry.renderer->dump_views(file);fprintf(file,"}");first=false;
        }
        fprintf(file,"]");
    }
    fprintf(file,",\"actor_views\":[");
    for(unsigned i=0;i<views_.size();++i) {
        const auto &v=views_[i];fprintf(file,"%s{\"view\":%u,\"entity\":%u,\"frame\":%llu,\"tick\":%llu,\"pose_tick\":%llu,\"material_tick\":%llu,\"passes\":%u,\"culled\":%s,\"matrix\":[",i?",":"",i,entity_,v.frame,v.tick,v.pose_tick,v.material_tick,v.passes,v.culled?"true":"false");
        const float *view=&v.view._11,*projection=&v.projection._11;
        for(unsigned n=0;n<16;++n)fprintf(file,"%s%.9g",n?",":"",view[n]);
        fprintf(file,"],\"projection\":[");for(unsigned n=0;n<16;++n)fprintf(file,"%s%.9g",n?",":"",projection[n]);fprintf(file,"]}");
    }
    fprintf(file,"],\"body_ledger\":{\"enabled\":%s,\"entity\":%u,\"candidates\":%llu,\"main_uncovered\":%llu,\"eyes_uncovered\":%llu,\"pose_unavailable\":%llu,\"suppressed\":%llu,\"pose_failed\":%llu,\"main_stale\":%llu,\"eyes_stale\":%llu},\"main_stale_frame\":%lld",suppress_body_?"true":"false",entity_,ledger_.candidates,ledger_.main_uncovered,ledger_.eyes_uncovered,ledger_.pose_unavailable,ledger_.suppressed,ledger_.pose_failed,ledger_.main_stale,ledger_.eyes_stale,main_stale_frame_==UINT64_MAX?-1ll:static_cast<long long>(main_stale_frame_));
}
#endif
}
