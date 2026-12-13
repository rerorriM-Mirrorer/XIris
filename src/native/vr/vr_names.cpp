#include "vr_names.hpp"
#include "client_discovery.hpp"
#include "game.hpp"
#include "xi.hpp"
#include <cstring>

namespace xi12::native {
VrNames *VrNames::live_ = nullptr;
namespace {
template<class T> T rd(uintptr_t p) { T v; memcpy(&v, reinterpret_cast<void *>(p), sizeof v); return v; }
bool redirect(uintptr_t site,uintptr_t to) { const auto relative=uint32_t(to-site-5); return game::write_code(site+1,&relative,4); }
}
// The name loop and the pass that holds it, validated from the loaded client.
static uintptr_t find_name_loop(const ClientText &t) {
    const auto loop = t.find("8B 35 ?? ?? ?? ?? 85 F6 74 26 D9 86 ?? ?? ?? ?? D8 1D ?? ?? ?? ?? DF E0 25 00 01 00 00 75 0A 8B 16 8B CE FF 92 ?? ?? ?? ?? 8B 76 ?? 85 F6 75 DA");
    const auto pass = loop ? loop - 0x1ae : 0;
    if (!loop || !t.matches(pass,"A1 ?? ?? ?? ?? 83 38 60 0F 85 ?? ?? ?? ?? 8B 0D") || !t.matches(pass+0x236,"32 C0 C3") ||
        !t.data_operand(loop+2)) return 0;
    return loop;
}
bool VrNames::init_scope(void *owner, Scope scope) {
    if (pass_) return true;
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
void VrNames::shutdown() {
    if (!pass_) return;
    const auto original=uintptr_t(pass_);
    for (auto p:slots_) if (rd<uintptr_t>(p)==uintptr_t(&scope_hook)) game::write_code(p,&original,4);
    if(name_project_call_) {redirect(name_project_call_,uintptr_t(name_project_));name_project_call_=0;}
    pass_=nullptr; slots_.clear(); if (live_==this) live_=nullptr;
}
uint8_t __stdcall VrNames::name_project_hook(const float *world,int *screen) {
    auto &s=*live_;
    const auto seen=s.name_project_(world,screen);
    if (s.anchor_) s.anchor_(s.owner_,world,seen!=0);   // the name's place, for frame generation
    return seen;
}
}
