#include "scene_debug_view.hpp"
#include "owned_actor_renderer.hpp"
#include "stereo.hpp"
#include "character_eye_visibility.hpp"
#include "lamps.hpp"
#include "game.hpp"
#include "xi.hpp"
#include <d3dcompiler.h>
#include <cmath>
#include <algorithm>
#include <mutex>
#include <deque>
#include <sstream>

namespace xi12::native {
using namespace DirectX;
void dump_observed_camera(Device *,FILE *);
using Microsoft::WRL::ComPtr;
namespace {
std::mutex play_mutex;
std::deque<std::string> play_commands;
std::string play_status = "Renderer inspection not initialized";
bool play_enabled = false;
std::string play_features;
constexpr char shader[] = R"(
cbuffer Camera : register(b0) { row_major float4x4 transform; float4 tint; }
struct Vertex { float4 position : SV_Position; float3 local : TEXCOORD; };
Vertex vs_main(float3 p : POSITION) { Vertex o; o.position=mul(float4(p,1),transform); o.local=p; return o; }
float4 ps_main(Vertex v) : SV_Target {
 float3 n=normalize(cross(ddx(v.local),ddy(v.local)));
 float shade=tint.a<.5 ? 1 : .35+.65*abs(dot(n,normalize(float3(.3,-.8,.5))));
 return float4(tint.rgb*shade,1);
}
)";
XMFLOAT4X4 matrix(FXMMATRIX m) { XMFLOAT4X4 result; XMStoreFloat4x4(&result,m); return result; }
std::shared_ptr<SceneGeometry> marker() {
    auto m=std::make_shared<SceneGeometry>();
    m->positions={{-.3f,0,-.3f},{.3f,0,-.3f},{.3f,-1.7f,-.3f},{-.3f,-1.7f,-.3f},{-.3f,0,.3f},{.3f,0,.3f},{.3f,-1.7f,.3f},{-.3f,-1.7f,.3f}};
    m->triangles={0,1,2,0,2,3,4,6,5,4,7,6,0,4,5,0,5,1,2,6,7,2,7,3,1,5,6,1,6,2,0,3,7,0,7,4}; return m;
}
}
bool SceneDebugView::init(Device &device, Renderer &renderer, const WorldCasterLayout &layout, const TransportCasterLayout &transport) {
    if (!cfg_int("native.scene_registry",0)) return false;
    device_=&device; r_=&renderer; registry.layout=layout; registry.transport=transport;
    status_diagnostics_=cfg_int("native.scene_status_diagnostics",0)!=0;
    if (!layout.placement_step) { log("native: scene registry unavailable (world layout unresolved)"); return false; }
    const auto text=ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
    const auto *surface_reason=discover_scenery_layout(text,layout,registry.scenery_layout);
    log("native: scene surface discovery %s",surface_reason?surface_reason:"ready");
    const auto *input_reason=discover_scenery_inputs(text,registry.scenery_layout,registry.input_layout);
    log("native: scene original input discovery %s",input_reason?input_reason:"ready");
    if (!registry.roster_ready) {
        if (scene_registry && scene_registry != &registry) {
            // An active scheduler already owns reset; borrow discovery, never install a second hook.
            registry.presence=scene_registry->presence; registry.entity_layout=scene_registry->entity_layout;
            registry.actor_text=scene_registry->actor_text; registry.actor_hide=scene_registry->actor_hide;
            registry.position_slot=scene_registry->position_slot; registry.roster_ready=scene_registry->roster_ready;
            registry.empty_interaction_vtable=scene_registry->empty_interaction_vtable;
        } else inspection_actors_.init(registry,false);
    }
    registry.coverage_reason="diagnostic geometry only; actor consumers and material ownership unqualified";
    camera_=cfg_int("native.scene_debug_camera",0)!=0; marker_=marker();
    command_=dll_dir()+L"\\scene-camera.txt"; enabled_=true;

    { std::lock_guard<std::mutex> lock(play_mutex); play_enabled=true; play_commands.clear(); }
    play_features="\n\nRegistry: ON (textured owned scenery; diagnostic fallback)\nStartup settings (hook coverage: xiris.log)\nLegacy shadows: "+std::to_string(cfg_int("native.legacy_shadows",1))+
        "\nUI batching: "+std::to_string(cfg_int("native.ui_batch",1))+"  VR stereo: "+std::to_string(cfg_int("native.vr_stereo",0))+
        "  FPS cap: "+std::to_string(cfg_int("native.max_fps",0))+"\nStartup features are read-only; changing them needs a restart.";
    log("native: scene registry enabled; roster=%u; %s",registry.roster_ready,registry.coverage_reason);
    return true;
}
void SceneDebugView::shutdown() {
    if (!enabled_) return;

    depth_.destroy(device_);
    for (auto &[k,m]:meshes_) r_->release_later(m.buffer.Detach());
    meshes_.clear(); r_->release_later(pso_.Detach()); r_->release_later(root_.Detach());
    inspection_actors_.shutdown();
    registry.clear(); enabled_=false;
    { std::lock_guard<std::mutex> lock(play_mutex); play_enabled=false; play_commands.clear(); play_status="Renderer inspection stopped"; }
    log("native: scene registry shutdown");
}
// The addon only queues bounded commands; all camera/registry access stays on the renderer thread.
extern "C" __declspec(dllexport) int __cdecl xi12_scene_command(const char *line) {
    if (!line || strnlen(line,256)>=256) return 0;
    std::lock_guard<std::mutex> lock(play_mutex);
    if (!play_enabled || play_commands.size()>=128) return 0;
    play_commands.emplace_back(line); return 1;
}
extern "C" __declspec(dllexport) unsigned __cdecl xi12_scene_status(char *out,unsigned capacity) {
    if (!out || !capacity) return 0;
    std::lock_guard<std::mutex> lock(play_mutex);
    const auto n=unsigned((std::min)(play_status.size(),size_t(capacity-1)));
    memcpy(out,play_status.data(),n); out[n]=0; return n;
}
void SceneDebugView::command(const char *line) {
        char op[32]{}; float a=0,b=0,c=0,d=0,e=0,g=0; unsigned lamp_key=0;
        if (sscanf(line,"%31s",op)!=1) return;
        if (!strcmp(op,"lamp-disable") && registry.lamps && sscanf(line,"%*s %x",&lamp_key)==1) registry.lamps->disable(lamp_key,true);
        else if (!strcmp(op,"lamp-enable") && registry.lamps && sscanf(line,"%*s %x",&lamp_key)==1) registry.lamps->disable(lamp_key,false);
        else if (!strcmp(op,"env-audit") && sscanf(line,"%*s %u",&lamp_key)==1) env_audit_entity=lamp_key;
        else if (!strcmp(op,"gpu-skin-audit") && owned_actor_renderer && sscanf(line,"%*s %u",&lamp_key)==1) owned_actor_renderer->request_gpu_audit(lamp_key);
        else if (!strcmp(op,"lamp-caster") && sscanf(line,"%*s %u",&lamp_key)==1) registry.lamp_caster_test=lamp_key; // 0 ends the request
        else if (!strcmp(op,"eye-lookat") && stereo && sscanf(line,"%*s %f %f %f %f %f %f",&a,&b,&c,&d,&e,&g)==6) stereo->test_lookat({a,b,c},{d,e,g});
        else if (!strcmp(op,"eyes-mono") && stereo) stereo->test_pose(0,0,0);
        else if (!strcmp(op,"eyes") && stereo && sscanf(line,"%*s %f %f",&a,&b)==2) stereo->test_pose(a,b);
        else if (!strcmp(op,"sky-on")) sky_cards=true;
        else if (!strcmp(op,"sky-off")) sky_cards=false;
        else if (!strcmp(op,"flare-consumer") && sscanf(line,"%*s %f",&a)==1) flare_consumer=std::clamp(int(a),0,2);
        else if (!strcmp(op,"glow-consumer") && sscanf(line,"%*s %f",&a)==1) glow_consumer=std::clamp(int(a),0,2);
        else if (!strcmp(op,"effects-own")) effect_drawer=1;
        else if (!strcmp(op,"effects-game")) effect_drawer=0;
        else if (!strcmp(op,"effects-configured")) effect_drawer=-1;
        else if (!strcmp(op,"billboards-on")) effect_billboards=1;
        else if (!strcmp(op,"billboards-off")) effect_billboards=0;
        else if (!strcmp(op,"billboards-configured")) effect_billboards=-1;
        else if (!strcmp(op,"generators-on")) effect_generators=1;
        else if (!strcmp(op,"generators-off")) effect_generators=0;
        else if (!strcmp(op,"generators-configured")) effect_generators=-1;
        else if (!strcmp(op,"depth-game")) effect_depth=0;
        else if (!strcmp(op,"depth-own")) effect_depth=1;
        else if (!strcmp(op,"depth-configured")) effect_depth=-1;
        else if (!strcmp(op,"distortion-game")) effect_distortion=0;
        else if (!strcmp(op,"distortion-own")) effect_distortion=1;
        else if (!strcmp(op,"distortion-configured")) effect_distortion=-1;
        else if (!strcmp(op,"geometry") && sscanf(line,"%*s %u",&lamp_key)==1) { dump_geometry_id_=lamp_key;dump_=true; }
        else if (!strcmp(op,"texcoords-game")) effect_texcoords=0;
        else if (!strcmp(op,"texcoords-eye")) effect_texcoords=1;
        else if (!strcmp(op,"texcoords-configured")) effect_texcoords=-1;
        else if (!strcmp(op,"batches-game")) effect_batches=0;
        else if (!strcmp(op,"batches-eye")) effect_batches=1;
        else if (!strcmp(op,"batches-configured")) effect_batches=-1;
        else if (!strcmp(op,"full-dist-game")) effect_full_distortion=0;
        else if (!strcmp(op,"full-dist-eye")) effect_full_distortion=1;
        else if (!strcmp(op,"full-dist-configured")) effect_full_distortion=-1;
        else if (!strcmp(op,"history-game")) effect_history=0;
        else if (!strcmp(op,"history-eye")) effect_history=1;
        else if (!strcmp(op,"history-configured")) effect_history=-1;
        else if (!strcmp(op,"crossfade-game")) effect_crossfade=0;
        else if (!strcmp(op,"crossfade-eye")) effect_crossfade=1;
        else if (!strcmp(op,"crossfade-configured")) effect_crossfade=-1;
        else if (!strcmp(op,"viewspace-game")) effect_viewspace=0;
        else if (!strcmp(op,"viewspace-eye")) effect_viewspace=1;
        else if (!strcmp(op,"viewspace-configured")) effect_viewspace=-1;
        else if (!strcmp(op,"names-game")) name_pass=0;
        else if (!strcmp(op,"names-own")) name_pass=1;
        else if (!strcmp(op,"names-configured")) name_pass=-1;
        else if (!strcmp(op,"invisible-game")) invisible_body=0;
        else if (!strcmp(op,"invisible-own")) invisible_body=1;
        else if (!strcmp(op,"invisible-configured")) invisible_body=-1;
        else if (!strcmp(op,"name-scale") && sscanf(line,"%*s %f",&a)==1) name_scale=a;
        else if (!strcmp(op,"cursor-scale") && sscanf(line,"%*s %f",&a)==1) cursor_scale=a;
        else if (!strcmp(op,"m1-original")) { camera_=false; original_color=true; reject_owned_frame=false; game_only=false; }
        else if (!strcmp(op,"m1-owned")) { camera_=false; original_color=false; reject_owned_frame=false; game_only=false; }
        else if (!strcmp(op,"m1-pair")) { capture_pair=true; dump_=true; }
        else if (!strcmp(op,"m1-reject-frame")) { camera_=false; original_color=false; reject_owned_frame=true; game_only=false; }
        else if (!strcmp(op,"m1-game-only")) { camera_=false; original_color=false; reject_owned_frame=false; game_only=true; }
        else if (!strcmp(op,"reference")) { camera_=true; reference_=true; }
        else if (!strcmp(op,"on")) { camera_=true; follow_=true; }
        else if (!strcmp(op,"toggle")) { camera_=!camera_; follow_=true; }
        else if (!strcmp(op,"off")) { camera_=false; follow_=true; }
        else if (!strcmp(op,"follow")) { camera_=true; follow_=true; }
        else if (!strcmp(op,"fly")) { camera_=true; follow_=false; }
        else if (!strcmp(op,"reset")) { camera_ready_=false; anchor_ready_=false; follow_=true; reference_=false; }
        else if (!strcmp(op,"inspect")) inspect_=true;
        else if (!strcmp(op,"filter") && sscanf(line,"%*s %f",&a)==1 && a>=0 && a<=4) filter_=unsigned(a);
        else if (!strcmp(op,"dump")) dump_=true;
        else if (!strcmp(op,"lookat") && sscanf(line,"%*s %f %f %f %f %f %f",&a,&b,&c,&d,&e,&g)==6) { eye_={a,b,c}; target_={d,e,g}; camera_ready_=true; follow_=false; reference_=false; }
        else if (!strcmp(op,"move") && sscanf(line,"%*s %f %f %f",&a,&b,&c)==3) { reference_=false; eye_.x+=a; eye_.y+=b; eye_.z+=c; target_.x+=a; target_.y+=b; target_.z+=c; }
        else if (!strcmp(op,"step") && sscanf(line,"%*s %f %f %f",&a,&b,&c)==3 && std::isfinite(a) && std::isfinite(b) && std::isfinite(c)) {
            const auto forward=XMVector3Normalize(XMLoadFloat3(&target_)-XMLoadFloat3(&eye_));
            const auto up=XMVectorSet(0,-1,0,0), right=XMVector3Normalize(XMVector3Cross(up,forward));
            const auto delta=forward*a+right*b+up*c;
            XMStoreFloat3(&eye_,XMLoadFloat3(&eye_)+delta); XMStoreFloat3(&target_,XMLoadFloat3(&target_)+delta);
        }
        else if (!strcmp(op,"turn") && sscanf(line,"%*s %f %f",&a,&b)==2 && std::isfinite(a) && std::isfinite(b)) {
            reference_=false;
            XMFLOAT3 v; XMStoreFloat3(&v,XMVector3Normalize(XMLoadFloat3(&target_)-XMLoadFloat3(&eye_)));
            const float yaw=atan2f(v.x,v.z)+XMConvertToRadians(a);
            const float pitch=std::clamp(asinf(std::clamp(-v.y,-1.f,1.f))+XMConvertToRadians(b),-1.5f,1.5f);
            target_={eye_.x+sinf(yaw)*cosf(pitch),eye_.y-sinf(pitch),eye_.z+cosf(yaw)*cosf(pitch)};
        }
}
bool SceneDebugView::commands() {
    std::deque<std::string> queued;
    { std::lock_guard<std::mutex> lock(play_mutex);
      queued.swap(play_commands);
    }
    for (const auto &line:queued) command(line.c_str());
    FILE *f=_wfopen(command_.c_str(),L"r"); if (!f) return false;
    char line[256]; while (fgets(line,sizeof line,f)) command(line);
    fclose(f); return true;
}
void SceneDebugView::status() {
    SceneStatusCounts counts{};
    for (const auto &[k,o]:registry.objects) ++counts[unsigned(o.status)];
    if(status_diagnostics_ && counts[unsigned(SceneStatus::InteractionProxy)]) {
        log("native: scene status proxy count=%zu slots=%zu; counter write complete",counts[unsigned(SceneStatus::InteractionProxy)],counts.size());
        status_diagnostics_=false;
    }
    std::ostringstream s;
    s << "Mode: " << (!camera_?"game":follow_?"registry / follow":"registry / fly")
      << "   Filter: " << filter_ << "\nCurrent " << counts[0] << "  Stale " << counts[1] << "  Unsupported " << counts[2] << "  Empty " << counts[3] << "  Proxy " << counts[4]
      << "\nEpoch " << registry.epoch << "  Frame " << registry.frame << "\n";
    auto i=registry.objects.find(inspected_);
    if (i!=registry.objects.end() && i->second.generation==inspected_generation_) {
        const auto &o=i->second;
        const char *families[]={"scenery","wind","fixed","transport","actor"};
        s << "Selected origin (not a surface hit): " << families[unsigned(o.family)] << " / " << scene_status_names[unsigned(o.status)]
          << "\nReason: " << o.reason << "\nKey " << o.key << "  Generation " << o.generation
          << "  Asset generation " << o.asset_generation << "\nPosition " << o.origin.x << ", " << o.origin.y << ", " << o.origin.z
          << "\nIdentity: " << o.identity_producer << "\nAsset: " << o.asset_producer
          << "\nTransform: " << o.transform_producer << "\nPose: " << o.pose_producer << "\nMaterial: " << o.material_producer;
    } else s << "No selected record. Point near an object origin and Inspect.";
    s << play_features;
    std::lock_guard<std::mutex> lock(play_mutex);
    play_status=s.str();
}
bool SceneDebugView::pipeline(Image &bb) {
    if (root_ && depth_.width==bb.width && depth_.height==bb.height) return true;
    if (root_) { depth_.destroy(device_); r_->release_later(root_.Detach()); r_->release_later(pso_.Detach()); }
    D3D12_ROOT_PARAMETER param{}; param.ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; param.Constants.Num32BitValues=20;
    D3D12_ROOT_SIGNATURE_DESC root{}; root.NumParameters=1; root.pParameters=&param; root.Flags=D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ComPtr<ID3DBlob> blob,error,vs,ps;
    if (FAILED(D3D12SerializeRootSignature(&root,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error)) || FAILED(r_->dev->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&root_)))) return false;
    if (FAILED(D3DCompile(shader,sizeof shader,nullptr,nullptr,nullptr,"vs_main","vs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&vs,&error)) ||
        FAILED(D3DCompile(shader,sizeof shader,nullptr,nullptr,nullptr,"ps_main","ps_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&ps,&error))) { log("native: scene debug shader failed: %s",error?static_cast<char *>(error->GetBufferPointer()):"unknown"); return false; }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p{}; p.pRootSignature=root_.Get(); p.VS={vs->GetBufferPointer(),vs->GetBufferSize()}; p.PS={ps->GetBufferPointer(),ps->GetBufferSize()};
    const D3D12_INPUT_ELEMENT_DESC input{"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0}; p.InputLayout={&input,1};
    p.SampleMask=UINT_MAX; p.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID; p.RasterizerState.CullMode=D3D12_CULL_MODE_NONE; p.RasterizerState.DepthClipEnable=TRUE;
    p.BlendState.RenderTarget[0].RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_ALL;
    p.DepthStencilState.DepthEnable=TRUE; p.DepthStencilState.DepthWriteMask=D3D12_DEPTH_WRITE_MASK_ALL; p.DepthStencilState.DepthFunc=D3D12_COMPARISON_FUNC_LESS_EQUAL;
    p.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; p.NumRenderTargets=1; p.RTVFormats[0]=bb.res->GetDesc().Format; p.DSVFormat=DXGI_FORMAT_D24_UNORM_S8_UINT; p.SampleDesc.Count=1;
    if (FAILED(r_->dev->CreateGraphicsPipelineState(&p,IID_PPV_ARGS(&pso_)))) return false;
    return depth_.create(device_,bb.width,bb.height,1,1,D3DUSAGE_DEPTHSTENCIL,D3DFMT_D24S8,D3DPOOL_DEFAULT,false);
}
void SceneDebugView::draw(const std::shared_ptr<SceneGeometry> &mesh,const XMFLOAT4X4 &m,const float *color) {
    if (!mesh || mesh->triangles.empty()) return;
    auto &cached=meshes_[mesh.get()];
    if (cached.owner.expired()) {
        r_->release_later(cached.buffer.Detach()); cached={}; cached.owner=mesh;
        const auto vbytes=UINT(mesh->positions.size()*12), ibytes=UINT(mesh->triangles.size()*4);
        D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_UPLOAD}; D3D12_RESOURCE_DESC buffer{};
        buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER; buffer.Width=UINT64(vbytes)+ibytes; buffer.Height=buffer.DepthOrArraySize=buffer.MipLevels=buffer.SampleDesc.Count=1; buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(r_->dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&cached.buffer)))) return;
        void *data=nullptr; const D3D12_RANGE no_read{};
        if (FAILED(cached.buffer->Map(0,&no_read,&data))) return;
        memcpy(data,mesh->positions.data(),vbytes); memcpy(static_cast<uint8_t *>(data)+vbytes,mesh->triangles.data(),ibytes); cached.buffer->Unmap(0,nullptr);
        const auto gpu=cached.buffer->GetGPUVirtualAddress(); cached.vb={gpu,vbytes,12}; cached.ib={gpu+vbytes,ibytes,DXGI_FORMAT_R32_UINT}; cached.count=UINT(mesh->triangles.size());
    }
    if (!cached.buffer) return;
    r_->list->SetGraphicsRoot32BitConstants(0,16,&m,0); r_->list->SetGraphicsRoot32BitConstants(0,4,color,16);
    r_->list->IASetVertexBuffers(0,1,&cached.vb); r_->list->IASetIndexBuffer(&cached.ib); r_->list->DrawIndexedInstanced(cached.count,1,0,0,0);
}
void SceneDebugView::text(const std::string &s,unsigned row,unsigned width,unsigned height) {
    // Small in-frame legend, generated from fixed 5x7 glyph columns. No font/game UI dependency.
    static const uint8_t glyphs[][5]={
        {0x3e,0x51,0x49,0x45,0x3e},{0,0x42,0x7f,0x40,0},{0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4b,0x31},{0x18,0x14,0x12,0x7f,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3c,0x4a,0x49,0x49,0x30},{1,0x71,9,5,3},{0x36,0x49,0x49,0x49,0x36},{6,0x49,0x49,0x29,0x1e},
        {0x7e,0x11,0x11,0x11,0x7e},{0x7f,0x49,0x49,0x49,0x36},{0x3e,0x41,0x41,0x41,0x22},{0x7f,0x41,0x41,0x22,0x1c},{0x7f,0x49,0x49,0x49,0x41},{0x7f,9,9,9,1},{0x3e,0x41,0x49,0x49,0x7a},{0x7f,8,8,8,0x7f},{0,0x41,0x7f,0x41,0},{0x20,0x40,0x41,0x3f,1},{0x7f,8,0x14,0x22,0x41},{0x7f,0x40,0x40,0x40,0x40},{0x7f,2,0xc,2,0x7f},{0x7f,4,8,0x10,0x7f},{0x3e,0x41,0x41,0x41,0x3e},{0x7f,9,9,9,6},{0x3e,0x41,0x51,0x21,0x5e},{0x7f,9,0x19,0x29,0x46},{0x46,0x49,0x49,0x49,0x31},{1,1,0x7f,1,1},{0x3f,0x40,0x40,0x40,0x3f},{0x1f,0x20,0x40,0x20,0x1f},{0x3f,0x40,0x38,0x40,0x3f},{0x63,0x14,8,0x14,0x63},{7,8,0x70,8,7},{0x61,0x51,0x49,0x45,0x43}};
    auto m=std::make_shared<SceneGeometry>(); unsigned column=0;
    for (const auto c:s) {
        const auto index=c>='0'&&c<='9'?c-'0':c>='A'&&c<='Z'?c-'A'+10:-1;
        if (index>=0) for (unsigned x=0;x<5;++x) for (unsigned y=0;y<7;++y) if (glyphs[index][x]&(1u<<y)) {
            const float left=2.f*((row==UINT_MAX?width/2-5:12)+column*12+x*2)/width-1, right=left+4.f/width;
            const float top=1-2.f*((row==UINT_MAX?height/2-7:12+row*20)+y*2)/height, bottom=top-4.f/height;
            const auto n=uint32_t(m->positions.size()); m->positions.insert(m->positions.end(),{{left,top,0},{right,top,0},{right,bottom,0},{left,bottom,0}}); m->triangles.insert(m->triangles.end(),{n,n+1,n+2,n,n+2,n+3});
        }
        ++column;
    }
    const float white[]{1,1,1,0}; draw(m,matrix(XMMatrixIdentity()),white);
}
bool SceneDebugView::present(Image &bb,const ZoneLight *light) {
    if (!enabled_ || presented_frame_==r_->frame) return false;
    presented_frame_=r_->frame;
    registry.begin(light,r_->frame);
    registry.finish();
    const auto anchor = [&] { if (!camera_ready_ && light && light->position_ready) { target_={light->position[0],light->position[1]-1,light->position[2]}; eye_={target_.x-12,target_.y-8,target_.z-14}; camera_ready_=true; } };
    if (light && light->position_ready) {
        const XMFLOAT3 current{light->position[0],light->position[1],light->position[2]};
        if (follow_ && camera_ready_ && anchor_ready_) {
            const auto delta=XMLoadFloat3(&current)-XMLoadFloat3(&last_anchor_);
            XMStoreFloat3(&eye_,XMLoadFloat3(&eye_)+delta); XMStoreFloat3(&target_,XMLoadFloat3(&target_)+delta);
        }
        last_anchor_=current; anchor_ready_=true;
    } else { anchor_ready_=false; camera_ready_=false; inspected_=0; }
    anchor(); const bool consumed = commands(); anchor();
    const auto view=reference_?XMLoadFloat4x4(&reference_view_):XMMatrixLookAtRH(XMLoadFloat3(&eye_),XMLoadFloat3(&target_),XMVectorSet(0,-1,0,0));
    const auto projection=reference_?XMLoadFloat4x4(&reference_projection_):XMMatrixPerspectiveFovRH(XMConvertToRadians(65),float(bb.width)/bb.height,.1f,3000);
    XMFLOAT3 camera_eye=eye_; if(reference_) XMStoreFloat3(&camera_eye,XMMatrixInverse(nullptr,view).r[3]);
    if (dump_) {
        if(dump_geometry_id_) {
            for(const auto &[key,o]:registry.objects) if(o.entity_id==dump_geometry_id_ && o.geometry) {
                if(FILE *f=_wfopen((dll_dir()+L"\\scene-geometry.json").c_str(),L"w")) {
                    fprintf(f,"{\"id\":%u,\"frame\":%llu,\"pose_frame\":%llu,\"actor\":%u,\"world_space\":%s,\"world\":[",o.entity_id,registry.frame,o.pose_frame,unsigned(o.actor),o.world_space_geometry?"true":"false");
                    const float *w=&o.world._11;for(unsigned j=0;j<16;++j) fprintf(f,"%s%.9g",j?",":"",w[j]);
                    fprintf(f,"],\"positions\":[");bool first=true;
                    for(const auto &v:o.geometry->positions) {fprintf(f,"%s[%.9g,%.9g,%.9g]",first?"":",",v.x,v.y,v.z);first=false;}
                    fprintf(f,"],\"triangles\":[");first=true;
                    for(const auto index:o.geometry->triangles) {fprintf(f,"%s%u",first?"":",",index);first=false;}
                    fprintf(f,"]}");fclose(f);
                }
                break;
            }
            dump_geometry_id_=0;
        }
        registry.dump(dll_dir()+L"\\scene-registry.json");
        if (FILE *f=_wfopen((dll_dir()+L"\\scene-camera.json").c_str(),L"w")) {
            fprintf(f,"{\"frame\":%llu,\"epoch\":%llu,\"enabled\":%s,\"reference\":%s,\"eye\":[%g,%g,%g],\"target\":[%g,%g,%g],\"source\":\"owned geometry/materials; lighting parity unqualified; no reference draw replay\",\"reference_view\":[",r_->frame,registry.epoch,camera_?"true":"false",reference_?"true":"false",camera_eye.x,camera_eye.y,camera_eye.z,target_.x,target_.y,target_.z);
            for(unsigned i=0;i<16;++i) fprintf(f,"%s%.9g",i?",":"",reinterpret_cast<const float *>(&reference_view_)[i]);
            fprintf(f,"],\"reference_projection\":[");
            for(unsigned i=0;i<16;++i) fprintf(f,"%s%.9g",i?",":"",reinterpret_cast<const float *>(&reference_projection_)[i]);
            const auto &a=reference_material_.Ambient; const auto &d=reference_material_.Diffuse;
            fprintf(f,"],\"original_color\":%s,\"ff_at_environment\":{\"diffuse_source\":%lu,\"ambient_source\":%lu,\"ambient\":[%g,%g,%g,%g],\"diffuse\":[%g,%g,%g,%g]}",original_color?"true":"false",diffuse_source_,ambient_source_,a.r,a.g,a.b,a.a,d.r,d.g,d.b,d.a);
            fprintf(f,",\"mode\":\"%s\",\"filter\":%u,\"inspected\":%llu",camera_?(follow_?"follow":"fly"):"game",filter_,inspected_);
            fprintf(f,",\"owned_color_ready\":%s",owned_color_ready?"true":"false");
            if(light) fprintf(f,",\"celestial_direction\":[%.9g,%.9g,%.9g]",light->light.Direction.x,light->light.Direction.y,light->light.Direction.z);
            dump_observed_camera(device_,f);
            fprintf(f,",\"suppressed_scenery_draws\":%llu",suppressed_scenery_draws);
            fprintf(f,",\"detached_surfaces\":%u,\"detached_uncovered_scenery_in_view\":%u",detached_surfaces,detached_uncovered);
            fprintf(f,",\"detached_uncovered_pieces\":[%s]",detached_uncovered_list.c_str());
            {
                // What the game's own scenery routine did this frame: calls that reached a draw are listed, the rest counted.
                const bool current=original_frame==r_->frame; size_t calls=current?original_instances.size():0,silent=0,owned=0;
                fprintf(f,",\"original_instances\":{\"frame_current\":%s,\"entries\":[",current?"true":"false"); bool first_entry=true;
                if(current) for(const auto &i:original_instances) {
                    if(!i.passed && !i.suppressed) {++silent;continue;}
                    if(!i.passed) {++owned;continue;}
                    int pool=-1; unsigned index=0;
                    for(unsigned n=0;n<registry.pools.size();++n) if(registry.layout.placement_step && i.placement>=registry.pools[n].placements && i.placement-registry.pools[n].placements<uintptr_t(registry.pools[n].count)*registry.layout.placement_step) {pool=int(n);index=unsigned((i.placement-registry.pools[n].placements)/registry.layout.placement_step);}
                    fprintf(f,"%s{\"placement\":%u,\"pool\":%d,\"index\":%u,\"parent\":%s,\"fixed\":%s,\"reason\":\"%s\",\"detail\":\"%s\",\"passed\":%u,\"suppressed\":%u}",first_entry?"":",",unsigned(i.placement),pool,index,i.parent?"true":"false",i.fixed?"true":"false",i.reason,i.detail,i.passed,i.suppressed); first_entry=false;
                }
                fprintf(f,"],\"game_drew\":["); first_entry=true;
                if(current) for(const auto &i:original_instances) if(i.passed || i.suppressed) {fprintf(f,"%s%u",first_entry?"":",",unsigned(i.placement));first_entry=false;}
                fprintf(f,"],\"game_entered\":["); first_entry=true;
                if(current) for(const auto &i:original_instances) {fprintf(f,"%s%u",first_entry?"":",",unsigned(i.placement));first_entry=false;}
                fprintf(f,"],\"calls\":%zu,\"no_draw\":%zu,\"fully_owned\":%zu}",calls,silent,owned);
            }
            scenery_color_.dump_views(f);
            if(owned_actor_renderer) owned_actor_renderer->dump_views(f);
            if(eye_visibility) eye_visibility->dump(f);
            fprintf(f,"}\n"); fclose(f);
        }
        dump_=false;
    }
    // Acknowledge only after both dump files have been closed. Rolanberry dumps
    // are several MB; deleting the command earlier races the inspection reader.
    if (consumed) DeleteFileW(command_.c_str());
    for (auto i=meshes_.begin();i!=meshes_.end();) if (i->second.owner.expired()) { r_->release_later(i->second.buffer.Detach()); i=meshes_.erase(i); } else ++i;
    // One low-rate status snapshot, not per-object string formatting in the hot path.
    if (r_->frame%15==0 || inspect_) status();
    if (!camera_ || !pipeline(bb)) return false;
    if (!camera_ready_) return false;
    r_->ensure_open(); r_->transition(bb.res,bb.state,D3D12_RESOURCE_STATE_RENDER_TARGET); r_->transition(depth_.res,depth_.state,D3D12_RESOURCE_STATE_DEPTH_WRITE);
    const auto rt=bb.rtv_handle(device_,0), ds=depth_.dsv_handle(device_); const float clear[]{.025f,.035f,.06f,1};
    r_->list->OMSetRenderTargets(1,&rt,FALSE,&ds); r_->list->ClearRenderTargetView(rt,clear,0,nullptr); r_->list->ClearDepthStencilView(ds,D3D12_CLEAR_FLAG_DEPTH,1,0,0,nullptr);
    const D3D12_VIEWPORT vp{0,0,float(bb.width),float(bb.height),0,1}; const D3D12_RECT sc{0,0,LONG(bb.width),LONG(bb.height)};
    r_->list->RSSetViewports(1,&vp); r_->list->RSSetScissorRects(1,&sc); r_->list->SetGraphicsRootSignature(root_.Get()); r_->list->SetPipelineState(pso_.Get()); r_->list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const auto vp_matrix=view*projection;
    scenery_color_.inspection_filter(filter_);
    scenery_color_.independent_view(!reference_);
    const bool textured=scenery_color_.render(registry,bb,depth_,matrix(vp_matrix),camera_eye,light,matrix(view));
    scenery_color_.independent_view(false);
    detached_surfaces=textured?scenery_color_.last_surfaces():0; unsigned uncovered=0; std::string uncovered_list;
    scenery_color_.inspection_filter(0);
    r_->list->SetGraphicsRootSignature(root_.Get()); r_->list->SetPipelineState(pso_.Get());
    SceneStatusCounts counts{};
    size_t hidden=0,actors=0,actorless=0,drawn=0,unlocated=0,rendered=0;
    float best=.15f*.15f, best_depth=FLT_MAX;
    if (inspect_) { inspected_=0; inspected_generation_=0; }
    for (const auto &[k,o]:registry.objects) {
        ++counts[unsigned(o.status)]; hidden+=o.hidden; actors+=o.family==SceneFamily::Actor; actorless+=o.family==SceneFamily::Actor&&!o.actor; drawn+=o.game_draw_frame==registry.frame;
        if (o.hidden) continue;
        if (!o.transform_frame) { ++unlocated; continue; }
        if ((filter_==1 && o.status==SceneStatus::Current) ||
            (filter_==2 && o.family!=SceneFamily::Scenery && o.family!=SceneFamily::Fixed && o.family!=SceneFamily::Transport) ||
            (filter_==3 && o.family!=SceneFamily::Wind) || (filter_==4 && o.family!=SceneFamily::Actor)) continue;
        if (inspect_) {
            const auto clip=XMVector3TransformCoord(XMLoadFloat3(&o.origin),vp_matrix);
            XMFLOAT3 p; XMStoreFloat3(&p,clip);
            const float distance=p.x*p.x+p.y*p.y;
            if (p.z>0 && p.z<1 && (distance<best || (distance==best && p.z<best_depth))) {
                best=distance; best_depth=p.z; inspected_=k; inspected_generation_=o.generation;
            }
        }
        if (o.status==SceneStatus::Empty) continue;
        if (textured && (reference_?scenery_color_.covers(registry,o):scenery_color_.covers_eye(registry,o))) continue;
        if (o.family!=SceneFamily::Actor && o.family!=SceneFamily::Transport && !inspect_) {
            XMFLOAT3 p; XMStoreFloat3(&p,XMVector3TransformCoord(XMLoadFloat3(&o.origin),vp_matrix));
            if (p.z>0 && p.z<1 && fabsf(p.x)<1 && fabsf(p.y)<1) {
                if (uncovered<16) {
                    char item[256];
                    snprintf(item,sizeof item,"%s{\"key\":%llu,\"family\":%u,\"moving\":%s,\"owned\":%s,\"lights_ready\":%s,\"eye_lights_ready\":%s,\"inherits_lamp\":%s,\"area_ready\":%s,\"status\":%u}",
                        uncovered?",":"",static_cast<unsigned long long>(k),unsigned(o.family),o.moving?"true":"false",o.owned?"true":"false",
                        o.local_lights_ready?"true":"false",o.eye_local_lights_ready?"true":"false",o.inherits_lamp?"true":"false",
                        o.area_input && o.area_input->ready?"true":"false",unsigned(o.status));
                    uncovered_list+=item;
                }
                ++uncovered;
            }
        }
        const auto world=o.world_space_geometry?XMMatrixTranslation(o.origin.x-o.geometry_origin.x,o.origin.y-o.geometry_origin.y,o.origin.z-o.geometry_origin.z):XMLoadFloat4x4(&o.world);
        float color[]{.6f,.72f,.85f,1};
        if (o.family==SceneFamily::Wind) { color[0]=.18f;color[1]=.68f;color[2]=.3f; }
        else if (o.family==SceneFamily::Fixed) { color[0]=.15f;color[1]=.65f;color[2]=.95f; }
        else if (o.family==SceneFamily::Transport) { color[0]=.75f;color[1]=.35f;color[2]=1; }
        else if (o.family==SceneFamily::Actor) { color[0]=.25f;color[1]=.95f;color[2]=.9f; }
        if (o.status==SceneStatus::Stale) { color[0]=1;color[1]=.6f;color[2]=.12f; }
        if (o.status==SceneStatus::Unsupported) { color[0]=1;color[1]=.12f;color[2]=.7f; }
        if (o.status==SceneStatus::InteractionProxy) { color[0]=1;color[1]=.85f;color[2]=.2f; }
        const auto mesh=o.geometry?o.geometry:marker_;
        const auto transform=o.geometry?world:XMMatrixTranslation(o.origin.x,o.origin.y,o.origin.z);
        draw(mesh,matrix(transform*vp_matrix),color); ++rendered;
    }
    detached_uncovered=uncovered; detached_uncovered_list=std::move(uncovered_list);
    if (inspect_) { inspect_=false; status(); }
    text("X",UINT_MAX,bb.width,bb.height);
    text("M1 DETACHED  TEXTURED SCENERY  LIGHTING PARITY NOT YET QUALIFIED",0,bb.width,bb.height);
    text("CURRENT GEOM "+std::to_string(counts[0])+"  STALE "+std::to_string(counts[1])+"  UNSUPPORTED "+std::to_string(counts[2])+"  EMPTY "+std::to_string(counts[3])+"  PROXY "+std::to_string(counts[4])+"  HIDDEN "+std::to_string(hidden),1,bb.width,bb.height);
    text("ACTORS "+std::to_string(actors)+"  ACTORLESS "+std::to_string(actorless)+"  UNLOCATED "+std::to_string(unlocated)+"  GAME MATCHED "+std::to_string(drawn),2,bb.width,bb.height);
    text("TEXTURED SCENERY  BLUE FALLBACK  CYAN ACTORS  AMBER STALE  MAGENTA UNSUPPORTED",3,bb.width,bb.height);
    text("EPOCH "+std::to_string(registry.epoch)+"  FRAME "+std::to_string(registry.frame)+"  OBJECTS "+std::to_string(rendered),4,bb.width,bb.height);
    return true;
}
}
