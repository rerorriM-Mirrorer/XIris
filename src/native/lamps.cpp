#include "lamps.hpp"
#include "client_discovery.hpp"
#include "native.hpp"
#include "game.hpp"
#include "xi.hpp"
#include <algorithm>
#include <array>
#include <unordered_map>
#include <vector>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace xi12::native {
namespace {
template<class T> T rd(uintptr_t p) { T v;memcpy(&v,reinterpret_cast<const void *>(p),sizeof v);return v; }
void jump(uint8_t *out,uintptr_t at,uintptr_t target) { out[0]=0xe9;const auto rel=int32_t(target-at-5);memcpy(out+1,&rel,4); }
bool finite(const DirectX::XMFLOAT3 &v) { return std::isfinite(v.x)&&std::isfinite(v.y)&&std::isfinite(v.z); }
// Memory is asked about before a structure new to us is read from it; the regions already asked about answer for their
// neighbours. Windows answers this game's process slowly (30 to 40 us a question), and a town part's new lamps asked
// about a thousand times over a few frames: the lights of one file share their parents' regions. So the lights met in
// one frame share a reader (frame_reader: forgotten at the next frame and whenever the game frees an object); a file
// read whole has its own.
struct Reader {
    struct Region { uintptr_t base=0,end=0; } regions[32];
    unsigned next=0;
    bool operator()(uintptr_t p,size_t size) {
        for(const Region &r:regions) if(p>=r.base && p+size<=r.end) return true;
        MEMORY_BASIC_INFORMATION m{};
        ++g_hitch.queries;
        if(!p || !VirtualQuery(reinterpret_cast<const void *>(p),&m,sizeof m) || m.State!=MEM_COMMIT || (m.Protect&(PAGE_NOACCESS|PAGE_GUARD))) return false;
        Region &r=regions[next++%32];
        r.base=uintptr_t(m.BaseAddress);r.end=r.base+m.RegionSize;
        return p+size<=r.end;
    }
};
Reader g_frame_reader;
uint64_t g_frame_reader_frame=~0ull;
Reader &frame_reader(uint64_t frame) {
    if(frame!=g_frame_reader_frame) { g_frame_reader={};g_frame_reader_frame=frame; }
    return g_frame_reader;
}
// A resource of a data file in memory (confirmed here
// by the lights before use): its name at +0x20 (four characters), the word with its kind in the low seven bits at
// +0x24 (5: a generator), a handle to its parent directory at +0x28, and a handle to the next resource of the file at
// +0x08 (a handle: the address of a slot that holds the resource's address).
constexpr uint32_t kName=0x20,kKind=0x24,kParent=0x28,kNext=0x08,kGenerator=5;
// A generator's setup: the block with op 1 in its second stream (the stream before the one the interpreter runs each
// frame, layout.stream - 4; blocks as that one's: op in the low byte, length in words in the next five bits). In the
// block's payload: what it shows at +8 (four characters), its place at +16, what it makes at +29 (0x47 a point light,
// 0x0B a flat picture, 0x0E a picture sheet). The zone's data file has the same layout.
struct Setup { uint32_t shown=0; DirectX::XMFLOAT3 at{}; uint8_t makes=0; uintptr_t block=0; };
bool read_setup(Reader &readable,uintptr_t generator,uint32_t stream,Setup &out) {
    if(stream<4 || !readable(generator+stream-4,4)) return false;
    auto code=rd<uintptr_t>(generator+stream-4);
    for(unsigned n=0;n<64;++n) {
        if(!readable(code,40)) return false;
        const auto word=rd<uint32_t>(code),op=word&255,length=((word>>8)&31)*4;
        if(!op || length<4) return false;
        if(op==1 && length>=36) { out.shown=rd<uint32_t>(code+12);out.at=rd<DirectX::XMFLOAT3>(code+20);out.makes=rd<uint8_t>(code+33);out.block=code;return true; }
        code+=length;
    }
    return false;
}
// A placed picture: a flat picture or a picture sheet with a place of its own.
bool placed(const Setup &s) { return (s.makes==0x0b || s.makes==0x0e) && finite(s.at) && (s.at.x!=0 || s.at.y!=0 || s.at.z!=0); }
// A resource's name and its parents', up to the data file it came from. `tags`: its own name first; returns how many,
// 0 where the walk meets memory it cannot read. `root`: the data file's top resource.
// (A name shorter than four characters is filled up with zeros: Lower Jeuno's lights for characters, `c9` to `c50`.)
bool printable(uint32_t tag) {
    bool ended=false;
    for(unsigned i=0;i<4;++i) {
        const auto c=(tag>>(8*i))&255;
        if(!c) { if(!i) return false; ended=true; }
        else if(ended || c<32 || c>126) return false;
    }
    return true;
}
unsigned chain(Reader &readable,uintptr_t resource,uint32_t tags[8],uintptr_t &root) {
    unsigned n=0;uintptr_t seen[8]{};
    for(uintptr_t p=resource;p && n<8;) {
        if(!readable(p,0x2c)) return 0;
        bool again=false;
        for(unsigned i=0;i<n;++i) again=again || seen[i]==p;
        if(again) break;
        seen[n]=p;tags[n++]=rd<uint32_t>(p+kName);root=p;
        const auto handle=rd<uintptr_t>(p+kParent);
        p=handle && readable(handle,4)?rd<uintptr_t>(handle):0;
    }
    return n;
}
// A data file read whole: from its top resource along the links to the next resource, every generator whose parents
// end at that top resource, and of those the placed pictures. No C++ objects in here: a fault while reading ends the
// read as unsound instead of the game. Unsound too: memory that cannot be read, more than fits, links that never end.
struct Placed { uint32_t tags[8]; unsigned levels; uint32_t shown; bool sheet; DirectX::XMFLOAT3 at; uintptr_t folder; };
// The file's textures (0x20: its name, 16 characters, at +0x31, as scene/recipes.cpp reads a model's) and models (0x2E),
// with the folder each is in: what a placed picture shows is looked up among them by its four-character name.
constexpr uint8_t kTexture=0x20,kModel=0x2e;
struct Painted { uintptr_t at; uint32_t tag; uint8_t kind; uintptr_t folder; };
unsigned read_file(uintptr_t root,uint32_t stream,uintptr_t *generators,unsigned generator_room,unsigned &generator_count,
                   Placed *out,unsigned room,unsigned &resources,bool &sound,Painted *painted,unsigned painted_room,unsigned &painted_count) {
    unsigned count=0;generator_count=0;resources=0;sound=true;painted_count=0;
    __try {
        Reader readable;
        for(uintptr_t p=root;p;) {
            if(++resources>400000 || !readable(p,0x30)) { sound=false;break; }
            const auto kind=uint8_t(rd<uint32_t>(p+kKind)&127);
            if(kind==kGenerator || kind==kTexture || kind==kModel) {
                uint32_t tags[8]{};uintptr_t top=0;
                const unsigned levels=chain(readable,p,tags,top);
                const auto parent=rd<uintptr_t>(p+kParent);
                const uintptr_t folder=parent && readable(parent,4) ? rd<uintptr_t>(parent) : 0;
                if(top==root && kind==kGenerator) {
                    if(generator_count==generator_room) { sound=false;break; }
                    generators[generator_count++]=p;
                    Setup setup{};
                    if(read_setup(readable,p,stream,setup) && placed(setup)) {
                        if(count==room) { sound=false;break; }
                        Placed &o=out[count++];
                        memcpy(o.tags,tags,sizeof o.tags);o.levels=levels;o.shown=setup.shown;o.sheet=setup.makes==0x0e;o.at=setup.at;o.folder=folder;
                    }
                } else if(top==root && painted_count<painted_room) painted[painted_count++]={p,rd<uint32_t>(p+kName),kind,folder};
            }
            const auto handle=rd<uintptr_t>(p+kNext);
            if(!handle) break;
            if(!readable(handle,4)) { sound=false;break; }
            p=rd<uintptr_t>(handle);
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { sound=false; }
    return count;
}
// Copies `n` bytes the game holds; false where they cannot be read (no C++ objects in here).
bool copy_out(uintptr_t from,void *to,size_t n) {
    __try {
        Reader readable;
        if(!n || !readable(from,n)) return false;
        memcpy(to,reinterpret_cast<const void *>(from),n);
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
using TextureName=std::array<char,16>;
// What a resource named by a placed picture is painted as: a texture by its own name; a model by every name of the
// file's textures its data holds (each 16 characters, on a four-byte boundary, as the zone's model data has them),
// a plant before a crystal before a window. `named`: a name was read.
LampGlow painted_as(const Painted &r,const std::vector<TextureName> &textures,bool &named) {
    named=false;
    if(r.kind==kTexture) {
        char n[16];
        if(!copy_out(r.at+0x31,n,16)) return GlowLamp;
        named=true;
        return glow_of_texture(n);
    }
    uint32_t flags=0;
    if(!copy_out(r.at+kKind,&flags,4)) return GlowLamp;
    const size_t size=size_t((flags>>7)&0x7FFFF)*16;
    if(size<=16+16 || size>(1u<<22)) return GlowLamp;
    std::vector<char> data(size-16);
    if(!copy_out(r.at+0x30,data.data(),data.size())) return GlowLamp;
    LampGlow best=GlowLamp;
    const auto rank=[](LampGlow g) { return g==GlowPlant ? 3 : g==GlowCrystal ? 2 : g==GlowWindow ? 1 : 0; };
    for(size_t at=0;at+16<=data.size();at+=4) {
        TextureName n;memcpy(n.data(),data.data()+at,16);
        if(!std::binary_search(textures.begin(),textures.end(),n)) continue;
        named=true;
        const auto g=glow_of_texture(n.data());
        if(rank(g)>rank(best)) best=g;
    }
    return best;
}
void name(uint32_t tag,char out[5]) { for(unsigned i=0;i<4;++i) { const char c=char((tag>>(8*i))&255);out[i]=!c ? ' ' : c>=32 && c<=126 ? c : '?'; } out[4]=0; }
constexpr uint32_t fourcc(const char (&s)[5]) { return uint32_t(uint8_t(s[0]))|uint32_t(uint8_t(s[1]))<<8|uint32_t(uint8_t(s[2]))<<16|uint32_t(uint8_t(s[3]))<<24; }
}
// The words the game's texture names use (every zone file's glowing pictures): a group of plants or
// mushrooms ("negi", "hana", "kinoco", "leaf"), or an item starting with one; a crystal anywhere ("cry", "cly":
// "effect  cry2", "crystal cryst", "zilcrystzil_cry", "clystal spclr"); a window ("window", or an item "win...": "ligt
// wint", "ligt win1", "rampset windowtx").
LampGlow glow_of_texture(const char name[16]) {
    char n[17];
    for(unsigned i=0;i<16;++i) { const char c=name[i];n[i]=c>='A' && c<='Z' ? char(c-'A'+'a') : c>=32 && c<=126 ? c : ' '; }
    n[16]=0;
    char group[9],item[9];
    const auto word=[](const char *from,char *out) {   // eight characters, the spaces at either end left out
        unsigned b=0,e=8;
        while(b<e && from[b]==' ') ++b;
        while(e>b && from[e-1]==' ') --e;
        memcpy(out,from+b,e-b);out[e-b]=0;
    };
    word(n,group);word(n+8,item);
    for(const char *w:{"negi","hana","kinoco","kinoko","leaf","kusa","koke"})
        if(!strcmp(group,w) || !strncmp(item,w,strlen(w))) return GlowPlant;
    if(strstr(n,"cry") || strstr(n,"cly")) return GlowCrystal;
    if(strstr(n,"window") || !strncmp(item,"win",3)) return GlowWindow;
    return GlowLamp;
}
const char *discover_lamps(ClientText text,LampLayout &out) {
    LampLayout l{};
    const auto ctor=text.find("56 8B F1 E8 ?? ?? ?? ?? 8B 44 24 08 8B 54 24 0C 89 86 ?? ?? ?? ?? 25 FF 00 00 00 32 C9 83 F8 63 C7 06 ?? ?? ?? ?? 66 C7 86");
    const auto publish=text.find("83 EC 14 56 8B F1 8B 46 ?? 8B 4E ?? 8B 56 ?? 89 44 24 08 8A 86 ?? ?? ?? ?? 89 4C 24 0C 84 C0 89 54 24 10 75");
    const auto update=text.find("83 EC 0C 53 56 8B F1 57 8D 46 ?? 8B 7E ?? 8B 58 04 8B 48 08 89 4C 24 14 8B CE E8 ?? ?? ?? ?? 84 C0 74");
    l.retire=text.find("51 56 8B F1 33 C9 8B 86 ?? ?? ?? ?? 51 88 4C 24 0A 88 4C 24 09 88 4C 24 08 88 4C 24 0B");
    l.interpreter=text.find("81 EC F8 01 00 00 A1 ?? ?? ?? ?? 53 8B 9C 24 00 02 00 00 55 8B 90 ?? ?? ?? ?? 56 0F BF B3 ?? ?? ?? ?? 57");
    l.world_point=text.find("83 EC 0C 56 8B F1 8D 46 ?? 8B 4E ?? 89 4C 24 04 8B CE 8B 50 04 89 54 24 08 8B 40 08 89 44 24 0C E8 ?? ?? ?? ?? 85 C0 74");
    l.parent_matrix=text.find("8B 81 ?? ?? ?? ?? 85 C0 75 ?? 8B 91 ?? ?? ?? ?? 85 D2 74 ?? 8B C2 EB ?? 8B 81 ?? ?? ?? ?? 85 C0 74 ?? 8B 00 EB ?? 33 C0 56");
    const auto acquire=text.find("56 8B 74 24 08 B8 ?? ?? ?? ?? 33 D2 8B 08 85 C9 74 ?? 3B CE 74 ?? 42 83 C0 70 81 FA 00 01 00 00 7C");
    const auto writer=text.find("8B 44 24 04 33 D2 3B C2 0F 8C ?? ?? ?? ?? 3D 00 01 00 00 0F 8D ?? ?? ?? ?? 8D 0C C5 00 00 00 00 56 2B C8 8B 44 24 0C C1 E1 04 8B 30 81 C1");
    if(!ctor||!publish||!update||!l.retire||!l.interpreter||!l.world_point||!l.parent_matrix||!acquire||!writer) return "lamp function cohort missing/ambiguous";
    l.point_vtable=rd<uint32_t>(ctor+34);l.key=rd<uint32_t>(ctor+18);
    if(l.point_vtable<text.rdata_start || l.point_vtable+0x4c>text.rdata_start+text.rdata_size ||
       rd<uintptr_t>(l.point_vtable+0x20)!=update || rd<uintptr_t>(l.point_vtable+0x48)!=publish)
        return "lamp vtable/update/publication relationship unresolved";
    l.pool=text.data_operand(acquire+6,256*0x70);
    if(!l.pool || rd<uint32_t>(writer+0x2e)!=l.pool+8 || rd<uint32_t>(l.retire+8)!=l.key || rd<uint32_t>(publish+0x33)!=l.key)
        return "lamp pool/identity relationships unresolved";
    l.position=rd<uint8_t>(publish+8);
    if(rd<uint8_t>(publish+11)!=l.position+4 || rd<uint8_t>(publish+14)!=l.position+8 ||
       rd<uint8_t>(update+10)!=l.position || rd<uint8_t>(l.world_point+8)!=l.position)
        return "lamp stored-position contract unresolved";
    if(!text.matches(publish+0x25,"D9 86 ?? ?? ?? ?? D9 86 ?? ?? ?? ?? 8B 86") ||
       !text.matches(publish+0x38,"8B 8E ?? ?? ?? ?? 8D 54 24 0C D8 C9") ||
       !text.matches(publish+0x6b,"D9 86 ?? ?? ?? ?? D8 1D") ||
       !text.matches(publish+0x86,"D9 86 ?? ?? ?? ?? D9 86 ?? ?? ?? ?? D8 8E ?? ?? ?? ?? D9 C9 DE C9"))
        return "lamp power/range/color publication contract unresolved";
    l.range=rd<uint32_t>(publish+0x27);l.range_ratio=rd<uint32_t>(publish+0x2d);
    l.color=rd<uint32_t>(publish+0x3a);l.power=rd<uint32_t>(publish+0x6d);
    l.power_ratio=rd<uint32_t>(publish+0x8e);l.gain=rd<uint32_t>(publish+0x94);
    if(l.key!=l.range-8 || l.power!=l.range+4 || l.power_ratio!=l.power+4 || l.range_ratio!=l.power_ratio+4)
        return "lamp scalar field relationship unresolved";
    auto body=text;body.start=l.interpreter;body.size=0x80;
    const auto stream=body.find("8B A9 ?? ?? ?? ?? 89 4C 24 48");
    if(!stream) return "lamp update stream unresolved";
    l.stream=rd<uint32_t>(stream+2);
    l.override_matrix=rd<uint32_t>(l.parent_matrix+2);l.secondary=rd<uint32_t>(l.parent_matrix+12);l.primary=rd<uint32_t>(l.parent_matrix+26);
    if(l.secondary!=l.primary+4 || l.override_matrix!=l.secondary+8 || text.branch(l.world_point+32)!=l.parent_matrix)
        return "lamp attachment helper relationship unresolved";
    const auto factor=text.data_operand(writer+0x8a);
    if(!factor) return "lamp RGB conversion constant unresolved";
    l.rgb_scale=rd<float>(factor);
    if(!(l.rgb_scale>0 && l.rgb_scale<.01f)) return "lamp RGB conversion outside qualified range";
    out=l;return nullptr;
}
bool safehold_flicker_program(const uint32_t *words) {
    return words && words[0]==0x10e && words[1]==0x42e &&
        ((words[2]==0x41200000 && words[3]==0x42200000) ||
         (words[2]==0x42200000 && words[3]==0x428c0000)) &&
        words[4]==0 && words[5]==0x15b && !(words[6]&255);
}
LampRegistry *LampRegistry::active_=nullptr;
uintptr_t LampRegistry::interpreter_original_=0,LampRegistry::retire_original_=0,LampRegistry::body_original_=0,LampRegistry::generator_original_=0;
// The actor-light copier (an actor vtable method shared by the actor classes): thiscall(actor, const D3DLIGHT8 *[4]),
// copies each light (null: slot off) into actor slot 1..4 through a type-checked helper; a point keeps its colour,
// position, range and attenuation verbatim. The four pointers come from the floor probe's light-reference converter:
// pool entry (0x70 bytes, key first) + 8 for each 1-based reference. Verified on the loaded client by these
// patterns and relationships; on any miss the game's path is kept and bodies carry no lamp identity.
static const char *discover_body_lights(ClientText text,uintptr_t pool,uintptr_t &copier,uint32_t &slots) {
    copier=text.find("53 55 8B D9 56 57 8B 7C 24 14 8D B3 ?? ?? ?? ?? BD 04 00 00 00 8B 44 24 14 85 C0 75 04 33 C0 EB 02 8B 07 50 56 8B CB E8");
    const auto setter=text.find("8B 44 24 04 8D 91 ?? ?? ?? ?? 50 52 E8 ?? ?? ?? ?? C2 04 00");
    const auto converter=text.find("8B 44 24 04 33 D2 56 8A 48 20 89 50 30 3A CA 89 50 2C 89 50 28 89 50 24 74 ?? 81 E1 FF 00 00 00 8D 34 CD 00 00 00 00 2B F1 C1 E6 04 8D 8E ?? ?? ?? ?? 8B B6 ?? ?? ?? ?? 81 E6 00 FF FF FF 81 FE 00 6C 67 62");
    if(!copier || !setter || !converter) return "copier/slot-0 setter/reference converter missing or ambiguous";
    const auto helper=text.branch(copier+0x27);
    if(!helper || text.branch(setter+12)!=helper ||
       !text.matches(helper,"8B 44 24 08 85 C0 75 0D 8B 44 24 04 C7 00 00 00 00 00 C2 08 00 8B 08 49 74 45") ||
       !text.matches(helper+0x5f,"8B 4C 24 04 C7 01 01 00 00 00 8B 50 04 89 51 04 8B 50 08 89 51 08 8B 50 0C 89 51 0C 8B 50 10 89 51 10 8B 50 34 89 51 34 8B 50 38 89 51 38 8B 50 3C 89 51 3C 8B 50 4C 89 51 4C 8B 40 5C 89 41 5C C2 08 00"))
        return "light copy helper contract unresolved";
    ActorCelestialLayout layout{};
    slots=rd<uint32_t>(copier+12);
    if(!discover_actor_celestial_layout(text,layout) || layout.stride!=0x68 || rd<uint32_t>(setter+6)!=layout.source ||
       slots!=layout.source+layout.stride)
        return "copied slots are not the selector's light slots 1..4";
    const auto base=rd<uint32_t>(converter+0x2e);
    if(rd<uint32_t>(converter+0x34)!=base || base+0x70!=pool) return "reference converter is not the lamp pool";
    return nullptr;
}
bool LampRegistry::observe_bodies() {
    if(!installed_) return false;
    if(body_hook_.target) return true;
    const auto text=ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
    uintptr_t copier=0;
    if(const auto reason=discover_body_lights(text,layout_.pool,copier,body_slots_)) { log("native: no lamp identity on bodies (%s); game path kept",reason);return false; }
    if(!install(body_hook_,copier,reinterpret_cast<void *>(&copy_body_lights))) { log("native: no lamp identity on bodies (hook refused)");return false; }
    body_original_=body_hook_.trampoline;
    log("native: body lamp identity observer on the actor-light copier +0x%x (slots +0x%x); observer only",unsigned(copier-text.start),body_slots_);
    return true;
}
void __fastcall LampRegistry::copy_body_lights(uintptr_t actor,void *,const uintptr_t *lights) {
    if(auto self=active_) if(self->body_hook_.target) {
        auto &keys=self->body_keys_[actor];
        for(unsigned k=0;k<4;++k) {
            const auto p=lights?lights[k]:0;keys[k]=0;
            // Only a pointer into the lamp pool at an entry's light (+8) is a lamp; its key is that entry's key.
            if(p>=self->layout_.pool+8 && p<self->layout_.pool+8+256*0x70 && !((p-self->layout_.pool-8)%0x70)) keys[k]=rd<uint32_t>(p-8);
        }
    }
    using Original=void(__thiscall *)(uintptr_t,const uintptr_t *);
    reinterpret_cast<Original>(body_original_)(actor,lights);
}
bool LampRegistry::install(Hook &h,uintptr_t target,void *callback) {
    // Each verified six-byte prefix holds whole instructions and no relative operands.
    auto memory=static_cast<uint8_t *>(VirtualAlloc(nullptr,32,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE));
    if(!memory) return false;
    memcpy(memory,reinterpret_cast<void *>(target),6);jump(memory+6,uintptr_t(memory)+6,target+6);
    FlushInstructionCache(GetCurrentProcess(),memory,11);
    h.target=target;h.trampoline=uintptr_t(memory);h.callback=callback;memcpy(h.saved,memory,6);
    uint8_t patch[6];jump(patch,target,uintptr_t(callback));patch[5]=0x90;
    return game::write_code(target,patch,6);
}
void LampRegistry::remove(Hook &h) {
    if(h.target && game::is_jump_to(h.target,h.callback)) game::write_code(h.target,h.saved,6);
    // Retain the tiny trampoline for any outer observer chain, as existing detours do.
    h.target=0;
}
bool LampRegistry::init(Renderer &r) {
    if(active_) return false;
    const auto text=ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
    if(const auto reason=discover_lamps(text,layout_)) { log("native: M2 lamps unavailable (%s)",reason);return false; }
    renderer_=&r;active_=this;eye_fade_=cfg_int("native.vr_lamp_fade",1)!=0;
    if(!install(interpreter_hook_,layout_.interpreter,reinterpret_cast<void *>(&interpret))) { active_=nullptr;return false; }
    interpreter_original_=interpreter_hook_.trampoline;
    if(!install(retire_hook_,layout_.retire,reinterpret_cast<void *>(&retire))) { remove(interpreter_hook_);active_=nullptr;return false; }
    retire_original_=retire_hook_.trampoline;installed_=true;
    // A generator's own op stream, which makes its elements and stops making them while its box is out of the game's
    // view. Without it a lit lantern's flame copied into its dark copies stops being made while the lit lantern is off
    // the screen.
    if(const auto run=discover_generator_run(text); run && install(generator_hook_,run,reinterpret_cast<void *>(&run_generator))) {
        generator_original_=generator_hook_.trampoline;
        log("native: lamps: generators' own op stream hooked at +0x%x",unsigned(run-uintptr_t(GetModuleHandleW(L"FFXiMain.dll"))));
    } else log("native: lamps: generators' own op stream %s; a lantern's copied flame shows only while the lit lantern is in view",run ? "not hooked" : "not found");
    log("native: M2 authored lamp observer enabled; original scheduler/publication retained");return true;
}
void LampRegistry::shutdown() {
    if(!installed_) return;
    remove(interpreter_hook_);remove(retire_hook_);remove(body_hook_);remove(generator_hook_);body_keys_.clear();active_=nullptr;installed_=false;
    log("native: M2 lamps stopped; generations=%llu retirements=%llu snapshots=%llu",next_generation_,retirements_,snapshots_);
    sources_.clear();bound_.clear();resolved_={};
}
LampSource &LampRegistry::touch(uintptr_t object,uintptr_t generator) {
    auto [i,fresh]=sources_.try_emplace(object);auto &s=i->second;
    if(fresh) {
        s.object=object;s.generator=generator;s.generation=++next_generation_;s.key=rd<uint32_t>(object+layout_.key);
        // The flames' layout, confirmed (or not) by this light: its generator must say it makes a point light where the
        // layout has that byte, and hang in a tree of named resources. The top of that tree is a scenery data file.
        {
            HitchScope hitch(g_hitch.lamps);
            Reader &readable=frame_reader(renderer_ ? renderer_->frame : 0);Setup setup{};uint32_t tags[8]{};uintptr_t root=0;
            const bool read=read_setup(readable,generator,layout_.stream,setup);
            const unsigned levels=read ? chain(readable,generator,tags,root) : 0;
            bool named=read && setup.makes==0x47 && levels>=2;
            for(unsigned i=0;i<levels;++i) named=named && printable(tags[i]);
            if(!named) {
                if(++setup_odd_<=6)
                    log("native: lamps you see: a light whose generator does not read as the layout expects (setup %s, makes 0x%02x, %u "
                        "levels, names %08x %08x %08x, key %u): left as the game has it",read ? "read" : "not read",unsigned(setup.makes),
                        levels,tags[0],tags[1],tags[2],s.key);
            } else {
                s.tag=tags[0];s.root=root;++setup_checked_;
                const auto link=rd<uintptr_t>(root+kNext);
                File *file=file_of(root);
                if(file && (file->tag!=tags[levels-1] || file->link!=link)) {   // another file where that one was
                    drop(size_t(file-files_.data()));file=nullptr;
                }
                if(!file) {
                    File f;f.root=root;f.tag=tags[levels-1];f.link=link;f.added=snapshots_;
                    files_.push_back(std::move(f));file=&files_.back();
                    met_.clear();last_met_=0;last_flame_=-1;   // (a generator of it met before now reads anew)
                }
                file->stale_since=0;++file->lights;
                if(file->walked && !file->refused && !file->generators.count(generator)) {
                    // A light the file's list of resources does not hold: the list is not what we take it for.
                    char a[5],b[5];name(file->tag,a);name(tags[0],b);
                    log("native: lamps you see: the light %s is not in the list of resources read from the data file %s; that file's "
                        "pictures count only as the game runs them",b,a);
                    file->refused=true;
                    const auto before=flames_.size();
                    flames_.erase(std::remove_if(flames_.begin(),flames_.end(),[&](const LampFlame &f) { return f.root==root && !f.ran; }),flames_.end());
                    if(flames_.size()!=before) { ++flames_version_;met_.clear();last_met_=0;last_flame_=-1; }
                }
            }
        }
        auto code=rd<uintptr_t>(generator+layout_.stream);s.schedule_supported=true;
        // One camera-distance fade, with no authored intensity command. Its
        // unfaded gain is one regardless of the authored distance thresholds
        // (Zeruhn 26/40, Safehold 10/40); those values are not consumed here.
        if(code && rd<uint32_t>(code)==0x42e && rd<uint32_t>(code+12)==0 && !(rd<uint32_t>(code+16)&255)) {
            s.camera_fade_only=true;s.fade_near=rd<float>(code+4);s.fade_far=rd<float>(code+8);return s;
        }
        // Safehold flicker: the game updates base power with 0x5b after the
        // independent camera-distance fade. Read that power, not the fade.
        if(safehold_flicker_program(reinterpret_cast<const uint32_t *>(code))) {
            s.camera_fade_only=true;s.fade_near=rd<float>(code+8);s.fade_far=rd<float>(code+12);return s;
        }
        for(unsigned n=0;code && n<1024;++n) {
            const auto word=rd<uint32_t>(code),op=word&255,length=((word>>8)&31)*4;
            if(!op) break;
            if((op!=0x0e && op!=0x49) || length<4) { s.schedule_supported=false;break; }
            code+=length;if(n==1023) s.schedule_supported=false;
        }
    }
    return s;
}
uint32_t __fastcall LampRegistry::interpret(uintptr_t generator,void *,uintptr_t element) {
    auto self=active_;
    uint64_t generation=0;
    int32_t flame=-1;
    if(self && rd<uintptr_t>(element)==self->layout_.point_vtable) generation=self->touch(element,generator).generation;
    else if(self) { self->meet(generator); flame=self->last_flame_; }
    using Original=uint32_t(__thiscall *)(uintptr_t,uintptr_t);
    const int32_t outer=running_flame_;
    running_flame_=flame;
    const auto result=reinterpret_cast<Original>(interpreter_original_)(generator,element);
    running_flame_=outer;
    if(self && generation) {
        auto i=self->sources_.find(element);
        if(i!=self->sources_.end() && i->second.generation==generation) self->capture(i->second);
    }
    return result;
}
uint32_t __fastcall LampRegistry::run_generator(uintptr_t generator,void *,uint32_t arg) {
    const int32_t outer=running_flame_;
    running_flame_=active_ ? active_->listed_flame(generator) : -1;   // (listed before its first element runs: the lit lantern may never have been in view)
    using Original=uint32_t(__thiscall *)(uintptr_t,uint32_t);
    const auto result=reinterpret_cast<Original>(generator_original_)(generator,arg);
    running_flame_=outer;
    return result;
}
LampRegistry::File *LampRegistry::file_of(uintptr_t root) {
    for(auto &f:files_) if(f.root==root) return &f;
    return nullptr;
}
// A data file that is gone (a town's part swapped out). Its flames stay listed for the stay in the zone: its lamps
// still stand where they stood, and are lit on as lamps without a light of the game's (look_helper.inl).
void LampRegistry::drop(size_t file) {
    files_.erase(files_.begin()+ptrdiff_t(file));
    met_.clear();last_met_=0;last_flame_=-1;
}
void LampRegistry::new_scene() {
    if(!flames_.empty()) ++flames_version_;
    flames_.clear();files_.clear();met_.clear();last_met_=0;last_flame_=-1;setup_checked_=setup_odd_=0;
    zone_key_=0;zone_root_=0;recalled_=0;
}
// lamp-places.txt: a line for each flame of a zone's part, "zone-key shown sheet switched x y z" (the key and what it
// shows in hexadecimal), and after them, where the game gives that lamp a light of its own, "reach power r g b always"
// (always 1: a light with no schedule, lit by day as at night; lines from older versions have none: 0). A later line
// for the same flame replaces an earlier one. Read once, at the first zone whose own file is read whole.
void LampRegistry::read_learned() {
    if(learned_read_) return;
    learned_read_=true;
    FILE *f=_wfopen((dll_dir()+L"\\lamp-places.txt").c_str(),L"r");
    if(!f) return;
    char line[256];size_t flames=0,lines=0;
    while(fgets(line,sizeof line,f)) {
        ++lines;
        unsigned long long key;unsigned shown,sheet,switched,always=0;Learned l;
        const int n=sscanf(line,"%llx %x %u %u %f %f %f %f %f %f %f %f %u",&key,&shown,&sheet,&switched,&l.at.x,&l.at.y,&l.at.z,&l.range,&l.power,
            &l.colour[0],&l.colour[1],&l.colour[2],&always);
        if(n<7) continue;
        if(n<12) l.range=l.power=l.colour[0]=l.colour[1]=l.colour[2]=0;
        l.shown=shown;l.sheet=sheet!=0;l.switched=switched!=0;l.always=n>=13 && always!=0;
        if(remember(key,l)) ++flames;
    }
    fclose(f);
    log("native: lamps you see: %zu flames of %zu zones' parts known from earlier sessions (lamp-places.txt)",flames,learned_.size());
    // The file only grows (a changed flame is appended): written anew, one line a flame, once it holds twice as many.
    if(lines<=2*flames+256) return;
    const auto path=dll_dir()+L"\\lamp-places.txt", fresh=path+L".new";
    FILE *out=_wfopen(fresh.c_str(),L"w");
    if(!out) return;
    for(const auto &[key,known]:learned_) for(const Learned &l:known)
        fprintf(out,"%016llx %08x %u %u %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %u\n",static_cast<unsigned long long>(key),l.shown,unsigned(l.sheet),
            unsigned(l.switched),l.at.x,l.at.y,l.at.z,l.range,l.power,l.colour[0],l.colour[1],l.colour[2],unsigned(l.always));
    const bool written=fclose(out)==0;
    if(written && MoveFileExW(fresh.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING)) log("native: lamp-places.txt written anew: %zu lines to %zu",lines,flames);
    else DeleteFileW(fresh.c_str());
}
// One flame of a zone's parts into what is known (a later one for the same flame replaces the earlier); true: new.
bool LampRegistry::remember(uint64_t key,const Learned &l) {
    auto &known=learned_[key];
    for(Learned &k:known) if(k.shown==l.shown && k.sheet==l.sheet && k.at.x==l.at.x && k.at.y==l.at.y && k.at.z==l.at.z) { k=l;return false; }
    known.push_back(l);return true;
}
// A flame's line goes to the file (appended; a later line replaces an earlier one when the file is read), and into
// what is known now: the file is read once a session, and the zone may be entered again in this one.
void LampRegistry::keep(const LampFlame &l) {
    Learned now;now.shown=l.shown;now.sheet=l.sheet;now.switched=l.switched;now.always=l.own_always;now.at=l.at;now.range=l.own_range;now.power=l.own_power;
    memcpy(now.colour,l.own_colour,sizeof now.colour);
    remember(zone_key_,now);
    FILE *f=_wfopen((dll_dir()+L"\\lamp-places.txt").c_str(),L"a");
    if(!f) return;
    fprintf(f,"%016llx %08x %u %u %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %u\n",static_cast<unsigned long long>(zone_key_),l.shown,unsigned(l.sheet),
        unsigned(l.switched),l.at.x,l.at.y,l.at.z,l.own_range,l.own_power,l.own_colour[0],l.own_colour[1],l.own_colour[2],unsigned(l.own_always));
    fclose(f);
}
// The flames of this zone's parts that the file does not hold yet go into it (and count as learned from now on).
void LampRegistry::learn_parts() {
    if(!zone_key_) return;
    unsigned added=0;
    for(LampFlame &l:flames_) {
        if(l.learned || !l.root || l.root==zone_root_) continue;
        l.learned=true;keep(l);++added;
    }
    if(added) log("native: lamps you see: %u flames of this zone's parts are new and kept for the next visit (lamp-places.txt)",added);
}
// A part's light belongs to this flame's lamp: its reach, its power at full strength, its colour and whether it has no
// schedule are remembered with the flame, as at the strongest it has been seen (a lamp that flickers changes them every
// frame; only one a twentieth stronger than the one remembered, or a change of schedule, replaces it and goes to the
// file).
void LampRegistry::flame_light(size_t index,float range,float power,const float colour[3],bool always) {
    if(index>=flames_.size() || !(range>0) || !(power>0)) return;
    LampFlame &f=flames_[index];
    const auto most=[](const float c[3]) { return (std::max)(c[0],(std::max)(c[1],c[2])); };
    if(!(power*most(colour)>1.05f*f.own_power*most(f.own_colour)) && always==f.own_always) return;
    f.own_range=range;f.own_power=power;memcpy(f.own_colour,colour,sizeof f.own_colour);f.own_always=always;
    if(zone_key_) { f.learned=true;keep(f); }
}
// One flame for a place and a kind; returns its number in the list.
int32_t LampRegistry::list(uintptr_t root,uint32_t tag,uint32_t folder,uint32_t shown,bool sheet,bool switched,const DirectX::XMFLOAT3 &at,uint8_t glow) {
    for(size_t i=0;i<flames_.size();++i) {
        LampFlame &f=flames_[i];
        if(f.shown==shown && f.sheet==sheet && f.at.x==at.x && f.at.y==at.y && f.at.z==at.z) {
            if(glow!=GlowLamp && f.glow!=glow) { f.glow=glow;++flames_version_; }   // (first met as the game ran it, then read whole)
            // (recalled from an earlier session without its names, then met in its part's file: its names now)
            if(f.folder==fourcc("lrnd") && folder!=f.folder) { f.tag=tag;f.folder=folder;f.lamp=flame_is_lamp(shown,sheet,folder);++flames_version_; }
            return int32_t(i);
        }
    }
    LampFlame f;
    f.id=++next_flame_;f.root=root;f.tag=tag;f.folder=folder;f.shown=shown;f.sheet=sheet;f.switched=switched;f.at=at;f.glow=glow;
    f.lamp=flame_is_lamp(shown,sheet,folder);
    flames_.push_back(f);++flames_version_;
    return int32_t(flames_.size()-1);
}
// Lists a placed picture of a scenery data file, once for a place and a kind (a lamp the server switches shows its
// flame through short-lived copies of its generator, each named `clon`, under the lamp's own; a town's part that
// comes back is another file with the same pictures), and returns its number in the list; -1 where it is the file's
// weather or footsteps (the directory right under the file).
bool LampRegistry::picture_tags(const uint32_t tags[8],unsigned levels) {
    const uint32_t under=levels>=3 ? tags[levels-2] : 0;
    return levels>=3 && under!=fourcc("weat") && under!=fourcc("fses") && under!=fourcc("fser");
}
int32_t LampRegistry::flame(uintptr_t root,const uint32_t tags[8],unsigned levels,uint32_t shown,bool sheet,const DirectX::XMFLOAT3 &at,uint8_t glow) {
    if(!picture_tags(tags,levels)) return -1;
    const uint32_t under=tags[levels-2];
    const bool copy=tags[0]==fourcc("clon") && levels>=4;   // (named by the generator it copies)
    return list(root,tags[copy ? 1 : 0],tags[copy ? 2 : 1],shown,sheet,under==fourcc("door"),at,glow);
}
// A scenery data file read whole (once, when the game has run its lights): every placed picture of it is listed at
// once, wherever the character stands and whatever the game is running. Before its pictures count, every light of the
// file the game has run must be among the generators read: that the list of resources is what we take it for is
// shown on this client by that.
void LampRegistry::walk(File &file) {
    file.walked=true;
    std::vector<uintptr_t> generators(32768);std::vector<Placed> pictures(16384);std::vector<Painted> painted(32768);
    unsigned generator_count=0,resources=0,painted_count=0;bool sound=false;
    const unsigned count=read_file(file.root,layout_.stream,generators.data(),unsigned(generators.size()),generator_count,
                                   pictures.data(),unsigned(pictures.size()),resources,sound,painted.data(),unsigned(painted.size()),painted_count);
    file.generators.insert(generators.begin(),generators.begin()+generator_count);
    unsigned lights=0,missed=0;
    for(const auto &[object,s]:sources_) if(s.root==file.root) { ++lights;missed+=!file.generators.count(s.generator); }
    char a[5];name(file.tag,a);
    if(!sound || !lights || missed) {
        file.refused=true;file.generators.clear();
        log("native: lamps you see: the data file %s is not read whole (%s; %u resources and %u generators read, %u of its %u lights "
            "the game has run not among them); its pictures count only as the game runs them",a,sound ? "its lights do not bear the list out" :
            "the list of resources did not read soundly",resources,generator_count,missed,lights);
        return;
    }
    // What each kind of placed picture is painted as: the resource of the name it shows, of its kind (a sheet a texture, a
    // flat picture a model, else the other), in its own folder where there is one.
    std::vector<TextureName> textures;
    for(unsigned i=0;i<painted_count;++i) if(painted[i].kind==kTexture) { TextureName n;if(copy_out(painted[i].at+0x31,n.data(),16)) textures.push_back(n); }
    std::sort(textures.begin(),textures.end());
    textures.erase(std::unique(textures.begin(),textures.end()),textures.end());
    std::unordered_map<uint64_t,uint8_t> glows;   // by what it shows, sheet or flat, and its folder
    unsigned by_glow[4]{},kinds_named=0,kinds_unnamed=0;
    std::vector<uint8_t> glow_of(count,GlowLamp);
    for(unsigned i=0;i<count;++i) {
        const Placed &o=pictures[i];
        const uint64_t key=(uint64_t(o.shown)|(uint64_t(o.sheet)<<32))^(uint64_t(o.folder)*0x9e3779b97f4a7c15ull);
        auto [g,fresh]=glows.try_emplace(key,uint8_t(GlowLamp));
        if(fresh) {
            const Painted *pick=nullptr;int best=-1;
            for(unsigned j=0;j<painted_count;++j) {
                const Painted &r=painted[j];
                if(r.tag!=o.shown) continue;
                const int score=((r.kind==kTexture)==o.sheet ? 2 : 0)+(r.folder==o.folder ? 1 : 0);
                if(score>best) { best=score;pick=&r; }
            }
            bool named=false;
            if(pick) g->second=uint8_t(painted_as(*pick,textures,named));
            named ? ++kinds_named : ++kinds_unnamed;
        }
        glow_of[i]=g->second;
    }
    unsigned listed=0;const auto before=flames_.size();
    for(unsigned i=0;i<count;++i) if(flame(file.root,pictures[i].tags,pictures[i].levels,pictures[i].shown,pictures[i].sheet,pictures[i].at,glow_of[i])>=0) { ++listed;++by_glow[glow_of[i]]; }
    log("native: lamps you see: what the file %s's placed pictures are painted as: %u plants or mushrooms, %u crystals, %u windows, %u lamps or "
        "other; %u kinds named by a texture or their model's data, %u not (%u textures, %u models and textures read)",a,by_glow[GlowPlant],
        by_glow[GlowCrystal],by_glow[GlowWindow],by_glow[GlowLamp],kinds_named,kinds_unnamed,unsigned(textures.size()),painted_count);
    log("native: lamps you see: the data file %s read whole: %u resources, %u generators of its own, %u placed pictures of scenery "
        "(%zu new to the list); its %u lights the game has run are all among them",a,resources,generator_count,listed,flames_.size()-before,lights);
    // The zone's own file: one of its lights is referred to by the game's first scenery pool. With it read, what earlier
    // sessions learned of this zone's parts is recalled: those flames are listed now, wherever the character stands.
    for(const auto &[object,s]:sources_) if(s.root==file.root) if(const auto b=bound_.find(s.key);b!=bound_.end() && (b->second.pools&1)) file.zone=true;
    if(file.zone && !zone_key_) {
        uint64_t key=1469598103934665603ull;
        for(const uint32_t v:{file.tag,resources,generator_count,count}) for(unsigned i=0;i<4;++i) key=(key^((v>>(8*i))&255))*1099511628211ull;
        zone_key_=key ? key : 1;zone_root_=file.root;
        read_learned();
        if(const auto known=learned_.find(zone_key_);known!=learned_.end()) {
            const auto was=flames_.size();
            for(const Learned &l:known->second) {
                LampFlame &f=flames_[size_t(list(0,fourcc("part"),fourcc("lrnd"),l.shown,l.sheet,l.switched,l.at))];
                f.learned=true;
                if(!(f.own_power>0)) { f.own_range=l.range;f.own_power=l.power;memcpy(f.own_colour,l.colour,sizeof f.own_colour);f.own_always=l.always; }
            }
            recalled_=unsigned(known->second.size());
            log("native: lamps you see: %u flames of this zone's parts recalled from earlier sessions (%zu new to the list): lit before "
                "their part is loaded",recalled_,flames_.size()-was);
        }
    }
    learn_parts();
}
// A generator the game is running for an element that is no point light: where it is a placed picture or picture sheet
// of a scenery data file, it is listed (if it is not yet) and marked as run. Everything else is remembered as not one,
// by the generator's address with its name and setup block (an address the game uses again reads anew).
void LampRegistry::meet(uintptr_t generator) {
    const auto frame=renderer_ ? renderer_->frame : 0;
    if(generator==last_met_) { if(last_flame_>=0) flames_[size_t(last_flame_)].seen_frame=frame; return; }
    if(files_.empty()) return;   // (no light has shown the layout to hold here yet, or which files are scenery's)
    const int32_t listed=listed_flame(generator);
    last_met_=generator;last_flame_=listed;
    if(listed>=0) {
        LampFlame &f=flames_[size_t(listed)];
        f.seen_frame=frame;
        if(!f.ran) { f.ran=true;++flames_version_; }
    }
}
int32_t LampRegistry::listed_flame(uintptr_t generator) {
    if(files_.empty()) return -1;
    auto &m=met(generator);
    if(!m.listed) {
        m.listed=true;
        HitchScope hitch(g_hitch.lamps);
        Reader &readable=frame_reader(renderer_ ? renderer_->frame : 0);Setup setup{};uint32_t tags[8]{};uintptr_t root=0;
        if(read_setup(readable,generator,layout_.stream,setup) && placed(setup)) {
            const unsigned levels=chain(readable,generator,tags,root);
            if(levels && file_of(root)) m.flame=flame(root,tags,levels,setup.shown,setup.makes==0x0e,setup.at);
        }
    }
    return m.flame;
}
LampRegistry::Met &LampRegistry::met(uintptr_t generator) {
    const auto tag=rd<uint32_t>(generator+kName);const auto setup_at=rd<uintptr_t>(generator+layout_.stream-4);
    if(met_.size()>=4096) { met_.clear();last_met_=0;last_flame_=-1; }   // (the copies come and go at ever new addresses)
    auto &m=met_[generator];
    if(m.tag!=tag || m.setup!=setup_at) m={tag,setup_at};
    return m;
}
int32_t LampRegistry::flame_of(uintptr_t generator) {
    const auto *self=active_;
    if(!self || !generator) return -1;
    if(generator==self->last_met_) return self->last_flame_;
    const auto found=self->met_.find(generator);
    return found!=self->met_.end() && found->second.listed ? found->second.flame : -1;
}
bool LampRegistry::zone_lamp(uintptr_t generator) {
    auto *self=active_;
    if(!self || self->files_.empty()) return false;
    auto &m=self->met(generator);
    if(m.flame>=0) return true;
    if(m.lamp<0) {
        m.lamp=0;
        HitchScope hitch(g_hitch.lamps);
        Reader &readable=frame_reader(self->renderer_ ? self->renderer_->frame : 0);Setup setup{};uint32_t tags[8]{};uintptr_t root=0;
        if(read_setup(readable,generator,self->layout_.stream,setup) && placed(setup)) {
            const unsigned levels=chain(readable,generator,tags,root);
            m.lamp=levels && self->file_of(root) && picture_tags(tags,levels);
        }
    }
    return m.lamp>0;
}
void __fastcall LampRegistry::retire(uintptr_t object,void *) {
    if(active_) { active_->sources_.erase(object);++active_->retirements_; }
    g_frame_reader_frame=~0ull;   // (memory the game frees is not taken as readable afterwards)
    using Original=void(__thiscall *)(uintptr_t);
    reinterpret_cast<Original>(retire_original_)(object);
}
void LampRegistry::capture(LampSource &s) {
    const auto &l=layout_;const auto p=s.object;
    s.schedule_gain=s.camera_fade_only?1.f:rd<float>(p+l.gain);s.color=rd<uint32_t>(p+l.color);
    s.base_range=rd<float>(p+l.range);s.base_power=rd<float>(p+l.power);
    s.power_ratio=rd<float>(p+l.power_ratio);s.range_ratio=rd<float>(p+l.range_ratio);
    s.stored=rd<DirectX::XMFLOAT3>(p+l.position);s.updated_frame=renderer_->frame;
    s.primary=rd<uintptr_t>(p+l.primary);s.secondary=rd<uintptr_t>(p+l.secondary);s.override_matrix=rd<uintptr_t>(p+l.override_matrix);
}
bool LampRegistry::make_light(const LampSource &s,float scale,D3DLIGHT8 &out) {
    if(!s.schedule_supported || !s.position_supported || !finite(s.world) || !std::isfinite(s.base_range) || !std::isfinite(s.range_ratio) ||
       !std::isfinite(s.base_power) || !std::isfinite(s.power_ratio) || !std::isfinite(s.schedule_gain)) return false;
    out={};out.Type=D3DLIGHT_POINT;out.Position={s.world.x,s.world.y,s.world.z};
    out.Range=s.base_range*s.range_ratio;
    const float power=(std::max)(0.f,(std::max)(0.f,s.base_power)*s.power_ratio*s.schedule_gain);
    if(!std::isfinite(out.Range) || !std::isfinite(power) || out.Range<0) return false;
    out.Theta=power;out.Attenuation2=power>0?1.f/power:1.f;
    if(power>0) out.Diffuse={float((s.color>>16)&255)*scale,float((s.color>>8)&255)*scale,float(s.color&255)*scale,0};
    return true;
}
void LampRegistry::begin(uint64_t epoch,uint64_t frame,const std::array<uintptr_t,2> &tables,const SceneryLayout &scenery,const SceneryInputLayout &inputs) {
    if(!installed_) return;
    if(epoch_!=epoch) {
        // The game's lamp objects start anew (another zone, or a town's part swapped). The flames stay: they are places
        // read from data files. A file whose lights the game does not run again within a few frames has gone.
        sources_.clear();body_keys_.clear();++restarts_;
        met_.clear();last_met_=0;last_flame_=-1;
        for(auto &f:files_) { f.stale_since=snapshots_+1;f.lights=0; }
    }
    epoch_=epoch;++snapshots_;bound_.clear();references_={};
    for(unsigned pool=0;pool<tables.size();++pool) if(tables[pool]) for(unsigned i=0;i<256;++i) {
        const auto key=rd<uint32_t>(tables[pool]+i*scenery.light_record_stride);
        if(key) { references_[pool][i]=key;auto &b=bound_[key];b.key=key;b.pools|=uint8_t(1u<<pool); }
    }
    for(auto &[address,s]:sources_) {
        auto i=bound_.find(s.key);if(i==bound_.end()) continue;
        auto &b=i->second;++b.sources;
        // Snapshot after the original transform refresh, not inside its command interpreter.
        using Parent=uintptr_t(__thiscall *)(uintptr_t);using World=void(__thiscall *)(uintptr_t,DirectX::XMFLOAT3 *);
        s.position_supported=!reinterpret_cast<Parent>(layout_.parent_matrix)(address);
        alignas(16) DirectX::XMFLOAT4 point{};
        reinterpret_cast<World>(layout_.world_point)(address,reinterpret_cast<DirectX::XMFLOAT3 *>(&point));
        s.world={point.x,point.y,point.z};
        b.source=s;b.source.pools=b.pools;
        b.ready=s.updated_frame+1>=frame && make_light(s,layout_.rgb_scale,b.light);
    }
    for(auto &[key,b]:bound_) {
        b.ready=b.ready && b.sources==1;
        if(b.ready && inputs.tint && rd<uintptr_t>(inputs.device)) {
            using Tint=bool(__thiscall *)(uintptr_t,D3DLIGHT8 *);
            reinterpret_cast<Tint>(inputs.tint)(rd<uintptr_t>(inputs.device),&b.light);
        }
    }
    for(unsigned pool=0;pool<references_.size();++pool) for(unsigned i=0;i<256;++i) {
        const auto key=references_[pool][i];const auto found=key?bound_.find(key):bound_.end();
        resolved_[pool][i]=found!=bound_.end() && found->second.ready?&found->second:nullptr;
    }
    // (After the binding: reading a file whole asks which of the game's pools refers to its lights.)
    for(size_t i=0;i<files_.size();) {
        if(files_[i].stale_since && snapshots_>=files_[i].stale_since+8) { drop(i);continue; }
        if(!files_[i].walked && !files_[i].stale_since && snapshots_>=files_[i].added+2 && flames_confirmed()) walk(files_[i]);
        ++i;
    }
}
// Op 0x2e of the lamp program (verified on the loaded client's interpreter): d is the length of the element's
// view-space position (vt+0x44), i.e. its distance from the camera. d == 0 or d < 0: gain 0; d < near: unchanged;
// near <= d <= far: gain x (1 - (d - near) / (far - near)); d > far: gain 0. The flat picture keeps the game's own
// faded value; the eyes evaluate the same rule from each eye's own position (scenery renderer).
float LampRegistry::camera_fade(float d,float near_distance,float far_distance) {
    if(!(d>0)) return 0;
    if(d<near_distance) return 1;
    if(d>far_distance || !(far_distance>near_distance)) return 0;
    return 1-(d-near_distance)/(far_distance-near_distance);
}
bool LampRegistry::light(unsigned pool,uint32_t reference,D3DLIGHT8 &out,uint32_t *source_key,DirectX::XMFLOAT2 *fade) const {
    if(!installed_ || pool>=2 || reference<1 || reference>256) return false;
    const auto *b=resolved_[pool][reference-1];
    if(!b) return false;
    out=b->light;
    if(source_key) *source_key=b->key;
    if(fade) *fade=eye_fade_ && b->source.camera_fade_only && b->source.fade_far>b->source.fade_near ? DirectX::XMFLOAT2{b->source.fade_near,b->source.fade_far} : DirectX::XMFLOAT2{};
    if(!disabled_.empty() && disabled_.count(b->key)) { out.Diffuse={};out.Ambient={};out.Theta=0;out.Attenuation2=1; }
    return true;
}
bool LampRegistry::shadow_light(uint32_t requested,uint32_t &key,uint64_t &generation,D3DLIGHT8 &out) const {
    const Bound *chosen=nullptr;
    if(requested) {
        const auto found=bound_.find(requested);
        if(found==bound_.end() || !found->second.ready || disabled_.count(requested)) return false;
        chosen=&found->second;
    }
    else
    for(const auto &[id,b]:bound_) {
        if(!b.ready || disabled_.count(id)) continue;
        if(!chosen || id<chosen->key) chosen=&b;
    }
    if(!chosen) return false;
    key=chosen->key; generation=chosen->source.generation; out=chosen->light; return true;
}
void LampRegistry::disable(uint32_t key,bool disabled) { if(disabled) disabled_.insert(key);else disabled_.erase(key); }
void LampRegistry::dump(FILE *f) const {
    fprintf(f,"{\"epoch\":%llu,\"source_generations\":%llu,\"retirements\":%llu,\"layout\":{\"pool\":%u,\"gain\":%u,\"power\":%u,\"range\":%u,\"power_ratio\":%u,\"range_ratio\":%u,\"stream\":%u},\"sources\":[",epoch_,next_generation_,retirements_,unsigned(layout_.pool),layout_.gain,layout_.power,layout_.range,layout_.power_ratio,layout_.range_ratio,layout_.stream);
    bool first=true;
    for(const auto &[key,b]:bound_) {
        const auto &s=b.source;const auto &l=b.light;
        fprintf(f,"%s{\"key\":%u,\"instances\":%u,\"ready\":%s,\"disabled\":%s,\"object\":%u,\"generator\":%u,\"generation\":%llu,\"updated_frame\":%llu,\"schedule_supported\":%s,\"position_supported\":%s,\"stored\":[%.9g,%.9g,%.9g],\"world\":[%.9g,%.9g,%.9g],\"attachments\":[%u,%u,%u],\"base_range\":%.9g,\"base_power\":%.9g,\"power_ratio\":%.9g,\"range_ratio\":%.9g,\"schedule_gain\":%.9g,\"fade\":[%.9g,%.9g],\"color\":%u,\"range\":%.9g,\"power\":%.9g,\"diffuse\":[%.9g,%.9g,%.9g]}",first?"":",",key,b.sources,b.ready?"true":"false",disabled_.count(key)?"true":"false",unsigned(s.object),unsigned(s.generator),s.generation,s.updated_frame,s.schedule_supported?"true":"false",s.position_supported?"true":"false",s.stored.x,s.stored.y,s.stored.z,s.world.x,s.world.y,s.world.z,unsigned(s.primary),unsigned(s.secondary),unsigned(s.override_matrix),s.base_range,s.base_power,s.power_ratio,s.range_ratio,s.schedule_gain,s.fade_near,s.fade_far,s.color,l.Range,l.Theta,l.Diffuse.r,l.Diffuse.g,l.Diffuse.b);first=false;
    }
    fprintf(f,"],\"references\":[");
    for(unsigned pool=0;pool<references_.size();++pool) {
        fprintf(f,"%s[",pool?",":"");
        for(unsigned i=0;i<references_[pool].size();++i)
            fprintf(f,"%s%u",i?",":"",references_[pool][i]);
        fprintf(f,"]");
    }
    fprintf(f,"],\"published\":[");first=true;
    // Inspection only: the original's fixed source table, before any owned tint
    // or removal of its camera-distance gain. No extra per-frame reads.
    for(unsigned i=0;i<256;++i) {
        const auto p=layout_.pool+i*0x70;
        const auto key=rd<uint32_t>(p);if(!key)continue;
        const auto l=rd<D3DLIGHT8>(p+8);
        fprintf(f,"%s{\"slot\":%u,\"key\":%u,\"type\":%u,\"position\":[%.9g,%.9g,%.9g],\"range\":%.9g,\"power\":%.9g,\"diffuse\":[%.9g,%.9g,%.9g]}",first?"":",",i,key,unsigned(l.Type),l.Position.x,l.Position.y,l.Position.z,l.Range,l.Theta,l.Diffuse.r,l.Diffuse.g,l.Diffuse.b);first=false;
    }
    fprintf(f,"]}");
}
}
