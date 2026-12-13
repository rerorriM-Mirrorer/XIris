#include "actor_view_fade.hpp"
#include "scene_registry.hpp"
#include "owned_actor_renderer.hpp"
#include "client_discovery.hpp"
#include "game.hpp"
#include "guarded_read.hpp"
#include "xi.hpp"
#include <intrin.h>
#include <unordered_map>

namespace xi12::native {
namespace {
using Point=uint32_t(__thiscall *)(uintptr_t,uint32_t,float *);
struct FadeClient {
    SceneRegistry *scene=nullptr;ClientText text{};
    uintptr_t point=0,local_point=0,size=0,controller=0,player=0,fishing=0,first_person=0;
    uintptr_t point_site=0,clock_site=0,clock=0;
    uint8_t point_saved[6]{},clock_saved[5]{};
    bool enabled=false,audit=false,head_ready=false;
    uint64_t frame=UINT64_MAX;std::array<float,3> head{};
    std::unordered_map<uintptr_t,bool> cohorts;
} client;
bool replace_call(uintptr_t site,uintptr_t target,unsigned size) {
    uint8_t bytes[6]{0xe8,0,0,0,0,0x90};const uint32_t delta=uint32_t(target-site-5);memcpy(bytes+1,&delta,4);
    return game::write_code(site,bytes,size);
}
SceneObject *object(uintptr_t actor){
    if(!client.scene)return nullptr;
    const auto found=client.scene->actors.find(actor);if(found==client.scene->actors.end())return nullptr;
    const auto entry=client.scene->objects.find(found->second);
    return entry!=client.scene->objects.end() && entry->second.actor==actor?&entry->second:nullptr;
}
bool cohort(uintptr_t actor) {
    const auto table=rd<uintptr_t>(actor);
    const auto known=client.cohorts.find(table);if(known!=client.cohorts.end())return known->second;
    const bool valid=rd<uintptr_t>(table+0x1c4)==client.point && rd<uintptr_t>(table+0x1c8)==client.local_point &&
        client.text.matches(rd<uintptr_t>(table+0x44),"33 C0 8A 81 63 06 00 00 C3") &&
        client.text.matches(rd<uintptr_t>(table+0x260),"8A 81 AC 08 00 00 83 E0 01 C3") &&
        client.text.matches(rd<uintptr_t>(table+0x1bc),"8D 81 FC 05 00 00 C3");
    client.cohorts.emplace(table,valid);
    if(!valid)log("native: head body fade unverified actor vtable; native-alpha fallback");
    return valid;
}
bool tail(uintptr_t actor,BodyNearInput &in) {
    in.blocked=(rd<uint8_t>(actor+0x8ac)&1)!=0;
    const auto entity=rd<uintptr_t>(actor+0x70);
    in.half=entity && (rd<uint32_t>(entity+0x130)&(1u<<18));
    in.no_fade=entity && (rd<uint32_t>(entity+0x12c)&(1u<<26));
    const auto player=reinterpret_cast<uintptr_t(__cdecl *)()>(client.player)();
    if(!entity || !(rd<uint32_t>(entity+0x1d0)&0xffffff1fu) || !player || player==entity ||
        !rd<uintptr_t>(player+0xa0) || rd<uintptr_t>(player+0xa4)==actor ||
        !reinterpret_cast<uint8_t(__thiscall *)(uintptr_t,uint32_t)>(client.fishing)(player,0xff))return true;
    const auto own=rd<uintptr_t>(player+0xa0);
    if(!cohort(own))return false;
    const float dx=rd<float>(actor+0x5fc)-rd<float>(own+0x5fc),dz=rd<float>(actor+0x604)-rd<float>(own+0x604);
    in.fishing=true;in.fishing_distance=float(std::sqrt(double(float(dx*dx))+float(dz*dz)));return true;
}
bool inputs(uintptr_t actor,BodyNearInput &in) {
    if(!cohort(actor))return false;
    alignas(16) float point[4]{};
    reinterpret_cast<Point>(client.point)(actor,12,point); // pure published-palette query, no pose/clock update
    std::copy_n(point,3,in.point.begin());
    const double size=reinterpret_cast<double(__stdcall *)(uintptr_t)>(client.size)(actor)*double(1.2f);
    body_near_size(in,size,rd<uintptr_t>(actor+0x85c)!=0);
    in.scalar=float(rd<uint8_t>(actor+0x663))*(1.f/128);
    if(!tail(actor,in))return false;
    return std::isfinite(in.point[0]) && std::isfinite(in.point[1]) && std::isfinite(in.point[2]) &&
        std::isfinite(in.outer) && in.outer>in.inner;
}
// Observes the ONE native point call inside the native producer. The validated call is at a point with an empty
// x87 stack; forwards the exact ABI once. Only diagnostic/private memory is changed. Native R/r/scalar are copied
// from this call site's verified stack layout, not reconstructed from a later frame's camera/pose snapshot.
uint32_t __fastcall observe_point(uintptr_t actor,void *,uint32_t id,float *out) {
    const auto stack=uintptr_t(_AddressOfReturnAddress())+12;
    const auto result=reinterpret_cast<Point>(rd<uintptr_t>(rd<uintptr_t>(actor)+0x1c4))(actor,id,out);
    if(auto *o=object(actor)) {
        auto &s=*o->view_fade;s.native_input={};std::copy_n(out,3,s.native_input.point.begin());
        s.native_input.outer=rd<float>(stack+0x10);s.native_input.inner=rd<float>(stack+0x14);s.native_input.scalar=rd<float>(stack+8);
        const bool known_tail=cohort(actor) && tail(actor,s.native_input);
        const auto camera=reinterpret_cast<uintptr_t(__cdecl *)()>(client.controller)();
        for(unsigned i=0;i<3;++i)s.native_eye[i]=rd<float>(camera+0x44+i*4);
        s.native_expected=body_near(s.native_input,s.native_eye);s.native_tick=client.scene->actor_scene_ticks;
        s.audit_valid=known_tail && !rd<uint8_t>(client.first_person); // forced-follow first-person branch is camera policy, not mirrored here
    }
    return result;
}
float __fastcall arrival_clock(uintptr_t actor,void *) {
    const float delta=reinterpret_cast<float(__cdecl *)()>(client.clock)();
    if(!client.head_ready)return delta; // Inactive eyes: original call once, no private progression or body queries.
    if(auto *o=object(actor)) {
        auto &s=*o->view_fade;const auto model=rd<uintptr_t>(actor+0x6b8);const auto native=rd<float>(actor+0x59c);
        // Native-only arrival progression: execute our bookkeeping only when the original itself chose its
        // load-fade increment branch. Do not repeat readiness, animation or simulation and never write +59c.
        if(!s.arrival_valid || s.model!=model || native<s.last_native_arrival) {s.model=model;s.arrival=native;s.arrival_valid=true;}
        s.arrival=float((std::min)(1.,double(s.arrival)+double(delta)*double(.03125f)));s.clock_seen=true;
    }
    return delta;
}
__declspec(naked) void arrival_thunk(){__asm {mov ecx,esi
    jmp arrival_clock}}
}
void actor_view_fade_init(SceneRegistry &scene) {
    if(client.scene)return;
    const bool enabled=cfg_int("native.vr_stereo",0) && cfg_int("native.vr_body_fade",1); // eyes only; 0 turns it off
    const bool audit=cfg_int("native.vr_body_fade_audit",0)!=0;
    if(!enabled && !audit)return;
    auto text=ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
    const auto producer=text.find("83 EC 3C 56 57 8B F9 8B 07 FF 50 44 89 44 24 14 C7 44 24 18 00 00 00 00");
    const auto world=text.find("83 EC 58 53 8B 5C 24 64 55 56 8B F1 57 8D BE 78 06 00 00 57 53 E8");
    const auto local=text.find("83 EC 14 53 8B 5C 24 20 55 56 8B F1 57 8D BE 78 06 00 00 57 53 E8");
    const auto size=text.find("8B 4C 24 04 83 EC 10 8D 54 24 00 8B 01 52 6A 2C FF 90 C8 01 00 00 D9 44 24 08");
    const auto point=producer?text.find("8B 17 8D 44 24 34 50 6A 0C 8B CF FF 92 C4 01 00 00 E8 ?? ?? ?? ?? 83 C0 44"):0;
    const auto fish=text.find("E8 ?? ?? ?? ?? 8B D8 85 DB 0F 84 ?? ?? ?? ?? 3B DE 0F 84 ?? ?? ?? ?? 68 FF 00 00 00 8B CB E8 ?? ?? ?? ?? 84 C0");
    const auto first=text.find("A0 ?? ?? ?? ?? 53 84 C0 BB 1F FF FF FF");
    const auto clock=text.find("8B 8E 9C 05 00 00 89 4C 24 14 E8 ?? ?? ?? ?? D8 0D ?? ?? ?? ?? D8 44 24 14");
    const auto controller=point?text.branch(point+17):0,delta=clock?text.branch(clock+10):0;
    // (0 when a call no longer leads into the game's own code, another add-on's redirect for one: then nothing is called.)
    const auto player=fish?text.branch(fish):0,fishing=fish?text.branch(fish+30):0,first_person=first?text.data_operand(first+1):0;
    // Validate the instruction relationships/layout, not a build number or address table. The query methods'
    // component path only reads the published bone palette (no animate/OnMove call); unknown cohorts keep native.
    if(!producer || !world || !local || !size || !point || !fish || !first || !clock || !player || !fishing || !first_person ||
        !text.matches(world+0x290,"C2 08 00") || !text.matches(local+0x19f,"C2 08 00") ||
        !text.matches(size+0x30,"83 C4 10 C2 04 00") || !text.matches(controller,"A1 ?? ?? ?? ?? 8B 40 50 C3") ||
        !tick_function(text,delta) ||
        !text.find("C7 44 24 0C 00 00 00 3F 80 A7 B2 00 00 00 DF") ||
        !text.find("8B 88 2C 01 00 00 C1 E9 1A F6 C1 01")) {
        log("native: head body fade contracts unresolved; retaining native alpha");return;
    }
    client.scene=&scene;client.text=text;client.point=world;client.local_point=local;client.size=size;client.controller=controller;
    client.player=player;client.fishing=fishing;client.first_person=first_person;
    client.audit=audit;
    if(audit) {memcpy(client.point_saved,reinterpret_cast<void *>(point+11),6);
        if(replace_call(point+11,uintptr_t(&observe_point),6))client.point_site=point+11;}
    if(enabled) {memcpy(client.clock_saved,reinterpret_cast<void *>(clock+10),5);client.clock=delta;
        if(replace_call(clock+10,uintptr_t(&arrival_thunk),5)){client.clock_site=clock+10;client.enabled=true;}}
    log("native: head body fade enabled=%u audit=%u point=+%X radius=+%X (shared head, private arrival)",client.enabled,client.point_site!=0,unsigned(world-uintptr_t(GetModuleHandleW(L"FFXiMain.dll"))),unsigned(size-uintptr_t(GetModuleHandleW(L"FFXiMain.dll"))));
}
void actor_view_fade_shutdown() {
    if(client.point_site)game::write_code(client.point_site,client.point_saved,6);
    if(client.clock_site)game::write_code(client.clock_site,client.clock_saved,5);
    client={};
}
void actor_view_fade_after_update(uintptr_t actor) {
    if(!client.audit && !client.head_ready)return;
    if(auto *o=object(actor)) {
        auto &s=*o->view_fade;s.last_native_arrival=rd<float>(actor+0x59c);
        if(client.audit && client.enabled && client.head_ready && s.clock_seen && s.model==rd<uintptr_t>(actor+0x6b8) && !rd<uint8_t>(client.first_person)){
            ++s.arrival_samples;s.arrival_mismatches+=!(std::abs(s.arrival-s.last_native_arrival)<=1e-6f);
            s.minimum_native_arrival=(std::min)(s.minimum_native_arrival,s.last_native_arrival);
        }
        if(s.native_tick==client.scene->actor_scene_ticks){
            s.native_result=rd<float>(actor+0x664);
            if(s.audit_valid){++s.audit_samples;const auto error=std::abs(s.native_result-s.native_expected);
                s.audit_max_error=(std::max)(s.audit_max_error,error);s.audit_mismatches+=!(error<=2e-6f);}
        }
    }
}
void actor_view_fade_end_frame(uint64_t frame) {
    if(client.frame!=frame)client.head_ready=false;
}
void actor_view_fade_head(const SceneRegistry &scene,uint64_t frame,const std::array<float,3> &head) {
    if(client.scene!=&scene || !client.enabled)return;
    const bool valid=std::all_of(head.begin(),head.end(),[](float v){return std::isfinite(v);});
    if(valid && !client.head_ready)for(const auto &[key,o]:scene.actor_objects){
        // A new active-eye session must observe this model's native clock before replacing its alpha.
        o->view_fade->clock_seen=false;o->view_fade->arrival_valid=false;
    }
    client.frame=frame;client.head=head;client.head_ready=valid;
}
uint8_t actor_view_fade_alpha(const SceneRegistry &scene,const SceneObject &o) {
    if(client.scene!=&scene || !client.enabled || !client.head_ready || client.frame!=scene.frame || !o.actor)return owned_actor_alpha(o.actor);
    auto &s=*o.view_fade;
    if(s.frame!=scene.frame) {
        s.frame=scene.frame;s.input={};s.ready=s.clock_seen && s.model==rd<uintptr_t>(o.actor+0x6b8) && inputs(o.actor,s.input);
        if(s.ready){s.near_value=body_near(s.input,client.head);s.alpha=body_draw_alpha(s.arrival_valid?s.arrival:rd<float>(o.actor+0x59c),s.near_value);}
        else s.alpha=owned_actor_alpha(o.actor);
    }
    return s.alpha;
}
void actor_view_fade_dump(FILE *f,const SceneObject &o) {
    static const ActorViewFadeState none;   // (a scenery piece has none: its empty values are written, as before)
    const auto &s=o.view_fade ? *o.view_fade : none;
    const auto number=[&](float v){if(std::isfinite(v))fprintf(f,"%.9g",v);else fputs("null",f);};
    const auto array=[&](const std::array<float,3> &v){fputc('[',f);for(unsigned i=0;i<3;++i){if(i)fputc(',',f);number(v[i]);}fputc(']',f);};
    fprintf(f,",\"head_fade_audit\":{\"samples\":%llu,\"mismatches\":%llu,\"max_error\":",s.audit_samples,s.audit_mismatches);number(s.audit_max_error);
    fprintf(f,",\"arrival_samples\":%llu,\"arrival_mismatches\":%llu,\"minimum_native_arrival\":",s.arrival_samples,s.arrival_mismatches);number(s.minimum_native_arrival);fputc('}',f);
    fprintf(f,",\"head_fade\":{\"enabled\":%s,\"ready\":%s,\"frame\":%lld,\"alpha\":%u,\"near\":",client.enabled?"true":"false",s.ready?"true":"false",s.frame==UINT64_MAX?-1ll:(long long)s.frame,unsigned(s.alpha));number(s.near_value);
    fputs(",\"arrival\":",f);number(s.arrival);fputs(",\"point\":",f);array(s.input.point);
    fputs(",\"outer\":",f);number(s.input.outer);fputs(",\"inner\":",f);number(s.input.inner);fputs(",\"scalar\":",f);number(s.input.scalar);
    fprintf(f,",\"blocked\":%s,\"half\":%s,\"no_fade\":%s,\"fishing\":%s,\"fishing_distance\":",s.input.blocked?"true":"false",s.input.half?"true":"false",s.input.no_fade?"true":"false",s.input.fishing?"true":"false");number(s.input.fishing_distance);
    fprintf(f,",\"native_tick\":%lld,\"audit_valid\":%s,\"native_expected\":",s.native_tick==UINT64_MAX?-1ll:(long long)s.native_tick,s.audit_valid?"true":"false");number(s.native_expected);
    fputs(",\"native_result\":",f);number(s.native_result);fputs(",\"native_eye\":",f);array(s.native_eye);
    fputs(",\"native_point\":",f);array(s.native_input.point);fputs(",\"head\":",f);array(client.head);fputc('}',f);
}
}
