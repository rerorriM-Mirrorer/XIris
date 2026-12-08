#include "vr_names.hpp"
#include "client_discovery.hpp"
#include "vr_labels.hpp"
#include "character_eye_visibility.hpp"
#include "game.hpp"
#include "xi.hpp"
#include <DirectXMath.h>
#include <cmath>
#include <cstring>

namespace xi12::native {
VrNames *VrNames::live_ = nullptr;
namespace {
template<class T> T rd(uintptr_t p) { T v; memcpy(&v, reinterpret_cast<void *>(p), sizeof v); return v; }
bool redirect(uintptr_t site,uintptr_t to) { const auto relative=uint32_t(to-site-5); return game::write_code(site+1,&relative,4); }
uintptr_t name_head = 0, name_resume = 0, name_end = 0;
bool name_eye = false;
}
// The name loop and the pass that holds it, validated from the loaded client (shared by the eyes and the flat scope).
static uintptr_t find_name_loop(const ClientText &t) {
    const auto loop = t.find("8B 35 ?? ?? ?? ?? 85 F6 74 26 D9 86 ?? ?? ?? ?? D8 1D ?? ?? ?? ?? DF E0 25 00 01 00 00 75 0A 8B 16 8B CE FF 92 ?? ?? ?? ?? 8B 76 ?? 85 F6 75 DA");
    const auto pass = loop ? loop - 0x1ae : 0;
    if (!loop || !t.matches(pass,"A1 ?? ?? ?? ?? 83 38 60 0F 85 ?? ?? ?? ?? 8B 0D") || !t.matches(pass+0x236,"32 C0 C3") ||
        !t.data_operand(loop+2)) return 0;
    return loop;
}
bool VrNames::init_scope(void *owner, Scope scope) {
    if (pass_) return scope_ != nullptr;
    const auto t = ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
    const auto loop = find_name_loop(t);
    if (!loop) { log("native: name pass not found in this client; names stay in the world picture"); return false; }
    const auto pass = loop - 0x1ae;
    for (auto p=t.rdata_start;p+4<=t.rdata_start+t.rdata_size;p+=4) if (rd<uintptr_t>(p)==pass) slots_.push_back(p);
    if (slots_.size()!=1) { slots_.clear(); log("native: name pass dispatch slot ambiguous; names stay in the world picture"); return false; }
    pass_=reinterpret_cast<Pass>(pass); owner_=owner; scope_=scope; live_=this;
    const auto hook=uintptr_t(&scope_hook);
    if (!game::write_code(slots_[0],&hook,4)) { pass_=nullptr; slots_.clear(); live_=nullptr; return false; }
    log("native: name pass scope ready (dispatch slot only); pass +0x%X",unsigned(pass-uintptr_t(GetModuleHandleW(L"FFXiMain.dll"))));
    return true;
}
bool VrNames::init_anchors(Anchor anchor) {
    if (!pass_ || !scope_ || name_project_call_) return name_project_call_ && anchor_ == anchor;
    const auto t = ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
    const auto project_call = t.find("53 50 8B F9 C7 06 00 00 80 3F E8 ?? ?? ?? ?? 84 C0 75");
    const auto project = project_call ? t.branch(project_call+10) : 0;
    if (!project || !t.matches(project,"83 EC 50 56 8D 4C 24 14 E8")) {
        log("native: the name pass's projection call not found in this client; made frames keep each name where the real frame has it");
        return false;
    }
    name_project_=reinterpret_cast<NameProject>(project);
    anchor_=anchor;
    if (!redirect(project_call+10,uintptr_t(&name_project_hook))) { name_project_=nullptr; anchor_=nullptr; return false; }
    name_project_call_=project_call+10;
    return true;
}
uint8_t __cdecl VrNames::scope_hook() {
    auto &s=*live_;
    s.scope_(s.owner_,true);
    const auto result=s.pass_();   // the game's pass, once, unchanged
    s.scope_(s.owner_,false);
    return result;
}
bool VrNames::init(void *owner, Render render) {
    const auto t = ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
    const auto loop = find_name_loop(t);
    const auto pass = loop ? loop - 0x1ae : 0;
    const auto project_call = t.find("53 50 8B F9 C7 06 00 00 80 3F E8 ?? ?? ?? ?? 84 C0 75");
    const auto project = project_call ? t.branch(project_call+10) : 0;
    const auto text = t.find("66 83 B9 ?? ?? ?? ?? 00 75 ?? 8B 44 24 14 8B 4C 24 10 8B 54 24 0C 50 8B 44 24 0C 51 8B 4C 24 0C 52 50 51 E8");
    const auto view = project ? t.branch(project+0x27) : 0;
    const auto projection = project ? t.branch(project+0x77) : 0;
    // Offsets describe relationships inside matched routines, never a client build/address table.
    if (!loop || !project || !text || !t.matches(project,"83 EC 50 56 8D 4C 24 14 E8") ||
        !t.matches(view,"A1 ?? ?? ?? ?? 05 ?? ?? ?? ?? C3") || !t.matches(projection,"A1 ?? ?? ?? ?? 05 ?? ?? ?? ?? C3") ||
        t.data_operand(view+1)!=t.data_operand(projection+1)) {
        log("native: per-eye name pass contract unresolved; retaining anchored reference names"); return false;
    }
    head_=t.data_operand(loop+2); next_=rd<uint8_t>(loop+43); draw_slot_=rd<uint32_t>(loop+37); hide_=rd<uint32_t>(text+3);
    const auto depth_limit=t.data_operand(loop+18);
    const auto name_method=t.find("A0 ?? ?? ?? ?? 81 EC 18 01 00 00 84 C0 56 8B F1 57 8B 7E 70");
    const auto name_flags=t.find("8B 86 ?? ?? ?? ?? F6 C4 04 74 11 80 E4 FB C7 44 24 08 00 00 80 3F 89 86 ?? ?? ?? ??");
    if(!depth_limit || !name_method || !name_flags || name_flags<name_method || name_flags-name_method>0x400 ||
       rd<uint32_t>(name_flags+2)!=rd<uint32_t>(name_flags+24)) return false;
    game_depth_=rd<uint32_t>(loop+12); game_depth_limit_=rd<float>(depth_limit);
    native_name_=name_method; name_flags_=rd<uint32_t>(name_flags+2);
    if(game_depth_>65536 || name_flags_>65536 || (game_depth_&3) || (name_flags_&3)) return false;
    if (next_>128 || !next_ || draw_slot_>4096 || (draw_slot_&3) || hide_>65536 || (hide_&1)) return false;
    // Verify the draw slot's skeleton implementation reads the same hidden word
    // in text and icon wrappers, and the name loop dispatches exactly that slot.
    const auto icon = t.find("66 83 B9 ?? ?? ?? ?? 00 75 ?? 8B 44 24 0C 8B 4C 24 08 8B 54 24 04 50 51 52 E8");
    if (!icon || rd<uint32_t>(icon+3)!=hide_) return false;
    const auto draw=t.branch(text+35),cpu_project=draw?t.branch(draw+0x78):0;
    const auto get_transform=cpu_project?t.branch(cpu_project+0x35):0;
    if (!cpu_project || !get_transform || !t.matches(cpu_project,"81 EC C0 00 00 00 8D 4C 24 00 56 E8") ||
        !t.matches(get_transform,"8B 44 24 04 56 83 E8 02 57 74 36 48 74 1D") ||
        !t.matches(get_transform+0x19,"8D B1 ?? ?? ?? ?? B9 10 00 00 00 F3 A5") ||
        !t.matches(get_transform+0x2f,"8D B1 ?? ?? ?? ?? B9 10 00 00 00 F3 A5") ||
        !t.matches(get_transform+0x45,"8D B1 ?? ?? ?? ?? B9 10 00 00 00 F3 A5") ||
        t.branch(cpu_project+0x4a)!=get_transform || t.branch(cpu_project+0x5c)!=get_transform ||
        !t.data_operand(cpu_project+0x27)) return false;
    cdx_=t.data_operand(cpu_project+0x27); cdx_world_=rd<uint32_t>(get_transform+0x1b);
    cdx_projection_=rd<uint32_t>(get_transform+0x31); cdx_view_=rd<uint32_t>(get_transform+0x47);
    if (cdx_view_!=cdx_world_+64 || cdx_projection_!=cdx_view_+64 || cdx_projection_>65536) return false;
    for (auto p=t.rdata_start;p+4<=t.rdata_start+t.rdata_size;p+=4) if (rd<uintptr_t>(p)==pass) slots_.push_back(p);
    if (slots_.size()!=1) { slots_.clear(); return false; }
    pass_=reinterpret_cast<Pass>(pass); view_=reinterpret_cast<Matrix>(view); projection_=reinterpret_cast<Matrix>(projection);
    owner_=owner; render_=render; live_=this; timing_=cfg_int("native.vr_names_timing",0)!=0;
    name_head=head_; name_resume=loop+6; name_end=loop+0x30;
    if (!t.matches(name_end,"A1 ?? ?? ?? ?? 6A 01 6A 0E")) { shutdown(); return false; }
    memcpy(loop_saved_,reinterpret_cast<void *>(loop),6);
    uint8_t patch[6]{0xe9,0,0,0,0,0x90}; const auto relative=uint32_t(uintptr_t(&loop_hook)-loop-5); memcpy(patch+1,&relative,4);
    if (!game::write_code(loop,patch,6)) { shutdown(); return false; }
    loop_=loop;
    const auto hook=uintptr_t(&pass_hook);
    if (!game::write_code(slots_[0],&hook,4)) { shutdown(); return false; }
    name_project_=reinterpret_cast<NameProject>(project);
    if(!redirect(project_call+10,uintptr_t(&name_project_hook))) {shutdown();return false;}
    name_project_call_=project_call+10;
    log("native: per-eye name pass ready; original +0x%X, list next +0x%X, draw slot +0x%X, hidden word +0x%X",
        unsigned(pass-uintptr_t(GetModuleHandleW(L"FFXiMain.dll"))),next_,draw_slot_,hide_);
    init_cursor(t);
    if(!cursor_slot_) log("native: per-eye target arrow unavailable; retaining reference cursor");
    return true;
}
void VrNames::init_cursor(const ClientText &t) {
    const auto main=t.find("66 8B 86 ?? ?? ?? ?? 66 85 C0 74 32 0F BF 96 ?? ?? ?? ?? 6A 00 6A 00 6A 00 33 C9 8A 8E ?? ?? ?? ?? 68 80 80 80 E0 0F BF C0 8B 4C 8E ?? 68 00 00 80 3F 68 00 00 80 3F 52 50 E8");
    const auto draw=main?main-0x37c:0;
    const auto update=t.find("8B 0D ?? ?? ?? ?? 53 39 99 ?? ?? ?? ?? 74 46 8D BE ?? ?? ?? ?? 8D 96 ?? ?? ?? ?? 57 52 E8");
    const auto project=update?t.branch(update+0x1d):0;
    const auto sprite=main?t.branch(main+0x39):0;
    const auto color=main?t.branch(main-0x3a):0;
    const auto getter=t.find("8A 41 ?? 84 C0 75 03 33 C0 C3 8B 41 ?? C3");
    if (!draw || !project || !sprite || !color || !getter ||
        !t.matches(draw,"83 EC 08 56 8B F1 57 C6 44 24 0C 01 8A 46 65 84 C0 74 63") ||
        !t.matches(draw+0x3f6,"5F 5E 83 C4 08 C3") ||
        !t.matches(project,"8A 44 24 0C 84 C0 74 03 83 C1 ?? 8B 44 24 08 8B 54 24 04 50 52 E8") ||
        !t.matches(sprite,"83 EC 0C 53 55 56 8B F1 57") || !t.matches(sprite+0x69,"C2 20 00") ||
        t.branch(main+0x75)!=sprite || !t.data_operand(update+2) ||
        !t.matches(main+0x3e,"8A 86 ?? ?? ?? ?? 84 C0 74 32") ||
        !t.matches(color,"8B 44 24 04 53 55 56 85 C0 57 8B E9")) {
        log("native: per-eye target-arrow draw unresolved; retaining reference cursor"); return;
    }
    const auto manager=t.data_operand(update+2);
    if (t.data_operand(draw+0x78)!=manager) return;
    uintptr_t slot=0;
    for(auto p=t.rdata_start;p+4<=t.rdata_start+t.rdata_size;p+=4) if(rd<uintptr_t>(p)==draw) {if(slot)return;slot=p;}
    if(!slot)return;
    cursor_draw_=reinterpret_cast<CursorDraw>(draw);cursor_color_=reinterpret_cast<CursorColor>(color);
    cursor_project_=reinterpret_cast<CursorProject>(project);sprite_=reinterpret_cast<Sprite>(sprite);
    target_manager_=manager;target_sub_=rd<uint8_t>(project+10);target_actor_=rd<uint8_t>(getter+12);
    cursor_frame_=rd<uint32_t>(main+29);cursor_textures_=rd<uint8_t>(main+44);cursor_secondary_=rd<uint32_t>(main+0x40);
    if(target_sub_>128 || target_actor_>128 || cursor_frame_>4096 || cursor_textures_>128 || cursor_secondary_>4096) return;
    const auto hook=uintptr_t(&cursor_hook);
    if(!redirect(main-0x3a,uintptr_t(&cursor_color_hook))) return;
    cursor_color_call_=main-0x3a;
    if(!game::write_code(slot,&hook,4)) {redirect(cursor_color_call_,color);cursor_color_call_=0;return;}
    cursor_slot_=slot;
    for(unsigned i=0;i<2;++i) {
        const auto site=main+(i?0x75:0x39);
        if(redirect(site,uintptr_t(&cursor_sprite_hook)))cursor_sprite_calls_[i]=site;
    }
    log("native: per-eye target arrow ready; draw +0x%X, project +0x%X",unsigned(draw-uintptr_t(GetModuleHandleW(L"FFXiMain.dll"))),unsigned(project-uintptr_t(GetModuleHandleW(L"FFXiMain.dll"))));
}
void __fastcall VrNames::cursor_hook(uintptr_t object,void *) {
    auto &s=*live_; s.cursor_object_=object; s.secondary_color_=0xe04040d0;
    s.cursor_draw_(object); // Update/target state is never replayed.
    if(s.enabled_ && !rd<uint8_t>(object+0x65)) {s.cursor_scope_=true;s.render_(s.owner_,s);s.cursor_scope_=false;}
    s.cursor_object_=0;
}
uint32_t __fastcall VrNames::cursor_color_hook(uintptr_t object,void *,uint32_t a,uint32_t b,uint32_t c,uint32_t d,uint32_t e) {
    auto &s=*live_;const auto result=s.cursor_color_(object,a,b,c,d,e);
    if(s.cursor_object_==object)s.secondary_color_=result;
    return result;
}
void __fastcall VrNames::cursor_sprite_hook(uintptr_t image,void *,int x,int y,float a,float b,uint32_t color,uint32_t c,uint32_t d,uint32_t e) {
    auto &s=*live_;s.cursor_sprite_=s.enabled_;
    s.sprite_(image,x,y,a,b,color,c,d,e);
    s.cursor_sprite_=false;
}
void VrNames::draw_cursor() {
    const auto manager=rd<uintptr_t>(target_manager_);if(!manager || !cursor_object_)return;
    const auto frame=rd<uint8_t>(cursor_object_+cursor_frame_);
    const auto texture=rd<uintptr_t>(cursor_object_+cursor_textures_+frame*4);
    if(!texture)return;
    for(unsigned sub=0;sub<2;++sub) {
        if(sub && !rd<uint8_t>(cursor_object_+cursor_secondary_))continue;
        const auto context=manager+(sub?0:rd<uint8_t>(cursor_object_+cursor_secondary_)?target_sub_:0);
        const auto actor=rd<uintptr_t>(context+target_actor_);if(!actor)continue;
        const auto *answer=eye_answer(actor);
        if(answer && answer->state==CharacterEyeAnswer::Hidden)continue;
        const bool qualified=answer && answer->state!=CharacterEyeAnswer::Unavailable;
        auto &hidden=*reinterpret_cast<uint16_t *>(actor+hide_);const uint16_t saved_hide=qualified?hidden:0;
        if(qualified && (saved_hide & uint16_t(~1u)))continue;
        condition(qualified?answer:nullptr);
        if(qualified)hidden=saved_hide & uint16_t(~1u);
        int16_t x=0,y=0;
        const auto ok=cursor_project_(manager,&x,&y,sub?0:rd<uint8_t>(cursor_object_+cursor_secondary_)?1:0);
        if(qualified)hidden=saved_hide;
        if(ok && x) sprite_(texture,x,y-(sub?10:0),cursorscale,cursorscale,sub?secondary_color_:0xe0808080,0,0,0);
        condition(nullptr);
    }
}
const CharacterEyeAnswer *VrNames::eye_answer(uintptr_t actor) {
    const CharacterEyeAnswer *answer=nullptr;
    answer=character_eye_visibility(static_cast<Device *>(owner_),actor,eye_);
    if(!answer || answer->state==CharacterEyeAnswer::Unavailable)++unavailable;
    else if(answer->state==CharacterEyeAnswer::Hidden)++hidden;
    else if(answer->state==CharacterEyeAnswer::Conditional)++conditional;
    else ++visible;
    return answer;
}
void VrNames::condition(const CharacterEyeAnswer *answer) {
    character_eye_condition(static_cast<Device *>(owner_),answer);
}
void VrNames::shutdown() {
    if (!pass_) return;
    const auto original=uintptr_t(pass_);
    for (auto p:slots_) if (rd<uintptr_t>(p)==uintptr_t(&pass_hook) || rd<uintptr_t>(p)==uintptr_t(&scope_hook)) game::write_code(p,&original,4);
    if (loop_) { game::write_code(loop_,loop_saved_,6); loop_=0; }
    if(name_project_call_) {redirect(name_project_call_,uintptr_t(name_project_));name_project_call_=0;}
    if(cursor_slot_) {const auto original_cursor=uintptr_t(cursor_draw_);if(rd<uintptr_t>(cursor_slot_)==uintptr_t(&cursor_hook))game::write_code(cursor_slot_,&original_cursor,4);cursor_slot_=0;}
    if(cursor_color_call_) {redirect(cursor_color_call_,uintptr_t(cursor_color_));cursor_color_call_=0;}
    for(auto &site:cursor_sprite_calls_) if(site) {redirect(site,uintptr_t(sprite_));site=0;}
    if (timing_) { LARGE_INTEGER frequency; QueryPerformanceFrequency(&frequency);
        log("native: per-eye names passes=%llu candidates=%llu labels=%llu glyphs=%llu cpu_ms=%.6f cpu_us_per_candidate=%.6f cpu_us_per_label=%.6f cursor_draws=%llu",
            passes,candidates,labels,glyphs,double(ticks)*1000/frequency.QuadPart,candidates?double(ticks)*1e6/frequency.QuadPart/candidates:0,
            labels?double(ticks)*1e6/frequency.QuadPart/labels:0,cursor_draws);
        log("native: name eye admission unavailable=%llu hidden=%llu conditional=%llu visible=%llu unsupported_name_methods=%llu",
            unavailable,hidden,conditional,visible,unsupported_methods); }
    pass_=nullptr; slots_.clear(); enabled_=drawing_=false; if (live_==this) live_=nullptr;
}
uint8_t __cdecl VrNames::pass_hook() {
    auto &s=*live_;
    const auto result=s.pass_(); // Flat picture and original rules, once, unchanged.
    if (s.enabled_ && s.names_enabled_) s.render_(s.owner_,s);
    return result;
}
// `reference` turned toward `world` and level (its right stays horizontal: the world's vertical, the game's y, is its
// up's plane): the card camera (a label faces the player, level, still when the head moves). Row
// vectors; the view looks along +z when `forward` > 0 (D3D's), along -z otherwise.
static D3DMATRIX card_camera(const D3DMATRIX &reference,const float *world,float forward) {
    using namespace DirectX;
    const XMMATRIX r=XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&reference));
    XMVECTOR f=XMVector3Transform(XMVectorSet(world[0],world[1],world[2],1),r);   // the name in the camera's space
    if (XMVectorGetX(XMVector3LengthSq(f))<1e-12f) return reference;
    f=XMVector3Normalize(XMVectorSetW(f,0));
    // The world's vertical in the camera's space (its y row), turned to the camera's own up side (FFXI's y points down).
    XMVECTOR up=XMVector3Normalize(XMVectorSetW(r.r[1],0));
    if (XMVectorGetY(up)<0) up=XMVectorNegate(up);
    if (fabsf(XMVectorGetX(XMVector3Dot(up,f)))>.999f) return reference;   // (straight above or below: as the game's camera)
    const XMVECTOR right=XMVector3Normalize(forward>0?XMVector3Cross(up,f):XMVector3Cross(f,up));
    up=forward>0?XMVector3Cross(f,right):XMVector3Cross(right,f);
    const XMVECTOR z=forward>0?f:XMVectorNegate(f);
    // (A point's new coordinates are its dot products with the new axes: the axes as the matrix's columns.)
    const XMMATRIX turn=XMMatrixTranspose(XMMATRIX(right,up,z,XMVectorSet(0,0,0,1)));
    D3DMATRIX out; XMStoreFloat4x4(reinterpret_cast<XMFLOAT4X4 *>(&out),r*turn);
    return out;
}
uint8_t __stdcall VrNames::name_project_hook(const float *world,int *screen) {
    auto &s=*live_;
    if(!s.drawing_ || s.cursor_scope_) {
        const auto seen=s.name_project_(world,screen);
        VrLabels::projected(world,screen,seen!=0);   // a damage number's place, in the game's own pass
        if (s.anchor_) s.anchor_(s.owner_,world,seen!=0);   // (flat: the name's place, for frame generation)
        return seen;
    }
    // The name's card camera, kept until the next name's: the game lays the glyphs out with the camera after this call.
    auto *v=s.view_(); const auto cdx=rd<uintptr_t>(s.cdx_); auto *view_cache=reinterpret_cast<D3DMATRIX *>(cdx+s.cdx_view_);
    s.card_view=card_camera(s.reference_,world,s.card_projection._34);
    *v=s.card_view; *view_cache=s.card_view;
    memcpy(s.anchor_world,world,sizeof s.anchor_world);++s.anchor_serial;
    return s.name_project_(world,screen);
}
void VrNames::draw_eye(const D3DMATRIX &view,const D3DMATRIX &projection,const D3DMATRIX &reference,unsigned eye) {
    eye_=eye;
    auto *v=view_(),*p=projection_(); const auto saved_view=*v,saved_projection=*p;
    const auto cdx=rd<uintptr_t>(cdx_);
    auto *world_cache=reinterpret_cast<D3DMATRIX *>(cdx+cdx_world_);
    auto *view_cache=reinterpret_cast<D3DMATRIX *>(cdx+cdx_view_);
    auto *projection_cache=reinterpret_cast<D3DMATRIX *>(cdx+cdx_projection_);
    const auto saved_world_cache=*world_cache,saved_view_cache=*view_cache,saved_projection_cache=*projection_cache;
    eye_view=view; eye_projection=projection; reference_=reference;
    // Names: the game's camera, and the eye's projection centred (the same for both eyes: one card size); the target
    // arrow keeps the eye's own camera.
    card_projection=projection; card_projection._31=card_projection._32=0;
    const D3DMATRIX &pass_view=cursor_scope_ ? view : reference, &pass_projection=cursor_scope_ ? projection : card_projection;
    *view_cache=pass_view; *projection_cache=pass_projection;
    *v=pass_view; *p=pass_projection; drawing_=true; name_eye=!cursor_scope_;
    LARGE_INTEGER start{},end{}; if (timing_) QueryPerformanceCounter(&start);
    // The original pass supplies all render state, including alpha and font
    // stages. Only its actor-loop camera admission is replaced for this view.
    if(cursor_scope_) draw_cursor(); else pass_();
    condition(nullptr);
    if (timing_ && !cursor_scope_) { QueryPerformanceCounter(&end); ticks+=end.QuadPart-start.QuadPart; }
    if(!cursor_scope_) ++passes;
    drawing_=name_eye=false; *v=saved_view; *p=saved_projection;
    *world_cache=saved_world_cache; *view_cache=saved_view_cache; *projection_cache=saved_projection_cache;
}
void __cdecl VrNames::loop_eye() {
    auto &s=*live_;
    for (auto actor=rd<uintptr_t>(s.head_);actor;actor=rd<uintptr_t>(actor+s.next_)) {
        const auto *answer=s.eye_answer(actor);
        if(answer && answer->state==CharacterEyeAnswer::Hidden)continue;
        const auto fn=rd<uintptr_t>(rd<uintptr_t>(actor)+s.draw_slot_);
        const bool eligible=answer && answer->state!=CharacterEyeAnswer::Unavailable;
        const bool qualified=eligible && fn==s.native_name_;
        // Missing character/method coverage keeps the original name-loop admission and original flags.
        // It does not infer eye visibility or acquire names behind the game camera.
        if(!qualified && !(rd<float>(actor+s.game_depth_)>=s.game_depth_limit_))continue;
        if(eligible && !qualified && !s.unsupported_methods++) {
            const auto base=uintptr_t(GetModuleHandleW(L"FFXiMain.dll"));
            log("native: name method +0x%X lacks a scoped-state contract; retaining its original admission",unsigned(fn-base));
        }
        auto &hide=*reinterpret_cast<uint16_t *>(actor+s.hide_); const uint16_t saved_hide=qualified?hide:0;
        if (qualified && (saved_hide & uint16_t(~1u))) continue;
        const auto saved_flags=qualified?rd<uint32_t>(actor+s.name_flags_):0;
#ifdef XI12_SCENE_DEBUG
        static bool noted_helpers=false;
        if(s.timing_ && !noted_helpers) {
            const auto base=uintptr_t(GetModuleHandleW(L"FFXiMain.dll")),table=rd<uintptr_t>(actor);
            log("native: name helper observation table=+0x%X name=+0x%X anchor=+0x%X adjust=+0x%X",unsigned(table-base),unsigned(fn-base),unsigned(rd<uintptr_t>(table+0xb4)-base),unsigned(rd<uintptr_t>(table+0x1c4)-base));
            noted_helpers=true;
        }
#endif
        s.condition(eligible?answer:nullptr);
        // Only qualified eye replay may ignore the mixed scratch bit. Its GPU count still decides every draw.
        if(qualified)hide=saved_hide & uint16_t(~1u);
        const auto before=s.glyphs;
        reinterpret_cast<void (__thiscall *)(uintptr_t)>(fn)(actor);
        if(qualified) {hide=saved_hide;memcpy(reinterpret_cast<void *>(actor+s.name_flags_),&saved_flags,sizeof saved_flags);}
        s.condition(nullptr); // also flushes this label's batched glyphs under its condition
        if(s.glyphs!=before)++s.labels;
        ++s.candidates;
    }
}
void __declspec(naked) VrNames::loop_hook() {
    __asm {
        cmp byte ptr [name_eye],0
        jne eye
        mov esi,dword ptr [name_head]
        mov esi,dword ptr [esi]
        jmp dword ptr [name_resume]
    eye:
        pushfd
        pushad
        call loop_eye
        popad
        popfd
        jmp dword ptr [name_end]
    }
}
}
