// Standalone deterministic Step 1 checks; no game launch, network or external framework.
#include "scene_registry.hpp"
#include "client_discovery.hpp"
#include "scene_actor_visibility.hpp"
#include "interaction_proxy.hpp"
#ifdef XI12_TEST_ACTOR_ANIMATION
#include "owned_actor_animation.hpp"
#include "../src/scene/animation_input.hpp"
#include "owned-actor-clock-fixtures.hpp"
#include "owned_actor_vertices.hpp"
#include "owned_actor_renderer.hpp"
#include "../src/scene/recipes.hpp"
#include "cpu_deform.hpp"
#endif
#include "scene_view_query.hpp"
#include "vr_sky_card.hpp"
#include "effect_texcoords.hpp"
#include "effect_coordinates.hpp"
#include "vr_cursor_discovery.hpp"
#include "lamps.hpp"
#include "memory_reader.hpp"
#include "game.hpp"
#include "material_maps.hpp"
#include "xi.hpp"
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <fstream>
#include <limits>
namespace xi12 {
void log(const char *, ...) {}
// This offline target links the real private-state serializer, never a configured live-client hook.
int cfg_int(const char *,int fallback) { return fallback; }
std::string cfg(const char *,const char *fallback) { return fallback; }
// (The lamps' file of learned places, lamp-places.txt in xiris\cache beside the renderer: here under the temporary folder.)
std::wstring dll_dir() { wchar_t folder[MAX_PATH]{}; GetTempPathW(MAX_PATH,folder); return folder; }
}
#include "native.hpp"
namespace xi12::native {   // (the long-frame breakdown's timers are renderer.cpp's: here they time nothing)
MaterialLabel material_label(uint64_t, const char (&)[17]) { return {}; }   // registry fixtures have no texture label table
HitchTimes g_hitch;
HitchScope::HitchScope(double &s) : slot(s) {}
HitchScope::~HitchScope() {}
}
using namespace xi12::native;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %u: %s\n",__LINE__,#x); exit(1); } ++checks; } while(0)
unsigned checks=0;
// The detour test's function (x+1) and its hook, which calls the moved bytes and adds 100.
using Plus=int(__cdecl *)(int);
Plus plus_original=nullptr;
int __cdecl plus_hook(int x) { return plus_original(x)+100; }
// Every `new` of this program is counted: what runs for each character each frame must take nothing from the heap.
unsigned allocations=0;
void *operator new(size_t size) { ++allocations; if (void *p=malloc(size?size:1)) return p; throw std::bad_alloc(); }
void operator delete(void *p) noexcept { free(p); }
void operator delete(void *p,size_t) noexcept { free(p); }
bool __fastcall test_tint(uintptr_t,void *,D3DLIGHT8 *) { return true; }
void *map_image(const char *path) {
    std::ifstream f(path,std::ios::binary); if (!f) return nullptr;
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)),{});
    const auto dos=reinterpret_cast<const IMAGE_DOS_HEADER *>(raw.data());
    const auto nt=reinterpret_cast<const IMAGE_NT_HEADERS32 *>(raw.data()+dos->e_lfanew);
    auto memory=static_cast<uint8_t *>(VirtualAlloc(reinterpret_cast<void *>(nt->OptionalHeader.ImageBase),nt->OptionalHeader.SizeOfImage,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE));
    if (!memory) return nullptr;
    memcpy(memory,raw.data(),nt->OptionalHeader.SizeOfHeaders);
    auto section=IMAGE_FIRST_SECTION(nt);
    for (unsigned n=0;n<nt->FileHeader.NumberOfSections;++n,++section) if (section->SizeOfRawData) memcpy(memory+section->VirtualAddress,raw.data()+section->PointerToRawData,section->SizeOfRawData);
    const auto delta=uint32_t(uintptr_t(memory)-nt->OptionalHeader.ImageBase);
    const auto rel=nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    for (unsigned cursor=0;cursor<rel.Size;) {
        const auto b=reinterpret_cast<const IMAGE_BASE_RELOCATION *>(memory+rel.VirtualAddress+cursor);
        if (b->SizeOfBlock<8) break;
        const auto entries=reinterpret_cast<const uint16_t *>(b+1);
        for (unsigned j=0;j<(b->SizeOfBlock-8)/2;++j) if ((entries[j]>>12)==IMAGE_REL_BASED_HIGHLOW) *reinterpret_cast<uint32_t *>(memory+b->VirtualAddress+(entries[j]&0xfff))+=delta;
        cursor+=b->SizeOfBlock;
    }
    return memory;
}
int main(int argc,char **argv) {
    {   // The lamp registry's reader (memory_reader.hpp): a stretch of memory is kept whole, so a read that runs
        // downward through it, as a data file's list of resources does, asks Windows a few times, not once a page; the
        // answers are what asking every time gives.
        const size_t page=4096;
        auto *block=static_cast<uint8_t *>(VirtualAlloc(nullptr,16*page,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
        CHECK(block!=nullptr);
        const auto at=[&](unsigned n) { return reinterpret_cast<uintptr_t>(block)+n*page; };
        unsigned asked=0;
        {   // one stretch, read from its last page down to its first
            MemoryReader reader;reader.asked=&asked;
            for(int n=15;n>=0;--n) CHECK(reader(at(unsigned(n))+8,48));
            CHECK(asked==2);                                    // the asked page, then the allocation from its start
            CHECK(reader(at(15)+page-48,48) && !reader(at(15)+page-48,49) && asked==2);   // up to the stretch's end, not past it
        }
        DWORD old=0;
        CHECK(VirtualProtect(block+8*page,page,PAGE_NOACCESS,&old));   // now three stretches: pages 0-7, 8, 9-15
        {
            MemoryReader reader;reader.asked=&asked;asked=0;
            CHECK(reader(at(15)+8,48) && asked==4);             // the asked page, then the three stretches up to its own
            for(int n=14;n>=9;--n) CHECK(reader(at(unsigned(n))+8,48));
            CHECK(asked==4);
            CHECK(!reader(at(8)+8,48) && asked==5);             // the page no one may read
            CHECK(!reader(at(9)-8,48));                         // a read that starts in it
            CHECK(!reader(at(8)-8,48) && asked==8);             // a read that runs into it (its own stretch found: two questions)
            for(int n=7;n>=0;--n) CHECK(reader(at(unsigned(n))+8,48));
            CHECK(reader(at(8)-48,48) && asked==8);             // pages 0-7 known whole by then
            CHECK(!reader(0,48) && asked==8);                   // no pointer: no question
        }
        CHECK(VirtualProtect(block+8*page,page,PAGE_READWRITE,&old));
        for(unsigned n=0;n<16;n+=2) CHECK(VirtualProtect(block+n*page,page,PAGE_READONLY,&old));   // sixteen stretches
        {   // more stretches than are worth walking: that allocation's pages are kept as Windows answers, as before
            MemoryReader reader;reader.asked=&asked;asked=0;
            auto *wide=static_cast<uint8_t *>(VirtualAlloc(nullptr,40*page,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
            CHECK(wide!=nullptr);
            for(unsigned n=0;n<40;n+=2) CHECK(VirtualProtect(wide+n*page,page,PAGE_READONLY,&old));   // forty stretches
            const auto wide_at=[&](unsigned n) { return reinterpret_cast<uintptr_t>(wide)+n*page; };
            CHECK(reader(wide_at(39)+8,48) && asked==1+MemoryReader::kMostStretches);   // walked, then given up
            CHECK(reader(wide_at(37)+8,48) && asked==2+MemoryReader::kMostStretches);   // one question a page from then on
            CHECK(reader(wide_at(39)+8,48) && asked==2+MemoryReader::kMostStretches);   // (what was answered is kept)
            CHECK(reader(at(15)+8,48) && asked==2+MemoryReader::kMostStretches+1+15);   // another allocation: the fifteen stretches below its page
            VirtualFree(wide,0,MEM_RELEASE);
        }
        VirtualFree(block,0,MEM_RELEASE);
        { MemoryReader reader;reader.asked=&asked;asked=0;CHECK(!reader(at(3)+8,48) && asked==1); }   // memory the game has freed
    }
    {   // The game's detours (front/game.cpp): the first bytes move into a trampoline that runs them and jumps back,
        // the hook is called in their place, removal puts them back. One that cannot be written leaves nothing behind.
        auto *code=static_cast<uint8_t *>(VirtualAlloc(nullptr,4096,MEM_RESERVE|MEM_COMMIT,PAGE_EXECUTE_READWRITE));
        CHECK(code!=nullptr);
        const uint8_t plus_one[]{0x90,0x90,0x90,0x90,0x90,0x90,0x8B,0x44,0x24,0x04,0x83,0xC0,0x01,0xC3};   // (nops) return x+1
        memcpy(code,plus_one,sizeof plus_one);
        const auto plus=reinterpret_cast<Plus>(code);
        void *hook=reinterpret_cast<void *>(&plus_hook);
        xi12::game::Detour d;
        CHECK(xi12::game::install(d,uintptr_t(code),hook) && d.installed && xi12::game::is_jump_to(uintptr_t(code),hook));
        plus_original=reinterpret_cast<Plus>(d.trampoline);
        CHECK(plus(1)==102);
        CHECK(xi12::game::remove(d) && !d.installed && !memcmp(code,plus_one,sizeof plus_one) && plus(1)==2);
        CHECK(xi12::game::install(d,uintptr_t(code),hook) && plus(1)==102);
        const uint8_t other[5]{0xE9,0,0,0,0};   // another tool's jump on top of ours: ours stays, as a pass-through
        uint8_t ours[5];memcpy(ours,code,5);memcpy(code,other,5);
        CHECK(!xi12::game::remove(d) && d.installed);
        memcpy(code,ours,5);
        CHECK(xi12::game::remove(d) && plus(1)==2);
        CHECK(xi12::game::install(d,uintptr_t(code),hook,6) && code[5]==0x90 && plus(1)==102);   // six bytes moved: a jump, a nop
        CHECK(xi12::game::remove(d) && !memcmp(code,plus_one,sizeof plus_one) && plus(1)==2);
        CHECK(!xi12::game::install(d,0,hook) && !xi12::game::install(d,uintptr_t(code),hook,4) && !d.installed);   // (none found; too few)
        // Code that cannot be made writable (a read-only view: VirtualProtect refuses it)
        const HANDLE mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,4096,nullptr);
        CHECK(mapping!=nullptr);
        if(auto *writer=static_cast<uint8_t *>(MapViewOfFile(mapping,FILE_MAP_WRITE,0,0,0))) { memcpy(writer,plus_one,sizeof plus_one);UnmapViewOfFile(writer); }
        auto *view=static_cast<const uint8_t *>(MapViewOfFile(mapping,FILE_MAP_READ,0,0,0));
        CHECK(view!=nullptr && !memcmp(view,plus_one,sizeof plus_one));
        xi12::game::Detour refused;
        CHECK(!xi12::game::install(refused,uintptr_t(view),hook) && !refused.installed && !refused.target && !refused.trampoline);
        CHECK(!memcmp(view,plus_one,sizeof plus_one));
        if(auto *writer=static_cast<uint8_t *>(MapViewOfFile(mapping,FILE_MAP_WRITE,0,0,0))) {   // ours there, but no longer writable
            const auto rel=int32_t(uintptr_t(hook)-(uintptr_t(view)+5));writer[0]=0xE9;memcpy(writer+1,&rel,4);UnmapViewOfFile(writer);
        }
        refused.target=uintptr_t(view);refused.hook=hook;refused.installed=true;
        CHECK(xi12::game::is_jump_to(uintptr_t(view),hook) && !xi12::game::remove(refused) && refused.installed);   // (still ours)
        UnmapViewOfFile(view);CloseHandle(mapping);VirtualFree(code,0,MEM_RELEASE);
    }
    {   // Two bytes of code switched between the game's and ours (front/game.cpp), as the character shadows and full detail do
        using Switch=xi12::game::CodeSwitch;
        auto *code=static_cast<uint8_t *>(VirtualAlloc(nullptr,4096,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
        CHECK(code!=nullptr);
        code[0]=0x0f;code[9]=0x84;
        Switch s{nullptr,{uintptr_t(code),uintptr_t(code+9)},{0x0f,0x84},{0x90,0xe9}};   // (the module: none, as FFXiMain.dll here)
        CHECK(!strcmp(s.state("ours","game"),"game") && s.set(false)==Switch::Same);
        CHECK(s.set(true)==Switch::Switched && code[0]==0x90 && code[9]==0xe9 && !strcmp(s.state("ours","game"),"ours"));
        CHECK(s.set(true)==Switch::Same);
        code[9]=0x11;   // another tool's byte: left alone either way
        CHECK(!strcmp(s.state("ours","game"),"changed") && s.set(false)==Switch::Changed && s.set(true)==Switch::Changed && code[9]==0x11);
        code[9]=0xe9;
        CHECK(s.restore()==Switch::Switched && code[0]==0x0f && code[9]==0x84);
        CHECK(!strcmp(s.state("ours","game"),"unavailable") && s.set(true)==Switch::Same && code[0]==0x0f);   // forgotten
        VirtualFree(code,0,MEM_RELEASE);
    }
    {   // The zone's water: an object's level from its flags word, the map from above, its boxes.
        CHECK(scene_view_water_level(0)==0.f && scene_view_water_level(0xFC00003Fu)==0.f);   // (the bits beside the level)
        CHECK(scene_view_water_level((uint32_t(1997)&0xFFFFFu)<<6)==1997.f/256 && scene_view_water_level((uint32_t(-512)&0xFFFFFu)<<6)==-2.f);
        CHECK(water_map_build({}).empty());
        const auto square=[](float level) { return std::vector<SceneViewWater>{{{0,3,0},{10,3,0},{0,3,10},level},{{10,3,0},{10,3,10},{0,3,10},level}}; };
        auto faces=square(0.f);
        WaterMap map=water_map_build(faces);
        CHECK(!map.empty() && map.faces==2 && map.levels==1 && map.origin_x==-18.f && map.origin_z==-18.f);
        CHECK(map.at(5,5)==0.f && map.at(0.5f,9.5f)==0.f);                       // over the water
        CHECK(map.at(-0.5f,5)==0.f && map.at(11.5f,5)==0.f && map.at(5,-1.5f)==0.f);   // the squares within a unit of its edge
        CHECK(map.at(12.5f,5)==WaterMap::kNone && map.at(5,12.5f)==WaterMap::kNone && map.at(-2.5f,5)==WaterMap::kNone && map.at(500,5)==WaterMap::kNone);   // farther: none
        {   // The shore: the nearest water's level and how far, kShore squares round it; none beyond.
            const auto far_at=[&](float x,float z) { return map.shore_far[size_t(std::floor(z-map.origin_z))*map.width+size_t(std::floor(x-map.origin_x))]; };
            const auto shore_at=[&](float x,float z) { return map.shore[size_t(std::floor(z-map.origin_z))*map.width+size_t(std::floor(x-map.origin_x))]; };
            CHECK(far_at(5,5)==0 && shore_at(5,5)==0.f && far_at(12.5f,5)==1 && shore_at(12.5f,5)==0.f);
            CHECK(far_at(20.5f,5)==9 && far_at(20.5f,20.5f)==9 && far_at(27.5f,5)==16 && shore_at(27.5f,5)==0.f);
            CHECK(far_at(28.5f,5)==255 && shore_at(28.5f,5)==WaterMap::kNone && map.at(20.5f,5)==WaterMap::kNone);   // (the shore is not water)
            const size_t i=size_t(std::floor(5-map.origin_z))*map.width+size_t(std::floor(20.5f-map.origin_x));
            CHECK(water_shore_packed(map,i)==(9u<<16) && water_shore_packed(map,i+8)==0);   // (level 0, 9 away; none past 16)
            map.shore[i]=-2.5f; CHECK(water_shore_packed(map,i)==((9u<<16)|uint16_t(-160)));
        }
        {   // Inward from the edge: 1 on the water's edge square, kInside at most, 0 off the water.
            const auto in_at=[&](float x,float z) { return map.inside[size_t(std::floor(z-map.origin_z))*map.width+size_t(std::floor(x-map.origin_x))]; };
            CHECK(in_at(11.5f,5)==1 && in_at(-1.5f,5)==1 && in_at(-0.5f,5)==2 && in_at(5,-1.5f)==1);   // (the water reaches x -2 to 11)
            CHECK(in_at(10.5f,5)==2 && in_at(5,5)==WaterMap::kInside && in_at(12.5f,5)==0 && in_at(20.5f,5)==0);
        }
        for(const auto &f:square(5.f)) faces.push_back(f);                        // two levels over one place: the lower water's (+y is down)
        map=water_map_build(faces);
        CHECK(map.levels==2 && map.at(5,5)==5.f);
        CHECK(water_map_build(square(0.f),8).empty());                            // wider than the limit: no map
        {   // A level of 0 beside water with a level. Its bed at 3 lies under 2: the sea beside the sea, and it takes 2.
            // Its bed at 3 stands above 7.8: an upper pond, water at 0. A shore of its own at 0 (its bed from 0.5): its
            // own water, whatever lies beside it. Taken whole once entered: its far end, bed at 1, with the rest.
            const auto bed=[&](float level,float y,float x) { auto f=square(level); for(auto &g:f) { g.a.y=g.b.y=g.c.y=y; g.a.x+=x; g.b.x+=x; g.c.x+=x; } return f; };
            const auto with=[&](std::vector<SceneViewWater> a,const std::vector<SceneViewWater> &b) { a.insert(a.end(),b.begin(),b.end()); return a; };
            const WaterMap under=water_map_build(with(bed(0.f,3.f,0),bed(2.f,3.f,10))), over=water_map_build(with(bed(0.f,3.f,0),bed(7.8f,9.f,10)));
            CHECK(under.at(2,5)==2.f && under.at(15,5)==2.f && under.taken>0);
            CHECK(over.at(2,5)==0.f && over.at(15,5)==7.8f && over.taken==0);
            const WaterMap shore=water_map_build(with(bed(0.f,0.5f,0),bed(-0.7f,0.5f,10)));
            CHECK(shore.at(2,5)==0.f && shore.at(15,5)==-0.7f && shore.taken==0);
            const WaterMap whole=water_map_build(with(with(bed(0.f,5.f,0),bed(0.f,3.f,-10)),bed(4.f,5.f,10)));
            CHECK(whole.at(2,5)==4.f && whole.at(-8,5)==4.f && whole.at(15,5)==4.f);   // (the far end stands a unit over the water: dry)
            CHECK(water_map_build(square(0.f)).taken==0);                              // alone: water at 0
            // One canal over another (Bastok Markets): water at -4 over a bed at -2, right over water at 7.8 over a bed at
            // 8. The upper bed is under the upper water, the lower bed under the lower; between them (the upper canal's
            // outside wall) dry. Water a unit or less over the other: the lower alone.
            const WaterMap two=water_map_build(with(bed(-4.f,-2.f,0),bed(7.8f,8.f,0)));
            CHECK(two.stacked>0 && two.at(5,5)==7.8f && two.at(5,-2.f,5)==-4.f && two.at(5,8.f,5)==7.8f && two.at(5,-1.f,5)==7.8f);
            CHECK(0.f-two.at(5,0.f,5)<0 && -5.f-two.at(5,-5.f,5)<0);                   // (over the water it belongs to: dry)
            const WaterMap close_by=water_map_build(with(bed(1.f,2.f,0),bed(1.5f,2.f,0)));
            CHECK(close_by.stacked==0 && close_by.upper.empty() && close_by.at(5,2.f,5)==1.5f);
        }
        // The sea the game draws past the water it marks (Kazham): each sheet's box at its height, the highest where two lie
        // over one square, none beyond them; and the levels the faces gave, for which sheets count.
        {
            CHECK(water_sheets_build({}).empty());
            const WaterSheets sea=water_sheets_build({{-0.02f,0,0,40,20},{-0.5f,30,0,60,8}});
            CHECK(!sea.empty() && sea.at(10,10)==-0.02f && sea.at(35,4)==-0.5f && sea.at(50,15)==WaterMap::kNone && sea.at(-10,0)==WaterMap::kNone);
            CHECK(water_sheets_build({{0,0,0,1e6f,10}}).empty());                       // wider than the limit: none
            CHECK(water_map_build(square(0.f)).marked.size()==1);
            // A sheet counts only when most of its points lie past the marked water (a wave strip along the shore does not).
            const WaterMap marked=water_map_build(square(0.f));
            const float shore[4][2]{{1,1},{9,1},{9,9},{40,9}}, open[4][2]{{1,1},{40,1},{40,40},{1,40}};
            CHECK(!water_sheet_past_marked(marked,shore,4,0.f) && water_sheet_past_marked(marked,open,4,0.f));
            CHECK(water_sheet_past_marked(marked,shore,4,5.f) && !water_sheet_past_marked(marked,open,0,0.f));   // (another level's water: past it)
        }
    }
    // A model the game freed while it waited for its textures (Escha - Zi'Tah): a slot that cannot be read or holds
    // no pointer counts as ready (the model is read again), the reread gives 0 (changed), and a scene read that faults in the
    // game's memory drops our scene, never the game.
    {
        WorldCasterLayout w{}; w.cutout.texture_primary=sizeof(uintptr_t); w.cutout.texture_alternate=2*sizeof(uintptr_t);
        uintptr_t record[3]{}, slot=uintptr_t(record), stale=0x60;
        CHECK(!scenery_texture_ready(uintptr_t(&slot),w));                 // still waiting
        record[1]=0x1234; CHECK(scenery_texture_ready(uintptr_t(&slot),w));   // bound
        CHECK(scenery_texture_ready(uintptr_t(&stale),w));                  // not a pointer: the memory is another's now
        CHECK(scenery_texture_ready(0x60,w));                               // cannot be read
        SceneryLayout l{}; l.instance=4; uint64_t textures=1;
        CHECK(scenery_asset_revision_guarded(0x60,w,l,textures,false)==0 && textures==0);
        SceneRegistry r; r.layout.placement_step=1; r.layout.pool_step=16;
        ZoneLight light{}; light.player=1; light.renderer=0x60;
        CHECK(!r.begin_guarded(&light,1) && r.read_faults==1 && !r.in_world);
        // Faults in a row: read again the next frame, then 2, then 4 frames later, never a whole read each frame.
        CHECK(!r.begin_guarded(&light,2) && r.read_faults==2);
        CHECK(!r.begin_guarded(&light,3) && r.read_faults==2);              // waited out, not read
        CHECK(!r.begin_guarded(&light,4) && r.read_faults==3);
        for(uint64_t f=5;f<8;++f) CHECK(!r.begin_guarded(&light,f) && r.read_faults==3);
        CHECK(!r.begin_guarded(&light,8) && r.read_faults==4);
        light.player=0; CHECK(!r.begin_guarded(&light,15) && r.read_faults==4);   // (still waiting: frame 16 is next)
        CHECK(r.begin_guarded(&light,16) && r.read_run==0);                 // a read that went through: the count starts over
    }
    // A lamp's glass: of a piece's lantern-sized surfaces, the one nearest each lamp (within half a unit).
    {
        using V=std::vector<DirectX::XMFLOAT3>;
        const V hood{{0,.4f,0},{.3f,.45f,0},{-.3f,.45f,0}}, glass{{0,-.15f,0},{.1f,-.5f,0},{-.1f,-.8f,0}},
            wall{{0,0,-.1f},{3,0,-.1f},{0,3,-.1f}}, far_glass{{5,0,0},{5.1f,-.2f,0},{4.9f,-.2f,0}};
        CHECK(lamp_glass_surfaces({hood,glass,wall},{{0,0,0}})==2);   // the glass, not the hood beside it nor the nearer wall
        CHECK(lamp_glass_surfaces({hood},{{0,0,0}})==1);              // (a lone part near the flame: its own)
        CHECK(lamp_glass_surfaces({wall},{{0,0,0}})==0);              // a wall reaching past 1.5 units never is
        CHECK(lamp_glass_surfaces({glass},{{0,.6f,0}})==0);           // nothing within half a unit of the lamp
        CHECK(lamp_glass_surfaces({hood,glass,far_glass},{{0,0,0},{5,0,0}})==6);   // each lamp its own glass
        CHECK(lamp_glass_surfaces({},{{0,0,0}})==0);
    }
    // A dark copy's glass (lit with lamps as our own lights): found around a lamp of ours as around the game's flame; found again when they change.
    {
        const auto lamps=std::make_unique<LampRegistry>(); const auto registry=std::make_unique<SceneRegistry>();   // (too big for the stack)
        SceneRegistry &r=*registry; r.lamps=lamps.get(); r.lamp_glass_on=true;
        const auto surface=[](std::vector<DirectX::XMFLOAT3> at) { ScenerySurface s; for(const auto &p:at) { SceneryVertex v{}; v.position=p; s.vertices.push_back(v); } return s; };
        SceneryAsset lantern; lantern.bounds={{-.3f,-.8f,-.1f},{.3f,.45f,.1f}};
        lantern.surfaces={surface({{0,.4f,0},{.3f,.45f,0},{-.3f,.45f,0}}),surface({{0,-.15f,0},{.1f,-.5f,0},{-.1f,-.8f,0}})};
        SceneObject o; DirectX::XMStoreFloat4x4(&o.world,DirectX::XMMatrixTranslation(10,0,0));
        CHECK(r.lamp_glass(o,lantern)==0);          // no flame of the game's: no glass
        r.set_model_lamp_places({{10,0,0}});
        CHECK(r.lamp_glass(o,lantern)==2);          // a lamp of ours in it: its glass, not its hood
        const uint32_t stamp=r.lamp_places_stamp;
        r.set_model_lamp_places({{10,0,0}});
        CHECK(r.lamp_places_stamp==stamp);          // (the same lamps: what was found stands)
        r.set_model_lamp_places({{30,0,0}});
        CHECK(r.lamp_glass(o,lantern)==0);          // the lamp gone from it: no glass again
        r.lamp_glass_on=false; r.set_model_lamp_places({{10,0,0}});
        CHECK(r.lamp_glass(o,lantern)==0);          // with the lanterns' glow off, none
    }
    // Lamps the game leaves dark on copies of a lamp's model (Upper Jeuno's wall lanterns: 11 of 16 lit, 5 dark).
    {
        using namespace DirectX;
        const auto piece=[](const char *model,float turn,float x,float z,float scale=1.f,XMFLOAT3 lo={-.45f,-.9f,-.15f},XMFLOAT3 hi={.45f,0,.15f}) {
            LampModelPiece p{model,{},lo,hi};
            XMStoreFloat4x4(&p.world,XMMatrixScaling(scale,scale,scale)*XMMatrixRotationY(turn)*XMMatrixTranslation(x,-3,z));
            return p;
        };
        const auto at=[](const LampModelPiece &p,XMFLOAT3 local) { XMFLOAT3 w; XMStoreFloat3(&w,XMVector3TransformCoord(XMLoadFloat3(&local),XMLoadFloat4x4(&p.world))); return w; };
        const auto close=[](XMFLOAT3 a,XMFLOAT3 b) { return fabsf(a.x-b.x)+fabsf(a.y-b.y)+fabsf(a.z-b.z)<1e-3f; };
        const XMFLOAT3 flame{0,-.4f,.05f};   // the lantern's flame, in the model
        std::vector<LampModelPiece> pieces{piece("lanp2",0,0,0),piece("lanp2",1.f,20,0),piece("lanp2",2.f,40,0),piece("lanp2",3.f,60,0),
            piece("lanp2",.5f,80,0),piece("lanp2",-1.f,100,30,1.5f)};
        std::vector<XMFLOAT3> lamps{at(pieces[0],flame),at(pieces[1],flame),at(pieces[2],flame),at(pieces[3],flame)};
        auto found=model_lamps(pieces,lamps,lamps,{});
        CHECK(found.size()==2 && found[0].piece==4 && close(found[0].at,at(pieces[4],flame)) && found[0].twin==3);   // the nearest lit copy's
        CHECK(found.size()==2 && found[1].piece==5 && close(found[1].at,at(pieces[5],flame)));   // a larger copy: its flame as far in
        CHECK(found.size()==2 && found[0].from==3 && found[1].from==found[1].twin);   // (the lit copy's piece: lamp i is in piece i)
        // The lit copy's pictures, drawn again in a dark copy: at the same place of the dark copy, turned and scaled with it.
        {
            const XMFLOAT3 spark{.1f,-.3f,.08f};
            XMFLOAT3 to;
            CHECK(lamp_copy_place(pieces[3].world,pieces[4].world,at(pieces[3],spark),to) && close(to,at(pieces[4],spark)));
            CHECK(lamp_copy_place(pieces[3].world,pieces[5].world,at(pieces[3],spark),to) && close(to,at(pieces[5],spark)));
            XMFLOAT4X4 flat{}; CHECK(!lamp_copy_place(flat,pieces[4].world,spark,to));   // (a lit copy with no size: none)
        }
        // Flame-first lamps (flame_table.hpp). The list: sorted, so its search finds every line; a street lamp's glow and
        // the common flame are lamps, by what they show, their folder and sheet or flat; a chimney's smoke is not; a name
        // the game ends with a zero byte is found as the list writes it.
        {
            const auto cc=[](const char *s) { return uint32_t(uint8_t(s[0]))|uint32_t(uint8_t(s[1]))<<8|uint32_t(uint8_t(s[2]))<<16|uint32_t(uint8_t(s[3]))<<24; };
            for(size_t i=1;i<std::size(kFlameKinds);++i) {
                const int c=memcmp(kFlameKinds[i-1].name,kFlameKinds[i].name,8);
                CHECK(c<0 || (!c && kFlameKinds[i-1].sheet<kFlameKinds[i].sheet));
            }
            for(const auto &k:kFlameKinds) CHECK(k.name[8]==0 && k.sheet<=1);
            CHECK(flame_is_lamp(cc("ltcu"),false,cc("ligh")) && !flame_is_lamp(cc("ltcu"),true,cc("ligh")));
            CHECK(flame_is_lamp(cc("hi12"),true,cc("hi  ")) && !flame_is_lamp(cc("hi11"),true,cc("smk2")) && !flame_is_lamp(0,false,0));
            CHECK(flame_is_lamp(cc("hi12"),true,cc("tai\0")) && !flame_is_lamp(cc("hi12"),true,cc("lrnd")));
            // (a pool of lamplight the game paints round a lamp's foot is no lamp: Port Bastok's; the lamp over it is)
            CHECK(!flame_is_lamp(cc("twlt"),false,cc("twli")) && flame_is_lamp(cc("ligh"),true,cc("twli")));
            // (the light the game gives a kind where it lights it: a hanging lamp's glow; none for a pillar's fire, which
            // the game lights nowhere; no kind for a picture off the list)
            const FlameKindName *glow=flame_kind_of(cc("2ram"),false,cc("pame")),*flame=flame_kind_of(cc("hi12"),true,cc("fir0")),
                *pillar=flame_kind_of(cc("twwl"),false,cc("twwl"));
            // (a hearth's flame: no strength from the torches painted with the same flame, their colour only)
            CHECK(glow && glow->reach==4.5f && glow->power==5.f && flame && flame->reach==0.f && flame->power==0.f && flame->colour[0]==1.f);
            CHECK(pillar && pillar->reach==0.f && pillar->power==0.f && !flame_kind_of(cc("twlt"),false,cc("twli")));
            // (a painted glow against a flame: a desk lamp's halo and a wall lamp's, a hearth's fire)
            CHECK(flame_kind_of(cc("ltcu"),false,cc("lmp0"))->glow==1 && glow->glow==1 && flame->glow==0);
            // (held to its glow, lamp_cap: a desk lamp's halo 5 units across holds the game's power 15 to 9 and leaves
            // its reach; one 2 units across holds both; a torch's flame holds nothing; a street lamp is within)
            { float r=9.f,p=15.f; lamp_cap(5.f,r,p); CHECK(r==9.f && fabsf(p-9.f)<1e-4f); }
            { float r=9.f,p=15.f; lamp_cap(2.f,r,p); CHECK(fabsf(r-10.f*std::cbrt(0.4f))<1e-3f && fabsf(p-9.f*std::sqrt(0.4f))<1e-3f); }
            { float r=9.f,p=11.25f; lamp_cap(1.23f,r,p); CHECK(r==9.f && p==11.25f); }
            { float r=6.f,p=7.5f; lamp_cap(5.08f,r,p); CHECK(r==6.f && p==7.5f); }
            // (and its colour, the strongest part as 1: a lamp's warm light)
            CHECK(glow->colour[0]==1.f && glow->colour[1]>0.4f && glow->colour[1]<0.8f && glow->colour[2]<glow->colour[1] && pillar->colour[0]==0.f);
            for(const auto &k:kFlameKinds) {
                const float most=(std::max)(k.colour[0],(std::max)(k.colour[1],k.colour[2]));
                CHECK((most==1.f || (most==0.f && k.reach==0.f)) && k.colour[0]>=0.f && k.colour[1]>=0.f && k.colour[2]>=0.f);
            }
            for(const auto &k:kFlameKinds) CHECK(k.reach>=0.f && k.reach<=60.f && k.power>=0.f && k.power<=60.f && (k.reach>0.f)==(k.power>0.f));
            // A lamp's light by its drawn size: the game's middle light at a middle lamp; a small flame about a third as
            // bright as a street lamp and reaching less than half as far; no size below 0.3 or above 16 units counts.
            float reach=0,power=0,r2=0,p2=0;
            lamp_of_size(kMiddleLamp,reach,power); CHECK(fabsf(reach-8.f)<1e-4f && fabsf(power-6.f)<1e-4f);
            lamp_of_size(0.6f,reach,power); lamp_of_size(7.2f,r2,p2);
            CHECK(power<p2 && reach<r2 && p2/power>3.f && p2/power<4.f && r2/reach>2.f && r2/reach<2.5f && p2>7.f && p2<7.5f && r2>8.5f && r2<9.5f);
            lamp_of_size(0.f,reach,power); lamp_of_size(0.3f,r2,p2); CHECK(reach==r2 && power==p2 && power>1.f);
            lamp_of_size(440.f,reach,power); lamp_of_size(16.f,r2,p2); CHECK(reach==r2 && power==p2 && power<11.f && reach<12.f);
            lamp_of_size(NAN,reach,power); CHECK(fabsf(reach-8.f)<1e-4f && fabsf(power-6.f)<1e-4f);
        }
        // A draw moved by a world offset: in the effect pass (identity view, the world matrix placing it in the camera's
        // space) the offset turns with the camera; in a pass whose view is the camera, it is the offset itself.
        {
            XMFLOAT4X4 camera,world,view,moved; const XMFLOAT3 offset{3,-1,2},p{.2f,.5f,-.3f};
            XMStoreFloat4x4(&camera,XMMatrixRotationRollPitchYaw(.4f,-2.1f,.2f)*XMMatrixTranslation(-4,5,2));
            XMStoreFloat4x4(&world,XMMatrixRotationY(.7f)*XMMatrixTranslation(1,2,9));
            XMStoreFloat4x4(&view,XMMatrixIdentity());
            const auto point=[&](const XMFLOAT4X4 &m) { XMFLOAT3 r; XMStoreFloat3(&r,XMVector3TransformCoord(XMLoadFloat3(&p),XMLoadFloat4x4(&m))); return r; };
            const XMFLOAT3 drawn=point(world);
            XMFLOAT3 want; XMStoreFloat3(&want,XMLoadFloat3(&drawn)+XMVector3TransformNormal(XMLoadFloat3(&offset),XMLoadFloat4x4(&camera)));
            CHECK(moved_draw_world(world,view,camera,offset,moved) && close(point(moved),want));
            XMStoreFloat3(&want,XMLoadFloat3(&drawn)+XMLoadFloat3(&offset));
            CHECK(moved_draw_world(world,camera,camera,offset,moved) && close(point(moved),want));
        }
        // The game's near push, as FFXiMain's effect matrix builder does it: a card within 0.2 of the camera's plane moved
        // out to that depth along the eye's line, x, y, width and height scaled alike and y turned over (and only beyond it,
        // flags 4 and 8 turn y and depth over). Put back: the card as built without the push, either way of turning, in
        // front of the plane and behind it. A lit lantern 17.6 units to the side and 0.07 behind the plane lands 68 away.
        {
            const auto build=[](XMFLOAT3 c,bool flip,float cutoff) {
                XMFLOAT4X4 m; XMStoreFloat4x4(&m,XMMatrixScaling(.2f,.3f,.2f)*XMMatrixRotationZ(.3f));
                m._41=c.x; m._42=c.y; m._43=c.z;
                const float d=m._43;
                if(!(fabsf(d)<cutoff)) { if(flip) { m._43=-m._43; m._42=-m._42; } }
                else if(d!=0) { const float s=cutoff/d; m._43=-(s*d); m._11*=s; m._22*=s; m._41*=s; m._42=-(m._42*s); }
                return m;
            };
            const auto same=[](const XMFLOAT4X4 &a,const XMFLOAT4X4 &b) { for(int i=0;i<16;++i) if(fabsf((&a._11)[i]-(&b._11)[i])>1e-4f) return false; return true; };
            const auto off=[](const XMFLOAT4X4 &a,const XMFLOAT4X4 &b) { return sqrtf((a._41-b._41)*(a._41-b._41)+(a._42-b._42)*(a._42-b._42)+(a._43-b._43)*(a._43-b._43)); };
            XMFLOAT4X4 back;
            for(const bool flip:{true,false}) for(const float d:{-.07f,-.177f,-.199f,.05f,.15f}) {
                const XMFLOAT3 c{17.54f,1.89f,d};
                const XMFLOAT4X4 pushed=build(c,flip,.2f),want=build(c,flip,0);
                CHECK(off(pushed,want)>(d<0?30.f:1.f));   // (the fault: far off, on the other side when behind)
                CHECK(unpushed_card(pushed,c,flip,.2f,back) && same(back,want));
            }
            CHECK(fabsf(off(build({17.54f,1.89f,-.07f},true,.2f),build({17.54f,1.89f,-.07f},true,0))-67.9f)<1.f);
            for(const float d:{-.5f,.2f,0.f}) CHECK(!unpushed_card(build({17.54f,1.89f,d},true,.2f),{17.54f,1.89f,d},true,.2f,back));   // (not pushed)
            CHECK(!unpushed_card(build({17.54f,1.89f,-.07f},true,0),{17.54f,1.89f,-.07f},true,.2f,back));   // (a card not moved so)
            CHECK(!unpushed_card(build({17.54f,1.89f,-.07f},true,.2f),{17.54f,1.89f,-.07f},true,0,back));   // (the push not known)
            // A draw made from the card (its own matrix, or a local one before it): the same draw from the card put back.
            const XMFLOAT3 c{-3,1.2f,-.12f};
            const XMFLOAT4X4 pushed=build(c,true,.2f),want=build(c,true,0);
            XMFLOAT4X4 local,world,put,expect;
            CHECK(card_draw_world(pushed,pushed,want,put) && !memcmp(&put,&want,sizeof put));
            XMStoreFloat4x4(&local,XMMatrixScaling(.5f,.5f,1)*XMMatrixTranslation(0,.1f,0));
            XMStoreFloat4x4(&world,XMLoadFloat4x4(&local)*XMLoadFloat4x4(&pushed));
            XMStoreFloat4x4(&expect,XMLoadFloat4x4(&local)*XMLoadFloat4x4(&want));
            CHECK(card_draw_world(world,pushed,want,put) && same(put,expect));
            XMFLOAT4X4 flat=pushed; flat._31=flat._32=flat._33=0;
            CHECK(!card_draw_world(world,flat,want,put));   // (a flat card under another world: none)
        }
        // A copy in the camera's view, or within its reach of a side of the view (FFXI's right-handed camera, 90 degrees
        // wide, at 0 0 0 looking down -z; and a left-handed one looking down +z): drawn; wholly out of it: not.
        {
            XMFLOAT4X4 view,right,left,flat; XMStoreFloat4x4(&view,XMMatrixIdentity());
            XMStoreFloat4x4(&right,XMMatrixPerspectiveFovRH(XM_PIDIV2,1.f,.1f,500.f));
            XMStoreFloat4x4(&left,XMMatrixPerspectiveFovLH(XM_PIDIV2,1.f,.1f,500.f));
            XMStoreFloat4x4(&flat,XMMatrixOrthographicRH(10,10,.1f,500.f));
            CHECK(ball_in_view({0,0,-20},1,view,right) && ball_in_view({19,0,-20},1,view,right));   // ahead, and inside a side
            CHECK(ball_in_view({21,0,-20},2,view,right) && !ball_in_view({25,0,-20},2,view,right));   // past it, by less than its reach, and by more
            CHECK(!ball_in_view({0,30,-20},2,view,right) && !ball_in_view({0,0,20},2,view,right));   // above, and behind
            CHECK(ball_in_view({0,0,1},2,view,right));   // behind the camera by less than its reach
            CHECK(ball_in_view({0,0,20},1,view,left) && !ball_in_view({0,0,-20},1,view,left) && !ball_in_view({-30,0,20},2,view,left));
            CHECK(ball_in_view({0,0,20},1,view,flat));   // not a perspective projection: kept
            XMFLOAT4X4 camera; XMStoreFloat4x4(&camera,XMMatrixTranslation(-100,0,0));   // the camera at 100 0 0: the world moves with it
            CHECK(ball_in_view({100,0,-20},1,camera,right) && !ball_in_view({0,0,-20},1,camera,right));
        }
        auto flames=lamps; flames.push_back(at(pieces[4],{0,-.9f,0}));   // a picture of its own within 2 units: not dark
        CHECK(model_lamps(pieces,lamps,flames,{at(pieces[5],{0,2,0})}).empty());   // nor one with a scenery light within 4
        CHECK(model_lamps(pieces,{lamps[0],lamps[1]},lamps,{}).empty());   // two copies lit: not enough to call it a lamp's
        CHECK(model_lamps(pieces,{lamps[0],lamps[1],lamps[2]},{},{}).size()==3);   // three: the other three are dark
        auto off=lamps; off[2]=at(pieces[2],{0,-.75f,.05f}); off[3]=at(pieces[3],{0,-.05f,.05f});   // each at its own place in the model
        CHECK(model_lamps(pieces,off,off,{}).empty());
        off[2]=at(pieces[2],{0,-.65f,.05f});   // 0.25 units from the first two's: three agree
        CHECK(model_lamps(pieces,off,off,{}).size()==2);
        // Copies holding lamps all over the model, three of them at one place: not a lamp's model (a box dropped around
        // this and that). And one placed 30 times with 3 lit: at most 8 copies without for each with.
        std::vector<LampModelPiece> many;
        for(int i=0;i<30;++i) many.push_back(piece("pole",0,float(i)*20,50));
        std::vector<XMFLOAT3> scattered{at(many[0],flame),at(many[1],flame),at(many[2],flame),at(many[3],{.3f,-.1f,0}),
            at(many[4],{-.3f,-.8f,0}),at(many[5],{.3f,-.8f,0})};
        CHECK(model_lamps({many.begin(),many.begin()+8},scattered,scattered,{}).empty());   // 3 of 6 holding one
        scattered.pop_back();
        CHECK(model_lamps({many.begin(),many.begin()+8},scattered,scattered,{}).size()==3);   // 3 of 5: the 3 holding none
        CHECK(model_lamps({many.begin(),many.begin()+27},{lamps[0]},{},{}).empty());   // (one lamp: not 3)
        const std::vector<XMFLOAT3> three{at(many[0],flame),at(many[1],flame),at(many[2],flame)};
        CHECK(model_lamps({many.begin(),many.begin()+27},three,three,{}).size()==24);   // 3 lit, 24 dark
        CHECK(model_lamps(many,three,three,{}).empty());                                // 3 lit, 27 dark: too many
        // A house holding a lamp on its wall in three copies: too large to be a lamp's model.
        std::vector<LampModelPiece> houses;
        for(int i=0;i<4;++i) houses.push_back(piece("h_shop",0,float(i)*40,0,1.f,{-10,-10,-6},{10,0,6}));
        std::vector<XMFLOAT3> wall{at(houses[0],{0,-3,6}),at(houses[1],{0,-3,6}),at(houses[2],{0,-3,6})};
        CHECK(model_lamps(houses,wall,wall,{}).empty());
        // A lamp just outside the model's box (more than 0.1 units): not the model's.
        std::vector<XMFLOAT3> beside{at(pieces[0],{0,-.4f,.3f}),at(pieces[1],{0,-.4f,.3f}),at(pieces[2],{0,-.4f,.3f}),at(pieces[3],{0,-.4f,.3f})};
        CHECK(model_lamps(pieces,beside,beside,{}).empty());
    }
    // Camera-relative producers publish directions, rather than world positions. A
    // translated eye must never move them. The 4+8 branch publishes view space as-is.
    {
        using namespace DirectX;
        const auto rotation=XMMatrixRotationRollPitchYaw(.3f,-1.2f,.1f);
        const auto delta=rotation*XMMatrixTranslation(70,-20,13);
        const auto centre=XMVectorSet(.2f,-.1f,-.25f,1);
        const auto corner=centre+XMVectorSet(.04f,.03f,0,0);
        const auto tolerance=XMVectorReplicate(1.e-5f);
        CHECK(XMVector3NearEqual(XMVector3TransformCoord(corner,effect_camera_map(12,false,centre,delta)),corner,tolerance));
        CHECK(XMVector3NearEqual(XMVector3TransformCoord(corner,effect_camera_map(4,false,centre,delta)),
            XMVector3TransformCoord(corner,rotation),tolerance));
        const auto rotated_centre=XMVector3TransformCoord(centre,rotation);
        CHECK(XMVector3NearEqual(XMVector3TransformCoord(corner,effect_camera_map(5,false,centre,delta)),
            rotated_centre+(corner-centre),tolerance));
        const auto q=effect_texture_rotation(rotation);
        const auto batched=centre+XMVector3Rotate(corner-centre,XMQuaternionConjugate(q));
        CHECK(XMVector3NearEqual(XMVector3TransformCoord(batched,effect_camera_map(5,true,centre,delta)),
            rotated_centre+(corner-centre),tolerance));
    }
    // A texture direction rotates with the eye, never with its position. Check the shader's
    // quaternion convention against row-vector matrices and the authored camera-append case.
    {
        using namespace DirectX;
        const auto native=XMMatrixRotationRollPitchYaw(.2f,-.7f,.1f);
        const auto eye=XMMatrixRotationRollPitchYaw(-.3f,1.1f,-.2f);
        const auto delta=XMMatrixInverse(nullptr,native)*eye;
        const auto q=effect_texture_rotation(delta*XMMatrixTranslation(50,-20,7));
        for(const auto offset:{XMVectorSet(.5f,.2f,0,0),XMVectorSet(-.4f,.3f,.1f,0),XMVectorSet(0,0,0,0)}) {
            const auto centre=XMVectorSet(2,-1,-12,1);const auto view_delta=delta*XMMatrixTranslation(.032f,-.01f,.02f);
            const auto adjusted=centre+XMVector3Rotate(offset,XMQuaternionConjugate(q));
            const auto expected=XMVector3TransformCoord(centre,view_delta)+offset;
            CHECK(XMVector3NearEqual(XMVector3TransformCoord(adjusted,view_delta),expected,XMVectorReplicate(1.e-5f)));
        }

        for(const auto normal:{XMVectorSet(1,0,0,0),XMVectorSet(0,1,0,0),XMVectorSet(.2f,.6f,-.4f,0)}) {
            const auto n=XMVector3TransformNormal(normal,native);
            CHECK(XMVector3NearEqual(XMVector3Rotate(n,q),XMVector3TransformNormal(normal,eye),XMVectorReplicate(1.e-5f)));
            const auto authored=XMMatrixRotationRollPitchYaw(-.9f,.3f,.4f);
            const auto native_tail=authored*native;
            CHECK(XMVector3NearEqual(XMVector3Rotate(XMVector3TransformNormal(XMVector3Rotate(n,q),native_tail),q),
                XMVector3TransformNormal(normal,eye*authored*eye),XMVectorReplicate(1.e-5f)));
        }
    }

    SceneStatusCounts status_counts{};
    for(unsigned n=0;n<std::size(scene_status_names);++n) ++status_counts[n];
    CHECK(status_counts.size()==5);
    CHECK(status_counts[unsigned(SceneStatus::InteractionProxy)]==1);
    CHECK(!strcmp(scene_status_names[unsigned(SceneStatus::InteractionProxy)],"interaction-proxy"));
    float counter_vertices[]{0,2.1e-6f,0,0,0,-1, .0014849f,-.0030099998693913f,0,0,0,-1, -.0014849f,-.0030099998693913f,0,0,0,-1};
    CHECK(counter_proxy_vertices(counter_vertices));
    counter_vertices[6] *= 2; CHECK(!counter_proxy_vertices(counter_vertices));
#ifdef XI12_TEST_ACTOR_ANIMATION
    {
        // Sweepstox/Ghebi contract: factor resets at each part, gain carries
        // through model order, including commands whose geometry is hidden.
        const auto put=[](auto &v, size_t offset, auto value) { memcpy(v.data()+offset,&value,sizeof value); };
        const auto addr=[](const auto &v) { return uint32_t(uintptr_t(v.data())); };
        std::vector<uint8_t> raw(0x80), buffer(0x80), texture(0x48), commands(148), following(54);
        put(raw,0x36,addr(commands)); put(raw,0x5e,addr(buffer)); put(texture,0x40,uint32_t(0x12345678));
        put(commands,0,uint16_t(0x8001)); put(commands,2,addr(texture));
        put(commands,18,uint16_t(0x8010)); put(commands,20,uint32_t(0x80602010));
        put(commands,32,uint32_t(1u<<8)); put(commands,36,.375f);
        put(commands,64,uint16_t(0x54)); put(commands,66,uint16_t(1));
        put(commands,98,uint16_t(0x8010)); put(commands,100,uint32_t(0x80503020)); put(commands,116,.75f);
        put(commands,144,uint16_t(0xffff));
        const auto bind=[](void *,uint32_t texture)->uint64_t { return texture; };
        float gain=1.f;
        const auto selected=xi12::scene::resolve_recipes(addr(raw),0,7,bind,nullptr,0,true,0x80808080,gain);
        CHECK(selected.size()==1 && gain==.75f);
        CHECK(selected[0].authored[0]==0x80602010 && selected[0].draw.textures[0]==0x12345678);
        float per_pass; memcpy(&per_pass,&selected[0].authored[4],sizeof per_pass); CHECK(per_pass==.375f);
        gain=1.f;
        CHECK(xi12::scene::resolve_recipes(addr(raw),0,7,bind,nullptr,1u<<1,false,0x80808080,gain).empty());
        CHECK(gain==.75f); // A hidden draw must not swallow later authored state.
        put(following,0,uint16_t(0x8001)); put(following,2,addr(texture));
        put(following,18,uint16_t(0x54)); put(following,20,uint16_t(1)); put(following,52,uint16_t(0xffff));
        put(raw,0x36,addr(following));
        const auto inherited=xi12::scene::resolve_recipes(addr(raw),0,8,bind,nullptr,0,true,0x80808080,gain);
        CHECK(inherited.size()==1 && inherited[0].authored[0]==0x80808080);
        memcpy(&per_pass,&inherited[0].authored[4],sizeof per_pass); CHECK(per_pass==.75f);
        CHECK(inherited[0].draw.mesh==8 && inherited[0].draw.first==0 && inherited[0].draw.count==3);
        OwnedActorAssets actor_assets; actor_assets.parts.resize(2);
        actor_assets.parts[0].recipes=selected;actor_assets.parts[1].recipes=inherited;
        OwnedActorMaterials late;late.ambient=0x00102040;
        const auto passes=owned_actor_passes(actor_assets,late);
        CHECK(passes.size()==2 && passes[0].size()==1 && passes[1].size()==1);
        CHECK(passes[0][0].ambient==0x00060c18 && passes[0][0].factor==0x80602010);
        CHECK(passes[1][0].ambient==0x000c1830 && passes[1][0].factor==0x80808080);
        const auto group=xi12::scene::recipe_group(selected[0].authored[3],selected[0].authored[7],false);
        late.groups[group]=1;CHECK(owned_actor_passes(actor_assets,late)[0].empty());
        late.groups[group]=0;actor_assets.parts[0].authored_groups=1u<<group;
        CHECK(owned_actor_passes(actor_assets,late)[0].empty());
        actor_assets.parts[1].reflective=true;CHECK(owned_actor_passes(actor_assets,late)[1].size()==1);
        actor_assets.parts[0].authored_groups=0;actor_assets.parts[1].authored_groups=1u<<group;
        const auto cold=owned_actor_passes(actor_assets,late);
        CHECK(cold[0].empty() && cold[1].size()==1); // Later garments exclude earlier base parts before any stock draw.
        late.groups[group]=1;const auto warm=owned_actor_passes(actor_assets,late);
        CHECK(cold[0].size()==warm[0].size() && cold[1].size()==warm[1].size());
        {   // Colour-only triangles ("C" list, "SC" strip) get no indices from the game: skipped, draw ranges unchanged.
            std::vector<uint8_t> mixed(18+4+2*10+4+30+12+3*2+24+2*10+2);
            put(mixed,0,uint16_t(0x8001)); put(mixed,2,addr(texture));
            size_t at=18; put(mixed,at,uint16_t(0x43)); put(mixed,at+2,uint16_t(2)); at+=4+2*10;
            put(mixed,at,uint16_t(0x54)); put(mixed,at+2,uint16_t(1)); at+=4+30;
            put(mixed,at,uint16_t(0x4353)); put(mixed,at+2,uint16_t(3)); at+=12+3*2;
            put(mixed,at,uint16_t(0x5453)); put(mixed,at+2,uint16_t(2)); at+=24+2*10;
            put(mixed,at,uint16_t(0xffff)); CHECK(at+2==mixed.size());
            put(raw,0x36,addr(mixed));
            const char *why=nullptr; uint32_t code=0;
            const auto drawn=xi12::scene::resolve_recipes(addr(raw),0,9,bind,nullptr,0,true,0x80808080,gain,false,&why,&code);
            CHECK(drawn.size()==2 && drawn[0].draw.first==0 && drawn[0].draw.count==3 && drawn[0].draw.topology==4);
            CHECK(drawn[1].draw.first==3 && drawn[1].draw.count==4 && drawn[1].draw.topology==5);
            put(mixed,18,uint16_t(0x41));
            CHECK(xi12::scene::resolve_recipes(addr(raw),0,9,bind,nullptr,0,true,0x80808080,gain,false,&why,&code).empty());
            CHECK(code==0x41 && std::string(why)=="unknown triangle record");
            put(raw,0x36,addr(following));
        }
        put(following,0,uint16_t(0x8020));
        CHECK(xi12::scene::resolve_recipes(addr(raw),0,8,bind,nullptr,0,true,0x80808080,gain).empty());
        {   // A texture name the game's folder walk does not find: the game stores null and sets no texture, so the
            // texture bound before carries on (within the part, and from the previous part). Found by name but not
            // in the texture list yet: wait (refuse), as before.
            std::vector<uint8_t> stream(18+34+18+34+2), root(0x50), resource(0x50), manager(0x10), slot(4), named(16);
            memcpy(named.data(),"tim     abcd    ",16);
            put(stream,0,uint16_t(0x8001)); put(stream,2,addr(texture));
            put(stream,18,uint16_t(0x54)); put(stream,20,uint16_t(1));
            put(stream,52,uint16_t(0x8001)); put(stream,54,uint32_t(0)); // resolved by the game to nothing
            put(stream,70,uint16_t(0x54)); put(stream,72,uint16_t(1)); put(stream,104,uint16_t(0xffff));
            put(raw,0x36,addr(stream));
            uint64_t carried=0;
            auto drawn=xi12::scene::resolve_recipes(addr(raw),0,9,bind,nullptr,0,true,0x80808080,gain,false,nullptr,nullptr,&carried);
            CHECK(drawn.size()==2 && drawn[0].draw.textures[0]==0x12345678 && drawn[1].draw.textures[0]==0x12345678 && carried==0x12345678);
            put(stream,0,uint16_t(0x8000)); memcpy(stream.data()+2,named.data(),16); // a name, no folder (raw+0x28 null)
            drawn=xi12::scene::resolve_recipes(addr(raw),0,9,bind,nullptr,0,true,0x80808080,gain,false,nullptr,nullptr,&carried);
            CHECK(drawn.size()==2 && drawn[0].draw.textures[0]==0x12345678); // carried in from the previous part
            uint64_t none=0;
            drawn=xi12::scene::resolve_recipes(addr(raw),0,9,bind,nullptr,0,true,0x80808080,gain,false,nullptr,nullptr,&none);
            CHECK(drawn.size()==2 && drawn[0].draw.textures[0]==0); // nothing bound before: untextured (callers refuse)
            // The name is in the mesh's folder but its texture is not in the list yet: wait.
            put(root,0x24,uint8_t(1)); put(slot,0,addr(resource)); put(root,8,addr(slot));
            put(resource,0x24,uint8_t(32)); memcpy(resource.data()+0x31,named.data(),16);
            std::vector<uint8_t> parent(4); put(parent,0,addr(root)); put(raw,0x28,addr(parent));
            const char *why=nullptr;
            CHECK(xi12::scene::resolve_recipes(addr(raw),addr(manager),9,bind,nullptr,0,true,0x80808080,gain,false,&why,nullptr,&carried).empty());
            CHECK(why && std::string(why)=="texture named by the mesh is not uploaded yet");
            std::vector<uint8_t> object(0x48); put(object,8,addr(resource)); put(object,0x40,uint32_t(0x2468ace0)); put(manager,8,addr(object));
            drawn=xi12::scene::resolve_recipes(addr(raw),addr(manager),9,bind,nullptr,0,true,0x80808080,gain,false,nullptr,nullptr,&carried);
            CHECK(drawn.size()==2 && drawn[0].draw.textures[0]==0x2468ace0 && drawn[1].draw.textures[0]==0x2468ace0);
            put(raw,0x28,uint32_t(0)); put(raw,0x36,addr(following));
        }
    }
    {
        OwnedActorMaterials material;
        CHECK(!material.begin(0,0,1));
        CHECK(material.begin(1,2,1)); CHECK(!material.begin(1,2,1));
        CHECK(!material.current(1,2,1)); // A failed attempt never publishes stale output.
        material.tick=1; material.publications=1;
        CHECK(material.current(1,2,1)); CHECK(!material.current(1,2,2));
        CHECK(material.begin(1,2,2)); CHECK(!material.begin(1,2,2));
        // A new source keeps the last publication for retained views, but it is not current for that source.
        CHECK(material.begin(1,3,2)); CHECK(material.publications==1 && material.tick==UINT64_MAX && !material.current(1,3,2));
        material.tick=2; material.publications=1;
        CHECK(material.begin(4,3,2)); CHECK(!material.current(4,3,2));
        material.tick=2; CHECK(material.current(4,3,2)); material.release(); CHECK(material.publications && !material.current(4,3,2) && !material.begin(0,0,3));
    }
    {
        SceneRegistry scene;scene.schedule_actor_pose=true;scene.actor_scene_ticks=11;
        std::array<uint8_t,0x668> actor{};
        const auto fade=[&](float arrival,float near_camera) {
            memcpy(actor.data()+0x59c,&arrival,sizeof arrival);
            memcpy(actor.data()+0x664,&near_camera,sizeof near_camera);
        };
        fade(1.f,1.f);
        SceneObject o{};o.family=SceneFamily::Actor;o.actor=uintptr_t(actor.data());o.native_ready=true;
        o.view_fade=std::make_unique<ActorViewFadeState>();o.owned_materials=std::make_unique<OwnedActorMaterials>();   // (as touch() makes a character's)
        o.owned_assets_model=o.owned_pose_model=0x200;o.actor_ticks=o.owned_pose_tick=7;
        o.owned_assets_owner=9;o.owned_assets_revision=2;
        o.owned_assets=std::make_shared<OwnedActorAssets>();o.owned_deformation=std::make_shared<OwnedActorDeformation>();
        o.owned_deformation->pose_tick=7;o.owned_deformation->assets_owner=9;o.owned_deformation->assets_revision=2;
        CHECK(o.owned_materials->begin(o.actor,o.owned_assets_model,11));o.owned_materials->tick=11;o.owned_materials->publications=1;
        CHECK(owned_actor_current(scene,o));
        CHECK(owned_actor_alpha(0)==128);
        // A fading body stays ours (drawn the game's offscreen way); its alpha byte follows the game's arithmetic:
        // near fade x1.25 below 0.8, times the arrival fade, capped at 1, x128 truncated, nothing at or below 1e-4.
        const float nan=std::numeric_limits<float>::quiet_NaN(),inf=std::numeric_limits<float>::infinity();
        for(const auto &f:std::array<std::array<float,3>,15>{{
            {1.f,1.f,128},{0.f,1.f,0},{0.5f,1.f,64},{1.f,0.f,0},{1.f,0.5f,80},{0.5f,0.5f,40},
            {0.99999994f,1.f,127},{1.f,0.99999994f,128},{nan,1.f,0},{1.f,inf,128},{1.f,nan,0},
            {1e-4f,1.f,0},{0.79f,1.f,101},{1.f,0.79f,126},{1.f,0.8f,128}}}) {
            fade(f[0],f[1]);
            CHECK(owned_actor_alpha(o.actor)==uint8_t(f[2]));
            CHECK(owned_actor_current(scene,o));
        }
        fade(1.f,1.f);
        o.hidden=true;CHECK(!owned_actor_current(scene,o));o.hidden=false;
        o.empty_interaction=true;CHECK(!owned_actor_current(scene,o));o.empty_interaction=false;
        o.interaction_proxy=true;CHECK(!owned_actor_current(scene,o));o.interaction_proxy=false;
        o.native_ready=false;CHECK(!owned_actor_current(scene,o));o.native_ready=true;
        scene.schedule_actor_pose=false;CHECK(!owned_actor_current(scene,o));scene.schedule_actor_pose=true;
        ++scene.actor_scene_ticks;CHECK(!owned_actor_current(scene,o));--scene.actor_scene_ticks;
        ++o.actor_ticks;CHECK(!owned_actor_current(scene,o));--o.actor_ticks;
        ++o.owned_pose_tick;CHECK(!owned_actor_current(scene,o));--o.owned_pose_tick;
        ++o.owned_pose_model;CHECK(!owned_actor_current(scene,o));--o.owned_pose_model;
        ++o.owned_assets_model;CHECK(!owned_actor_current(scene,o));--o.owned_assets_model;
        ++o.owned_assets_owner;CHECK(!owned_actor_current(scene,o));--o.owned_assets_owner;
        ++o.owned_assets_revision;CHECK(!owned_actor_current(scene,o));--o.owned_assets_revision;
        ++o.owned_deformation->pose_tick;CHECK(!owned_actor_current(scene,o));--o.owned_deformation->pose_tick;
        const auto deformation=o.owned_deformation;o.owned_deformation.reset();CHECK(!owned_actor_current(scene,o));o.owned_deformation=deformation;
        o.actor=0;CHECK(!owned_actor_current(scene,o));o.actor=uintptr_t(actor.data());
        o.family=SceneFamily::Fixed;CHECK(!owned_actor_current(scene,o));o.family=SceneFamily::Actor;
        CHECK(owned_actor_current(scene,o));
        o.owned_pose=std::make_shared<xi12::scene::PoseData>();
        CHECK(owned_actor_eye_visible(scene,o));
        o.native_ready=false;CHECK(owned_actor_eye_visible(scene,o)); // Loaded motion-file wait still shows the body.
        o.native_ready=true;
        const auto loaded_actor=o.actor;
        o.actor=0;CHECK(!owned_actor_eye_visible(scene,o));CHECK(owned_actor_retained(scene,o));
        scene.vr_keep_unloaded_characters=true;CHECK(owned_actor_eye_visible(scene,o));
        o.hidden=true;CHECK(!owned_actor_eye_visible(scene,o));o.hidden=false;
        scene.vr_keep_unloaded_characters=false;o.actor=loaded_actor;
        o.owned_pose_model=0;CHECK(!owned_actor_eye_visible(scene,o)); // Reload cannot show the old copy.
        o.owned_pose_model=o.owned_assets_model;CHECK(owned_actor_eye_visible(scene,o));
        // Merged eye rules must preserve loading limits even when Invisible publication is enabled.
        // Invisible (issue 98): the main view and the eyes draw it once enabled; lighting and shadows never take it.
        const bool current_before=owned_actor_current(scene,o);CHECK(current_before);
        o.hidden=o.invisible=true;
        CHECK(!owned_actor_eye_visible(scene,o));CHECK(!owned_actor_current(scene,o));
        scene.invisible_body=true;CHECK(owned_actor_eye_visible(scene,o));
        CHECK(owned_actor_current(scene,o)==current_before);CHECK(!owned_actor_retained(scene,o));
        o.actor=0;CHECK(!owned_actor_eye_visible(scene,o));o.actor=loaded_actor;
        o.owned_pose_model=0;CHECK(!owned_actor_eye_visible(scene,o));o.owned_pose_model=o.owned_assets_model;
        o.selection_hidden=true;CHECK(!owned_actor_eye_visible(scene,o));CHECK(!owned_actor_current(scene,o));o.selection_hidden=false;
        o.native_hide_known=o.native_hidden=true;CHECK(!owned_actor_eye_visible(scene,o));CHECK(!owned_actor_current(scene,o));
        o.native_hide_known=o.native_hidden=false;o.hidden=o.invisible=false;scene.invisible_body=false;
        OwnedActorView view{31,11,7,11,50};CHECK(view.current(31,7,11));
        CHECK(!view.current(32,7,11));CHECK(!view.current(31,8,11));CHECK(!view.current(31,7,12));
        view.passes=0;CHECK(!view.current(31,7,11));
        for(unsigned ready=0;ready<4;++ready) {
            OwnedActorView left{31,11,7,11,ready&1},right{31,11,7,11,ready&2};
            CHECK(owned_actor_eye_mask(left,right,31,7,11)==ready);
        }
        OwnedActorView left{31,11,7,11,50},right=left;
        ++left.frame;CHECK(owned_actor_eye_mask(left,right,31,7,11)==2);
        --left.frame;++right.material_tick;CHECK(owned_actor_eye_mask(left,right,31,7,11)==1);
        for(unsigned ready=0;ready<4;++ready) {
            OwnedActorBodyLedger ledger;
            CHECK(ledger.require(ready&1,ready&2)==(ready==3));
            CHECK(ledger.candidates==1 && ledger.main_uncovered==!(ready&1) &&
                ledger.eyes_uncovered==bool((ready&1) && !(ready&2)));
        }
        OwnedActorBodyLedger ledger;
        for(unsigned result=0;result<3;++result) {CHECK(ledger.require(true,true));ledger.result(result);}
        CHECK(ledger.candidates==3 && ledger.pose_unavailable==1 && ledger.suppressed==2 && ledger.pose_failed==1);
    }
    OwnedActorAnimation owned_animation;
    CHECK(!owned_animation.evaluate(1));
    std::vector<float> original_pose;
    {
        std::vector<uint8_t> manager(0x40010), actor(0xa00), model(0xc0), rig(0x34+30), clip(0x3a+84), node(0x40), vtable(0x3c), mask(1,128), palette(64);
        const auto addr=[](const auto &v) { return uint32_t(uintptr_t(v.data())); };
        const auto put=[](auto &v, size_t offset, auto value) { memcpy(v.data()+offset,&value,sizeof value); };
        put(manager,8,addr(rig)); put(manager,12,addr(clip));
        put(model,0x0c,addr(manager)+8); put(model,0x14,addr(palette)); put(model,0x1c,addr(mask)); put(model,0x28,addr(node)); put(model,0xbc,-1.f);
        put(rig,0x32,uint16_t(1)); put(rig,0x34+14,1.f);
        put(clip,0x32,uint16_t(1)); put(clip,0x34,uint16_t(2));
        put(clip,0x3a+32,1.f); put(clip,0x3a+48,2.f);
        put(clip,0x3a+72,1.f); put(clip,0x3a+76,1.f); put(clip,0x3a+80,1.f);
        put(vtable,0x38,uint32_t(0x123456)); put(node,0,addr(vtable)); put(node,0x10,1.f); put(node,0x34,addr(manager)+12);
        for (const auto &f : clock_fixtures) {
            put(clip,0x34,int16_t(f.frames)); put(clip,0x36,f.frequency);
            put(node,8,uint8_t(f.mode)); put(node,0xc,f.remaining); put(node,0x10,f.weight);
            put(node,0x14,f.blend_time); put(node,0x18,f.rate); put(node,0x24,f.time); put(node,0x28,f.speed);
            OwnedActorAnimation sample; CHECK(sample.capture(addr(actor),addr(model),addr(manager),0x123456));
            for (const auto &expected : f.expected) {
                CHECK(sample.advance(f.delta));
                CHECK(sample.inputs().nodes[0].state.time==expected[0]);
                CHECK(sample.inputs().nodes[0].state.weight==expected[1]);
            }
        }
        {
            std::vector<uint8_t> next=node;
            put(node,4,addr(next)); put(node,8,uint8_t(2)); put(node,0xc,.25f);
            put(next,4,uint32_t(0)); put(next,8,uint8_t(0)); put(next,0x10,.75f);
            OwnedActorAnimation queue; CHECK(queue.capture(addr(actor),addr(model),addr(manager),0x123456));
            CHECK(queue.advance(.5f) && queue.inputs().nodes.size()==1 && queue.inputs().nodes[0].state.weight==.75f);
            put(node,4,uint32_t(0)); put(node,0xc,.25f); put(model,0x28,uint32_t(0)); put(model,0x64,addr(node));
            OwnedActorAnimation overlay; CHECK(overlay.capture(addr(actor),addr(model),addr(manager),0x123456));
            CHECK(overlay.advance(.5f) && overlay.inputs().nodes.empty());
            put(model,0x64,uint32_t(0)); put(model,0x28,addr(node));
        }
        put(clip,0x34,uint16_t(2)); put(clip,0x36,0.f);
        put(node,8,uint8_t(0)); put(node,0xc,0.f); put(node,0x10,1.f); put(node,0x14,0.f);
        put(node,0x18,0.f); put(node,0x24,0.f); put(node,0x28,0.f);
        put(actor,0x678,4.f); put(actor,0x67c,5.f); put(actor,0x680,6.f);
        put(actor,0x698,1.f); put(actor,0x69c,1.f); put(actor,0x6a0,1.f);
        {   // A capture repeated for the same body takes nothing from the heap: its storage is kept and swapped.
            OwnedActorAnimation steady;
            for (unsigned i=0;i<3;++i) CHECK(steady.capture(addr(actor),addr(model),addr(manager),0x123456));
            const unsigned before=allocations;
            CHECK(steady.capture(addr(actor),addr(model),addr(manager),0x123456) && allocations==before);
        }
        {   // Another clip at a freed one's address: the kept copy goes when the clip's own bytes (from +0x30) change, and
            // stays when only the game's bookkeeping before them does (+0x18 changes in play; code review finding 13).
            OwnedActorAnimation kept; CHECK(kept.capture(addr(actor),addr(model),addr(manager),0x123456));
            const auto first=kept.inputs().nodes[0].clip;
            put(clip,0x18,uint32_t(7));
            CHECK(kept.capture(addr(actor),addr(model),addr(manager),0x123456) && kept.inputs().nodes[0].clip==first);
            put(clip,0x3a+48,3.f);
            CHECK(kept.capture(addr(actor),addr(model),addr(manager),0x123456) && kept.inputs().nodes[0].clip!=first);
            float now; memcpy(&now,kept.inputs().nodes[0].clip->bytes.data()+0x3a+48,sizeof now); CHECK(now==3.f);
            put(clip,0x3a+48,2.f); put(clip,0x18,uint32_t(0));
        }
        CHECK(owned_animation.capture(addr(actor),addr(model),addr(manager),0x123456));
        float sentinel; memcpy(&sentinel,model.data()+0xbc,sizeof sentinel); CHECK(sentinel==-1.f);
        auto pose=owned_animation.evaluate(1); CHECK(pose && pose->matrices.size()==16);
        put(node,0x28,1.f); put(clip,0x36,.5f);
        CHECK(owned_animation.capture(addr(actor),addr(model),addr(manager),0x123456));
        CHECK(!owned_animation.advance(-1.f) && !owned_animation.advance(21.f));
        CHECK(owned_animation.advance(.5f));
        CHECK(owned_animation.inputs().nodes[0].state.time==.125f);
        for(unsigned tick=0;tick<16;++tick) CHECK(owned_animation.advance(.5f));
        CHECK(owned_animation.inputs().nodes[0].state.time==.125f);
        CHECK(owned_animation.inputs().state.position[0]==4.f);
        CHECK(owned_animation.evaluate(1)->matrices==pose->matrices); // constant track, no predicted movement
        put(clip,0x36,0.f); put(node,0x28,0.f);
        original_pose=pose->matrices;
        SceneRegistry snapshots; auto &object=snapshots.touch(SceneFamily::Actor,777,42);
        object.actor=addr(actor); snapshots.actors[addr(actor)]=object.key; snapshots.frame=10;
        auto assets=std::make_shared<OwnedActorAssets>(); auto &part=assets->parts.emplace_back();
        part.vertices=part.mirrors=part.one=part.required_bones=1; part.source.streams[0]={1.f,2.f,3.f,0.f,1.f,0.f};
        xi12::scene::Mesh one_vertex{}; one_vertex.one=1; const uint16_t bones[]{0,0}; uint32_t required=0;
        part.work=xi12::scene::skin_work(one_vertex,bones,nullptr,nullptr,required);
        {
            std::vector<uint8_t> raw(0x80), buffer(0xb0), counts(4), weights(4);
            float source[]{1,2,3,0,1,0};
            put(counts,0,uint16_t(1)); put(raw,0x42,addr(counts)); put(raw,0x48,addr(weights));
            put(buffer,0x58,uint32_t(1)); put(buffer,0x6e,uint32_t(uintptr_t(source)));
            OwnedActorPart copied;
            CHECK(capture_owned_actor_vertices(copied,addr(raw),addr(buffer)));
            CHECK(copied.vertices==1 && copied.mirrors==1 && copied.required_bones==1 && copied.work.size()==1);
            source[0]=9; CHECK(copied.source.streams[0][0]==1);
            put(buffer,0x58,uint32_t(0)); CHECK(!capture_owned_actor_vertices(copied,addr(raw),addr(buffer)));
            CHECK(!capture_owned_actor_assets(addr(model),addr(manager),0,0x80808080)); // No parts is not ready.
            // A mesh of a kind we do not read is refused by the model's own data; a model with no parts yet is not.
            std::vector<uint8_t> part_node(16), odd_mesh(0x40); const char *why=nullptr; bool lasting=true;
            CHECK(!capture_owned_actor_assets(addr(model),addr(manager),0,0x80808080,&why,&lasting) && !lasting);
            put(odd_mesh,0x32,uint8_t(2)); put(manager,16,addr(odd_mesh)); put(part_node,8,addr(manager)+16); put(model,0x20,addr(part_node));
            CHECK(!capture_owned_actor_assets(addr(model),addr(manager),0,0x80808080,&why,&lasting) && lasting);
            put(model,0x20,uint32_t(0)); put(manager,16,uint32_t(0));
        }
        {
            SceneRegistry proxies; std::vector<uint8_t> entity(16); proxies.entity_layout.appearance=4;
            auto &proxy=proxies.touch(SceneFamily::Actor,addr(entity),50);proxy.entity=addr(entity);proxy.actor=addr(actor);
            proxies.actors[addr(actor)]=proxy.key;
            auto mesh=std::make_shared<OwnedActorAssets>();mesh->parts.resize(1);mesh->counter_proxy_mesh=true;
            put(entity,4,uint16_t(51));proxies.actor_assets_snapshot(addr(actor),addr(model),1,1,mesh);CHECK(!proxy.interaction_proxy);
            put(entity,4,uint16_t(50));mesh->counter_proxy_mesh=false;
            proxies.actor_assets_snapshot(addr(actor),addr(model),1,2,mesh);CHECK(!proxy.interaction_proxy);
            mesh->counter_proxy_mesh=true;proxies.actor_assets_snapshot(addr(actor),addr(model),1,3,mesh);CHECK(proxy.interaction_proxy);
        }
        CHECK(snapshots.actor_assets_needed(addr(actor),addr(model),1,1));
        snapshots.actor_assets_snapshot(addr(actor),addr(model),1,1,assets);
        CHECK(!snapshots.actor_assets_needed(addr(actor),addr(model),1,1));
        CHECK(snapshots.actor_assets_needed(addr(actor),addr(model),1,2));
        CHECK(snapshots.actor_assets_needed(addr(actor),addr(model),2,1));
        {   // A model refused for what its own data holds is asked for again after 30 of its ticks, or when it changes.
            const auto registry=std::make_unique<SceneRegistry>(); SceneRegistry &refusals=*registry;   // (too big for the stack)
            auto &refused=refusals.touch(SceneFamily::Actor,778,43);
            refused.actor=addr(actor); refusals.actors[addr(actor)]=refused.key; refused.actor_ticks=100;
            refusals.actor_assets_refused(addr(actor),"not there yet");
            CHECK(refusals.actor_assets_needed(addr(actor),addr(model),0,7));        // a passing refusal: asked again at once
            refusals.actor_assets_refused(addr(actor),"unknown mesh kind",addr(model),0,7);
            CHECK(!refusals.actor_assets_needed(addr(actor),addr(model),0,7));
            CHECK(refusals.actor_assets_needed(addr(actor),addr(model),0,9));        // its parts changed
            CHECK(refusals.actor_assets_needed(addr(actor),addr(model)+4,0,7));      // another model
            CHECK(refusals.actor_assets_needed(addr(actor),addr(model),1,7));        // another owner
            refused.actor_ticks+=29; CHECK(!refusals.actor_assets_needed(addr(actor),addr(model),0,7));
            ++refused.actor_ticks; CHECK(refusals.actor_assets_needed(addr(actor),addr(model),0,7));
            refused.actor_ticks=0; CHECK(refusals.actor_assets_needed(addr(actor),addr(model),0,7));   // (its ticks start anew)
            refusals.actor_assets_refused(addr(actor),"unknown mesh kind",addr(model),0,7);
            refusals.actor_assets_refused(addr(actor),"not there yet");
            CHECK(refusals.actor_assets_needed(addr(actor),addr(model),0,7));        // a passing refusal since: asked at once
        }
        snapshots.actor_pose_snapshot(addr(actor),addr(model),addr(manager),0x123456);
        CHECK(object.owned_pose && object.owned_pose_frame==10);
        CHECK(object.owned_deformation && object.owned_deformation->frame==10 && object.owned_deformation->parts.size()==1);
        const auto first_vertex=object.owned_deformation->parts[0].positions[0];
        {
            auto native=*object.owned_pose;
            const auto same=measure_owned_actor_displacement(*assets,native,native);
            CHECK(same.vertices==1 && same.max==0 && same.rms==0 && same.over_one_cm==0);
            native.matrices[12]+=.02f;
            const auto moved=measure_owned_actor_displacement(*assets,*object.owned_pose,native);
            CHECK(moved.vertices==1 && std::abs(moved.max-.02)<1e-5 && moved.rms==moved.max && moved.over_one_cm==1);
            auto mirrored=*assets;
            mirrored.parts[0].mirrors=2;
            mirrored.parts[0].source.streams[1]=mirrored.parts[0].source.streams[0];
            mirrored.parts[0].work.push_back(mirrored.parts[0].work[0]);
            mirrored.parts[0].work.back()[0] += 24; // Mirrored work addresses follow the first source stream.
            const auto both=measure_owned_actor_displacement(mirrored,*object.owned_pose,native);
            CHECK(both.vertices==2 && both.over_one_cm==2 && std::abs(both.max-.02)<1e-5);
            native.matrices.clear();
            CHECK(!measure_owned_actor_displacement(*assets,*object.owned_pose,native).vertices);
        }
        auto changed_assets=std::make_shared<OwnedActorAssets>(*assets); changed_assets->parts[0].source.streams[0][0]=5.f;
        snapshots.actor_assets_snapshot(addr(actor),addr(model),1,2,changed_assets);
        CHECK(object.owned_deformation->frame==10 && object.owned_deformation->parts[0].positions[0]!=first_vertex);
        const auto first=object.owned_pose->matrices;
        put(actor,0x678,8.f);
        snapshots.actor_pose_snapshot(addr(actor),addr(model),addr(manager),0x123456);
        CHECK(object.owned_pose->matrices==first);
        snapshots.frame=11; snapshots.actor_pose_snapshot(addr(actor),addr(model),addr(manager),0x123456);
        CHECK(object.owned_pose_frame==11 && object.owned_pose->matrices!=first);
        snapshots.frame=12; object.hidden=true;
        snapshots.actor_pose_snapshot(addr(actor),addr(model),addr(manager),0x123456);
        CHECK(object.owned_pose_frame==11); object.hidden=false;
        auto retained=object.owned_pose; snapshots.resource_retired(addr(actor));
        CHECK(!object.actor && object.owned_pose==retained && !object.owned_pose_model);
        CHECK(object.owned_assets==changed_assets && object.owned_assets->parts[0].source.streams[0][1]==2.f);
        object.actor=addr(actor); put(clip,0x3a+48,3.f);
        CHECK(snapshots.actor_assets_needed(addr(actor),addr(model),1,1));
        snapshots.actor_pose_snapshot(addr(actor),addr(model),addr(manager),0x123456);
        CHECK(object.owned_pose_frame==12 && object.owned_pose->matrices!=retained->matrices);
        retained=object.owned_pose; snapshots.resource_retired(addr(actor)); object.actor=addr(actor);
        put(clip,0x3a+48,4.f);
        snapshots.actor_pose_snapshot(addr(actor),addr(model),addr(manager),0x123456);
        CHECK(object.owned_pose_frame==12 && object.owned_pose->matrices!=retained->matrices);
        put(actor,0x678,4.f); put(clip,0x3a+48,2.f);
        const auto retained_inputs=owned_animation.evaluate(1)->matrices;
        put(model,0x1c,uint32_t(0));
        CHECK(!owned_animation.capture(addr(actor),addr(model),addr(manager),0x123456));
        CHECK(owned_animation.evaluate(1)->matrices==retained_inputs);
        put(model,0x1c,addr(mask));
        put(model,0xbc,.5f);
        CHECK(!owned_animation.capture(addr(actor),addr(model),addr(manager),0x123456));
        CHECK(owned_animation.evaluate(1)->matrices==retained_inputs);
        put(model,0xbc,0.f);
        put(manager,12,uint32_t(0));
        CHECK(!owned_animation.capture(addr(actor),addr(model),addr(manager),0x123456));
        CHECK(owned_animation.evaluate(1)->matrices==retained_inputs);
        CHECK(owned_animation.advance(.5f));
        std::vector<uint8_t> replacement_rig=rig; put(replacement_rig,0x34+18,17.f);
        put(manager,8,addr(replacement_rig));
        CHECK(!owned_animation.capture(addr(actor),addr(model),addr(manager),0x123456));
        CHECK(owned_animation.evaluate(1)->matrices==retained_inputs);
        put(manager,8,addr(rig)); put(manager,12,addr(clip));
        CHECK(owned_animation.capture(addr(actor),addr(model),addr(manager),0x123456));

        // Game-update ticks, not renderer frames, own the production snapshot.
        SceneRegistry ticks; ticks.roster_ready=true; ticks.frame=20;
        std::vector<uint8_t> entity(0x300), roster(0x400*4);
        ticks.presence.entries=addr(roster); ticks.presence.limit=0x400; ticks.presence.entity_id=0x78; ticks.presence.actor=0x40;
        ticks.entity_layout.exclusion=0x124; ticks.entity_layout.selection=0x120;
        ticks.entity_layout.invisible=0x128; ticks.entity_layout.position=0x30; ticks.entity_layout.appearance=0x80;
        put(entity,0x74,uint32_t(1)); put(entity,0x78,uint32_t(42)); put(entity,0x40,addr(actor));
        put(roster,4,addr(entity)); put(actor,0,addr(vtable)); put(actor,0x70,addr(entity));
        ticks.actor_tick(addr(actor),addr(model),addr(manager),0x123456);
        CHECK(ticks.objects.size()==1);
        auto &scheduled=ticks.objects.begin()->second;
        CHECK(scheduled.actor_ticks==1 && scheduled.owned_pose_tick==1 && scheduled.owned_pose);
        ticks.actor_assets_snapshot(addr(actor),addr(model),2,1,assets);
        CHECK(scheduled.owned_deformation && scheduled.owned_deformation->pose_tick==1);
        const auto pose1=scheduled.owned_pose;
        put(actor,0x678,9.f);
        ticks.actor_pose_snapshot(addr(actor),addr(model),addr(manager),0x123456,1);
        CHECK(scheduled.owned_pose==pose1); // A second view cannot resample this tick.
        ticks.actor_tick(addr(actor),addr(model),addr(manager),0x123456);
        CHECK(scheduled.actor_ticks==2 && scheduled.owned_pose_tick==2 && scheduled.owned_pose->matrices!=pose1->matrices);
        CHECK(scheduled.owned_deformation->pose_tick==2 && scheduled.owned_deformation->frame==20);
        put(model,0xbc,.5f);
        ticks.actor_tick(addr(actor),addr(model),addr(manager),0x123456);
        CHECK(scheduled.actor_ticks==3 && scheduled.owned_pose_tick==2); // Failed capture is not publication.
        CHECK(ticks.actor_update_ticks==3 && ticks.actor_pose_evaluations==2);
        const auto tick_count=scheduled.actor_ticks;
        put(roster,4,uint32_t(0)); ticks.actor_tick(addr(actor),addr(model),addr(manager),0x123456);
        CHECK(scheduled.actor_ticks==tick_count); // A detached/replaced entity cannot update this record.
        CHECK(std::all_of(palette.begin(),palette.end(),[](uint8_t b){return b==0;})); // No CPU validity/palette writes yet.
        put(roster,4,addr(entity)); put(model,0xbc,0.f); put(clip,0x36,.5f); put(node,0x28,1.f);
        ticks.schedule_actor_pose=true; ticks.in_world=true;
        put(actor,0x6b8,addr(model));
        CHECK(!ticks.actor_inputs_ready(addr(actor),addr(model)));
        ticks.actor_readiness(addr(actor),true); CHECK(ticks.actor_inputs_ready(addr(actor),addr(model)));
        put(actor,0x8a4,uint8_t(1)); CHECK(!ticks.actor_inputs_ready(addr(actor),addr(model))); put(actor,0x8a4,uint8_t(0));
        CHECK(!ticks.actor_inputs_ready(addr(actor),addr(model)+4));
        // Not ready with a different model: our source is released (the same model keeps it: below).
        put(actor,0x6b8,addr(model)+4); ticks.actor_readiness(addr(actor),false); put(actor,0x6b8,addr(model));
        CHECK(!ticks.actor_inputs_ready(addr(actor),addr(model)));
        CHECK(!scheduled.owned_pose_model && !scheduled.owned_assets_model && scheduled.owned_pose && scheduled.owned_assets);
        const auto pending_generation=scheduled.asset_generation;
        ticks.actor_readiness(addr(actor),false); CHECK(scheduled.asset_generation==pending_generation);
        ticks.actor_readiness(addr(actor),true);
        ticks.actor_scene_begin(.5f); ticks.actor_tick(addr(actor),addr(model),addr(manager),0x123456);
        const auto last_native_pose=scheduled.owned_pose;
        put(entity,0x40,uint32_t(0)); ticks.resource_retired(addr(actor));
        const auto retired_generation=scheduled.asset_generation;
        ticks.resource_retired(addr(actor)); CHECK(scheduled.asset_generation==retired_generation); // Two observers, one retirement.
        ticks.actor_scene_end(); CHECK(scheduled.actorless_ticks==0); // Already updated in this native tick.
        ticks.actor_scene_begin(.5f); ticks.actor_scene_end();
        CHECK(scheduled.actorless_ticks==1 && !scheduled.actor && scheduled.owned_pose_tick==scheduled.actor_ticks);
        CHECK(scheduled.owned_animation->inputs().nodes[0].state.time==.125f);
        CHECK(scheduled.owned_animation->inputs().state.position[0]==9.f);
        CHECK(scheduled.owned_deformation && scheduled.owned_deformation->pose_tick==scheduled.actor_ticks);
        put(entity,0x128,uint32_t(64)); ticks.actor_scene_begin(.5f); ticks.actor_scene_end(); CHECK(scheduled.actorless_ticks==1);
        put(entity,0x128,uint32_t(0)); put(entity,0x40,addr(actor)); put(node,0x24,.25f);
        ticks.actor_readiness(addr(actor),true);
        ticks.actor_scene_begin(.5f); ticks.actor_tick(addr(actor),addr(model),addr(manager),0x123456);
        // Rejoin rule: the first native capture replaces the retained visual unblended.
        CHECK(scheduled.rejoin_count==1 && !scheduled.actorless_continuity && !scheduled.pose_cause);
        CHECK(scheduled.owned_pose_tick==scheduled.actor_ticks);
        { OwnedActorAnimation native; CHECK(native.capture(addr(actor),addr(model),addr(manager),0x123456));
          CHECK(native.evaluate(addr(model))->matrices==scheduled.owned_pose->matrices); }
        ticks.resource_retired(addr(actor)); put(entity,0x40,uint32_t(0));
        ticks.actor_scene_begin(.5f); ticks.actor_scene_end();
        put(entity,0x40,addr(actor)); put(model,0xbc,.5f);
        ticks.actor_scene_begin(.5f); ticks.actor_tick(addr(actor),addr(model),addr(manager),0x123456);
        CHECK(scheduled.actorless_continuity && scheduled.owned_pose_tick==scheduled.actor_ticks);
        CHECK(scheduled.owned_deformation && scheduled.owned_deformation->pose_tick==scheduled.actor_ticks);
        put(model,0xbc,0.f);
        // The game keeps the model and waits for a newly requested resource (a weapon-draw or emote motion): our copy
        // stays and moves on our clock, the game's inputs are not ready, and the game's next pose replaces ours.
        ticks.actor_readiness(addr(actor),true);
        ticks.actor_scene_begin(.5f); ticks.actor_tick(addr(actor),addr(model),addr(manager),0x123456);
        ticks.actor_assets_snapshot(addr(actor),addr(model),2,1,assets); ticks.actor_scene_end();
        CHECK(scheduled.owned_pose_model==addr(model) && scheduled.owned_assets_model==addr(model) && !scheduled.actorless_continuity);
        const auto kept_generation=scheduled.asset_generation; const auto kept_ticks=scheduled.actorless_ticks;
        const auto kept_rejoins=scheduled.rejoin_count;
        ticks.actor_readiness(addr(actor),false);
        CHECK(!ticks.actor_inputs_ready(addr(actor),addr(model)) && scheduled.asset_generation==kept_generation);
        CHECK(scheduled.owned_pose_model==addr(model) && scheduled.owned_assets_model==addr(model) &&
              scheduled.owned_assets_owner==2 && scheduled.actorless_continuity);
        // The game still poses the body while it waits and can start a new motion then (Geo-Regen's cast
        // motion in a 66-frame wait), so the pose is taken from the game's motion while the capture succeeds...
        put(node,0x24,.75f);
        ticks.actor_scene_begin(.5f); ticks.actor_tick(addr(actor),addr(model),addr(manager),0x123456); ticks.actor_scene_end();
        CHECK(scheduled.actorless_ticks==kept_ticks && scheduled.owned_pose_tick==scheduled.actor_ticks && scheduled.actorless_continuity);
        CHECK(scheduled.owned_animation->inputs().nodes[0].state.time==.75f && scheduled.rejoin_count==kept_rejoins);
        { OwnedActorAnimation native; CHECK(native.capture(addr(actor),addr(model),addr(manager),0x123456));
          CHECK(native.evaluate(addr(model))->matrices==scheduled.owned_pose->matrices); }
        // ...and when a capture in the wait is refused, our copy goes on from there on our clock.
        put(model,0xbc,.5f);
        ticks.actor_scene_begin(.5f); ticks.actor_tick(addr(actor),addr(model),addr(manager),0x123456); ticks.actor_scene_end();
        put(model,0xbc,0.f);
        CHECK(scheduled.actorless_ticks==kept_ticks+1 && scheduled.owned_pose_tick==scheduled.actor_ticks);
        CHECK(scheduled.owned_animation->inputs().nodes[0].state.time>.75f);
        CHECK(scheduled.owned_deformation && scheduled.owned_deformation->pose_tick==scheduled.actor_ticks &&
              scheduled.owned_deformation->assets_owner==2);
        ticks.actor_readiness(addr(actor),true);
        ticks.actor_scene_begin(.5f); ticks.actor_tick(addr(actor),addr(model),addr(manager),0x123456); ticks.actor_scene_end();
        CHECK(!scheduled.actorless_continuity && scheduled.actorless_ticks==kept_ticks+1 && scheduled.owned_pose_tick==scheduled.actor_ticks);
        CHECK(scheduled.rejoin_count==kept_rejoins+1); // the restart after our clock is measured
        { // The place the game's draw hands its model draw replaces the skeleton element's copy.
          OwnedActorAnimation placed; const float at[3]{1.f,2.f,3.f}, turn[3]{0.f,.5f,0.f};
          CHECK(placed.capture(addr(actor),addr(model),addr(manager),0x123456,nullptr,0,at,turn));
          CHECK(placed.inputs().state.position[0]==1.f && placed.inputs().state.position[2]==3.f && placed.inputs().state.direction[1]==.5f);
          OwnedActorAnimation element; CHECK(element.capture(addr(actor),addr(model),addr(manager),0x123456));
          CHECK(element.inputs().state.position[0]==9.f); }
        { // A body laid on the ground: the game's draw step eases its ground direction (+0x82C) after our update
          // capture, so that capture is current only while the direction it was taken with is still the game's.
          const bool verified=owned_placement_verified; owned_placement_verified=true;
          const float at[3]{1.f,2.f,3.f}, turn[3]{0.f,.5f,0.f};
          CHECK(actor[0x878]==0);
          put(actor,0x82c,0.f); put(actor,0x830,-1.f); put(actor,0x834,0.f); put(actor,0x878,uint8_t(1));
          OwnedActorAnimation laid; CHECK(laid.capture(addr(actor),addr(model),addr(manager),0x123456,nullptr,0,at,turn));
          CHECK(laid.inputs().root && laid.placement_current(addr(actor),at,turn));
          put(actor,0x82c,.1f); put(actor,0x830,-.99f);
          CHECK(!laid.placement_current(addr(actor),at,turn));
          CHECK(laid.capture(addr(actor),addr(model),addr(manager),0x123456,nullptr,0,at,turn) && laid.placement_current(addr(actor),at,turn));
          put(actor,0x878,uint8_t(0)); CHECK(!laid.placement_current(addr(actor),at,turn)); // stood up: no placement matrix
          OwnedActorAnimation standing; CHECK(standing.capture(addr(actor),addr(model),addr(manager),0x123456,nullptr,0,at,turn));
          CHECK(!standing.inputs().root && standing.placement_current(addr(actor),at,turn));
          put(actor,0x82c,0.f); put(actor,0x830,0.f); put(actor,0x834,0.f);
          owned_placement_verified=verified; }
        { OwnedActorAnimation native; CHECK(native.capture(addr(actor),addr(model),addr(manager),0x123456));
          CHECK(native.evaluate(addr(model))->matrices==scheduled.owned_pose->matrices); }
        CHECK(std::all_of(palette.begin(),palette.end(),[](uint8_t b){return b==0;}));
        ticks.clear(); CHECK(ticks.actor_update_ticks==10 && ticks.actor_pose_evaluations==7); // two ticks in the wait, one captured
        OwnedActorAnimation before,after;
        CHECK(before.capture(addr(actor),addr(model),addr(manager),0x123456));
        put(clip,0x3a+48,8.f);
        CHECK(after.capture(addr(actor),addr(model),addr(manager),0x123456));
        const auto first_pose=before.evaluate(1), final_pose=after.evaluate(1);
        CHECK(first_pose->matrices!=final_pose->matrices);
    }
    const auto detached_pose=owned_animation.evaluate(1);
    CHECK(detached_pose && detached_pose->matrices==original_pose);
    owned_animation.clear(); CHECK(!owned_animation.evaluate(1));
    OwnedActorVertices vertices_copy;
    float original_position[3], original_normal[3], owned_position[3], owned_normal[3];
    float mirror_position[3], mirror_normal[3];
    float palette[16]{}; palette[0]=palette[5]=palette[10]=palette[15]=1;
    xi12::scene::Mesh header{}; header.one=1; header.mirrored=1;
    const uint16_t bone_words[]{0,0}; uint32_t required=0;
    auto work=xi12::scene::skin_work(header,bone_words,nullptr,nullptr,required);
    {
        const float source[]{1,2,3,0,1,0}, mirror[]{4,5,6,1,0,0};
        vertices_copy.capture(0,source,6);
        vertices_copy.capture(1,mirror,6);
        write_cpu_skin(original_position,original_normal,source,palette,work.data(),1,0,1,false);
        write_cpu_skin(mirror_position,mirror_normal,mirror,palette,work.data()+1,1,0,1,true);
    }
    write_cpu_skin(owned_position,owned_normal,vertices_copy.streams[0].data(),palette,work.data(),1,0,1,false);
    CHECK(!memcmp(original_position,owned_position,sizeof original_position));
    CHECK(!memcmp(original_normal,owned_normal,sizeof original_normal));
    write_cpu_skin(owned_position,owned_normal,vertices_copy.streams[1].data(),palette,work.data()+1,1,0,1,true);
    CHECK(!memcmp(mirror_position,owned_position,sizeof mirror_position));
    CHECK(!memcmp(mirror_normal,owned_normal,sizeof mirror_normal));
#endif
    // The event flag is a request; native display-off changes at the reader.
    auto vis=scene_actor_visibility(1u<<17,false,true,false);
    CHECK(vis.event_hidden && !vis.base_hidden && !vis.hidden);
    vis=scene_actor_visibility(1u<<17,false,true,true);
    CHECK(vis.event_hidden && vis.hidden);
    vis=scene_actor_visibility(0,false,true,true);
    CHECK(!vis.event_hidden && vis.hidden);
    vis=scene_actor_visibility(0,false,true,false);
    CHECK(!vis.hidden);
    vis=scene_actor_visibility(1u<<14,false,true,false);
    CHECK(vis.base_hidden && !vis.event_hidden && !vis.hidden);
    vis=scene_actor_visibility(1u<<15,false,false,false);
    CHECK(vis.base_hidden && !vis.native_hide_known && vis.hidden);
    vis=scene_actor_visibility(1u<<23,false,true,false);
    CHECK(vis.selection_hidden && vis.hidden);
    {
        // scene_hash's shift-and-multiply form must give plain FNV-1a 64 values.
        uint8_t bytes[257]; uint32_t seed=12345;
        for(auto &b:bytes) {seed=seed*1103515245u+12345u; b=uint8_t(seed>>16);}
        for(size_t n:{size_t(0),size_t(1),size_t(7),size_t(40),size_t(64),size_t(257)}) {
            uint64_t h=14695981039346656037ull; for(size_t i=0;i<n;++i) h=(h^bytes[i])*1099511628211ull;
            CHECK(xi12::native::scene_hash(bytes,n)==h);
        }
    }
    {
        using namespace DirectX;
        SceneViewGrid grid; grid.width=1; grid.height=1; grid.origin_x=grid.origin_z=2; grid.excluded_subarea=0xffffffffu;
        grid.cell_start={0,1}; grid.entries.push_back({0,false});
        grid.objects.resize(1); grid.geometries.resize(1); grid.collisions.push_back({0,0});auto &o=grid.objects[0];
        XMStoreFloat4x4(&o.world,XMMatrixIdentity()); o.inverse=o.world;
        o.min_y=-1; o.max_y=1; o.list=1;
        grid.geometries[0].push_back({{-1,0,-1},{1,0,-1},{0,0,1},{0,1,0}});
        grid.lists.push_back({{0,0,1,0,1}});
        const auto q=scene_view_query(grid,{0,-2,0});
        CHECK(q.hit && q.list==1);
        CHECK(scene_view_admits(grid,q.list,2,true,4,1,100,{0,-2,0},{0,0,0}));
        CHECK(!scene_view_admits(grid,q.list,2,true,3,1,100,{0,-2,0},{0,0,0}));
        CHECK(!scene_view_admits(grid,q.list,3,false,0,1,100,{0,0,0},{0,0,0}));
        CHECK(!scene_view_admits(grid,q.list,2,false,0,1,3,{0,-2,0},{0,0,0}));
        grid.entries[0].no_list=true;
        const auto surface=scene_view_query(grid,{0,-2,0});
        CHECK(surface.hit && !surface.list);
        o.subarea=0xffffffffu;
        CHECK(!scene_view_query(grid,{0,-2,0}).hit);
        {   // An eye that finds no list takes the game's own, else the last one found.
            auto held=std::make_unique<SceneRegistry>(); auto &r=*held; r.view_grid=grid; r.view_grid.entries[0].no_list=false; r.view_grid.objects[0].subarea=0; r.view_grid.lists.push_back({{0,1,0,0,1},0x20});   // (on the heap: main's stack is full)
            r.view_grid.lists[0].source=0x10;
            CHECK(r.camera_list({0,-2,0})==1 && r.view_list_found==0x10);
            r.view_grid.objects[0].subarea=0xffffffffu;   // (now the eye finds nothing)
            r.view_native_list=0x20; CHECK(r.camera_list({0,-2,0})==2 && r.view_lists_missed[0]==1);
            r.view_native_list=0; CHECK(r.camera_list({0,-2,0})==1 && r.view_lists_missed[1]==1);
            r.view_list_found=0x30; CHECK(r.camera_list({0,-2,0})==0 && r.view_lists_missed[2]==1);
        }
        // A zone without camera lists: every query answers "no list" without walking the collision grid.
        o.subarea=0; grid.entries[0].no_list=false; grid.lists.clear();
        const auto none=scene_view_query(grid,{0,-2,0}); CHECK(!none.list && !none.hit);
    }
    {
        using namespace DirectX;
        SceneViewLayout l{}; l.grid=0x60;l.width=0x48;l.height=0x4c;l.origin_x=0x40;l.origin_z=0x44;l.radius_mode=0x80;
        l.object_list=0xa8;l.object_min_y=0xb4;l.object_max_y=0xb8;l.object_subarea=0xbc;
        std::vector<uint8_t> owner(0x100),object(0xc0),object2(0xc0),placement(4*32),geometry(16),cell(24);
        XMFLOAT3 vertices[]{{-1,0,-1},{1,0,-1},{0,0,1}},normals[]{{0,1,0}};
        uint16_t triangles[]{0,1,2,0}; uint32_t list[]{1,uint32_t(uintptr_t(placement.data()+64))};
        uint32_t cells[]{uint32_t(uintptr_t(cell.data()))};
        const auto put=[](void *base,size_t offset,const auto &value){memcpy(static_cast<uint8_t *>(base)+offset,&value,sizeof value);};
        const auto pointer=[&](void *base,size_t offset,const void *value){const auto p=uint32_t(uintptr_t(value));put(base,offset,p);};
        const int32_t one=1;const float two=2,lower=-1,upper=1;const uint32_t excluded=99,head=2,zero=0;
        put(owner.data(),l.width,one);put(owner.data(),l.height,one);put(owner.data(),l.origin_x,two);put(owner.data(),l.origin_z,two);
        put(owner.data(),4,excluded);pointer(owner.data(),l.grid,cells);
        XMFLOAT4X4 identity;XMStoreFloat4x4(&identity,XMMatrixIdentity());put(object.data(),0,identity);put(object.data(),0x40,identity);
        put(object.data(),l.object_min_y,lower);put(object.data(),l.object_max_y,upper);pointer(object.data(),l.object_list,list);
        object2=object;put(object2.data(),l.object_subarea,excluded);
        pointer(geometry.data(),0,vertices);pointer(geometry.data(),4,normals);pointer(geometry.data(),8,triangles);
        const int16_t one_triangle=1;put(geometry.data(),12,one_triangle);
        put(cell.data(),0,head);pointer(cell.data(),4,object.data());pointer(cell.data(),8,geometry.data());
        pointer(cell.data(),12,object2.data());pointer(cell.data(),16,geometry.data());put(cell.data(),20,zero);
        SceneViewGrid copied;
        CHECK(scene_view_snapshot(uintptr_t(owner.data()),l,uintptr_t(placement.data()),4,32,copied));
        CHECK(copied.objects.size()==2 && copied.geometries.size()==1 && copied.collisions.size()==2);
        const auto q=scene_view_query(copied,{0,-2,0}); CHECK(q.hit && q.list==1 && copied.lists[0].source==uintptr_t(list));
        CHECK(scene_view_admits(copied,q.list,2,false,0,1,100,{0,-2,0},{0,0,0}));
        CHECK(!scene_view_admits(copied,q.list,1,false,0,1,100,{0,-2,0},{0,0,0}));
        put(object.data(),l.object_subarea,excluded);CHECK(scene_view_refresh(uintptr_t(owner.data()),l,copied));
        CHECK(!scene_view_query(copied,{0,-2,0}).hit);
        put(object.data(),l.object_subarea,zero);CHECK(scene_view_refresh(uintptr_t(owner.data()),l,copied));
        const uint32_t other_area=100;put(owner.data(),4,other_area);CHECK(!scene_view_refresh(uintptr_t(owner.data()),l,copied));
        CHECK(scene_view_snapshot(uintptr_t(owner.data()),l,uintptr_t(placement.data()),4,32,copied));
        {   // The zone's water map is made only while it is wanted (Water (Trial)): not at a zone's first read without it,
            // at once when it is wanted in the middle of the zone, once, and gone when it no longer is.
            std::vector<uint8_t> wet_owner(0x100),wet_object(0xc0),wet_geometry(16),wet_cell(16);
            uint16_t wet_triangles[]{0x8000,1,2,0x8000};   // (surface type 9: water)
            uint32_t wet_cells[]{uint32_t(uintptr_t(wet_cell.data()))},renderer[8]{};
            put(wet_owner.data(),l.width,one);put(wet_owner.data(),l.height,one);put(wet_owner.data(),4,excluded);pointer(wet_owner.data(),l.grid,wet_cells);
            put(wet_object.data(),0,identity);put(wet_object.data(),0x40,identity);
            pointer(wet_geometry.data(),0,vertices);pointer(wet_geometry.data(),4,normals);pointer(wet_geometry.data(),8,wet_triangles);put(wet_geometry.data(),12,one_triangle);
            put(wet_cell.data(),0,one);pointer(wet_cell.data(),4,wet_object.data());pointer(wet_cell.data(),8,wet_geometry.data());put(wet_cell.data(),12,zero);
            auto held=std::make_unique<SceneRegistry>(); auto &r=*held;   // (on the heap: main's stack is full)
            r.layout.placement_step=1;r.layout.pool_step=16;r.view_requested=true;r.view_layout=l;
            r.view_layout.collision_owner=uint32_t(uintptr_t(wet_owner.data())-uintptr_t(renderer));
            ZoneLight zone{};zone.player=1;zone.renderer=uintptr_t(renderer);
            r.begin(&zone,1);CHECK(r.view_ready && r.view_grid.collisions.size()==1 && r.water_map.empty() && !r.water_read);
            auto made=r.water_generation;
            r.water_wanted=true;r.begin(&zone,2);CHECK(r.view_ready && r.water_read && r.water_map.faces==1 && r.water_generation!=made);
            made=r.water_generation;r.begin(&zone,3);CHECK(r.water_generation==made && r.water_map.faces==1);
            r.water_wanted=false;r.begin(&zone,4);CHECK(r.view_ready && r.water_map.empty() && !r.water_read && r.water_generation!=made);
        }
        l.own_flag=1;l.own_distance=4;l.placement_position=8;
        for(unsigned i=0;i<4;++i) {placement[i*32]=2;const XMFLOAT3 origin{0,0,0};put(placement.data(),i*32+8,origin);}
        SceneRegistry audit;audit.view_requested=audit.view_ready=audit.view_compare=audit.view_has_lists=true;audit.view_layout=l;audit.view_grid=copied;
        audit.layout.placement_active=0;audit.layout.placement_step=32;audit.pools[0]={uintptr_t(placement.data()),4};
        audit.view_native_list=uintptr_t(list);audit.view_native_eye=audit.view_main_eye={0,-2,0};audit.view_main_list=1;
        audit.view_native_drawn.assign(4,0);audit.view_native_fallback.assign(4,0);audit.view_owned_drawn.assign(4,0);audit.view_native_visited.assign(4,0);
        audit.compare_native_instance(uintptr_t(placement.data()+64));CHECK(audit.view_native_visited[2]==1 && audit.view_native_visited[1]==0);
        audit.view_eye_drawn[0].assign(4,0);audit.view_eye_drawn[1].assign(4,0);
        audit.view_distance_scale=1;audit.view_general_distance=100;audit.frame=60;
        SceneObject selected{};selected.admission=SceneryAdmission::Ordinary;selected.view_pool=0;selected.view_index=2;selected.view_origin={0,0,0};
        CHECK(audit.view_admits(selected,1,audit.view_main_eye));selected.view_index=1;CHECK(!audit.view_admits(selected,1,audit.view_main_eye));
        audit.view_has_lists=false;CHECK(audit.view_admits(selected,1,audit.view_main_eye));audit.view_has_lists=true;
        selected.view_own_distance=true;selected.view_distance_squared=3;CHECK(!audit.view_admits(selected,0,audit.view_main_eye));
        // Fixed-list (door/lever) pieces: no camera list (index 1 is not a list member), smaller of own and general limits.
        selected.admission=SceneryAdmission::Fixed;CHECK(!audit.view_admits(selected,1,audit.view_main_eye));
        selected.view_distance_squared=5;CHECK(audit.view_admits(selected,1,audit.view_main_eye));
        selected.view_distance_squared=200;audit.view_general_distance=3;CHECK(!audit.view_admits(selected,1,audit.view_main_eye));
        audit.view_general_distance=100;CHECK(audit.view_admits(selected,1,audit.view_main_eye));
        {   // The sun's cut-outs: the distance rule alone (no camera list) and its limit.
            float limit=0;CHECK(audit.view_admits_distance(selected,audit.view_main_eye,limit) && limit==100);   // fixed: the smaller
            selected.admission=SceneryAdmission::Ordinary;CHECK(!audit.view_admits(selected,1,audit.view_main_eye));   // not in list 1
            CHECK(audit.view_admits_distance(selected,audit.view_main_eye,limit) && limit==200);   // its own, whatever the list
            selected.view_distance_squared=3;CHECK(!audit.view_admits_distance(selected,audit.view_main_eye,limit) && limit==3);
            selected.view_own_distance=false;CHECK(audit.view_admits_distance(selected,audit.view_main_eye,limit) && limit==100);
            selected.view_pool=UINT32_MAX;CHECK(audit.view_admits_distance(selected,audit.view_main_eye,limit) && limit==FLT_MAX);
            selected.view_pool=0;selected.view_own_distance=true;selected.view_distance_squared=200;selected.admission=SceneryAdmission::Fixed;
        }
        selected.view_index=2;CHECK(!audit.selected_for_view(selected,0));audit.record_view_selection(selected,1);
        CHECK(audit.selected_for_view(selected,1) && !audit.selected_for_view(selected,0));
        wchar_t audit_dir[MAX_PATH],audit_file[MAX_PATH];GetTempPathW(MAX_PATH,audit_dir);GetTempFileNameW(audit_dir,L"m1q",0,audit_file);
        audit.view_compare_path=audit_file;audit.compare_view();
        list[1]=uint32_t(uintptr_t(placement.data()+32));audit.frame=120;
        audit.compare_native_draw(uintptr_t(placement.data()+32),true);audit.record_view_selection(selected,0);audit.compare_view();
        std::ifstream captured(audit_file);const std::string rows((std::istreambuf_iterator<char>(captured)),{});
        CHECK(rows.find(",1,1,0,0,\"\",\"\",0,0,0,0,\"\",\"\",0,0,0,0,compared")!=std::string::npos);
        CHECK(rows.find(",1,1,1,1,\"1\",\"2\",1,1,1,1,\"1\",\"2\",1,0,0,0,compared")!=std::string::npos);
        std::vector<uint8_t> second_pool(32);second_pool[0]=2;audit.pools[1]={uintptr_t(second_pool.data()),1};
        audit.view_native_drawn.assign(5,0);audit.view_native_fallback.assign(5,0);audit.view_owned_drawn.assign(5,0);
        SceneObject peer{};peer.view_pool=1;peer.view_index=0;
        audit.compare_native_draw(uintptr_t(second_pool.data()));audit.record_view_selection(peer,0);audit.frame=180;audit.compare_view();
        std::ifstream both_pools(audit_file);const std::string all_rows((std::istreambuf_iterator<char>(both_pools)),{});
        CHECK(all_rows.find(",2,2,1,1,\"1\",\"2\",1,1,0,0,\"\",\"\",0,0,0,0,compared")!=std::string::npos);
        list[1]=uint32_t(uintptr_t(placement.data()+1));SceneViewGrid invalid;
        const char *why=nullptr;
        CHECK(!scene_view_snapshot(uintptr_t(owner.data()),l,uintptr_t(placement.data()),4,32,invalid,&why));
        CHECK(why && std::string(why)=="a camera list outside the placement pool");
    }
    {
        struct Record { uint32_t key, padding; D3DLIGHT8 light; } record{};
        uintptr_t table[]{uintptr_t(&record)}, device=1, cached[]{0,uintptr_t(&record.light)};
        SceneryLayout layout{}; layout.light_record_stride=sizeof(uintptr_t); layout.light_record_bias=-int(sizeof(uintptr_t));
        layout.light_data=offsetof(Record,light); layout.inherited_light_slots=sizeof(uintptr_t);
        SceneryInputLayout input{}; input.device=uintptr_t(&device); input.tint=uintptr_t(&test_tint);
        D3DLIGHT8 out{}; bool active=false; record.key=0x30303030;
        record.light.Type=D3DLIGHT_POINT;
        CHECK(read_scenery_local_light(uintptr_t(table),1,layout,input,out)==LocalLightState::Resolved);
        record.light.Type=D3DLIGHT_DIRECTIONAL; record.light.Direction={0,-1,0};
        CHECK(read_scenery_local_light(uintptr_t(table),1,layout,input,out)==LocalLightState::Directional);
        CHECK(out.Type==D3DLIGHT_DIRECTIONAL && out.Direction.y==-1);
        CHECK(read_inherited_scenery_light(uintptr_t(cached),0,layout,input,out,active) && active && out.Type==D3DLIGHT_DIRECTIONAL);
        record.light.Type=D3DLIGHT_SPOT;
        CHECK(read_scenery_local_light(uintptr_t(table),1,layout,input,out)==LocalLightState::Unsupported);
        CHECK(!read_inherited_scenery_light(uintptr_t(cached),0,layout,input,out,active));
    }
    {
        // A lamp slot holding the lamp pool's default (directional, (0,1,0), black): ours in the flat picture and the
        // eyes, ready, with the light-table key recorded like a resolved lamp's.
        struct Record { uint32_t key, padding; D3DLIGHT8 light; } record{};
        record.key=0x6c5f3031; record.light.Type=D3DLIGHT_DIRECTIONAL; record.light.Direction={0,1,0};
        struct Entry { uint32_t key; uintptr_t record; } table[]{{0x6c5f3031,uintptr_t(&record)}};
        uintptr_t device=1; std::vector<uint8_t> placements(32);
        SceneRegistry lit; lit.layout.placement_step=32; lit.pools[0]={uintptr_t(placements.data()),1};
        lit.local_light_tables[0]=uintptr_t(table); lit.capture_light_keys=true;
        lit.scenery_layout.light_record_stride=sizeof(Entry); lit.scenery_layout.light_record_bias=int(offsetof(Entry,record))-int(sizeof(Entry));
        lit.scenery_layout.light_data=offsetof(Record,light);
        lit.input_layout.device=uintptr_t(&device); lit.input_layout.tint=uintptr_t(&test_tint);
        SceneObject piece{}; piece.local_light_ids[0]=1;
        lit.resolve_lights(piece,uintptr_t(placements.data()));
        CHECK(piece.local_lights_ready && piece.local_light_count==1 && piece.local_lights[0].Type==D3DLIGHT_DIRECTIONAL);
        CHECK(piece.local_light_keys[0]==0x6c5f3031);
        CHECK(piece.eye_local_lights_ready && piece.eye_local_light_count==1 && piece.local_lights[0].Diffuse.r==0);
    }
    {
        using namespace DirectX;
        auto store=[](FXMMATRIX m){XMFLOAT4X4 f;XMStoreFloat4x4(&f,m);D3DMATRIX d;memcpy(&d,&f,sizeof d);return d;};
        auto load=[](const D3DMATRIX &d){XMFLOAT4X4 f;memcpy(&f,&d,sizeof f);return XMLoadFloat4x4(&f);};
        const auto identity=store(XMMatrixIdentity());
        auto world=store(XMMatrixTranslation(0,600,-900));
        const auto left=store(XMMatrixTranslation(.032f,0,0));
        const auto right=store(XMMatrixTranslation(-.032f,0,0));
        D3DMATRIX a{},b{};
        CHECK(sky_card_matrix(identity,world,left,identity,{0,1,0},a));
        CHECK(sky_card_matrix(identity,world,right,identity,{0,1,0},b));
        const auto center=XMVectorSet(0,600,-900,1);
        CHECK(XMVectorGetX(XMVector3Length(XMVectorSubtract(XMVector3TransformCoord(XMVectorZero(),load(a)),XMVector3TransformCoord(center,load(left)))))<.001f);
        const auto normal=XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(0,0,1,0),load(a)));
        const auto toward=XMVector3Normalize(XMVectorSubtract(XMVectorSet(-.032f,0,0,1),center));
        CHECK(XMVectorGetX(XMVector3Dot(normal,toward))>.9999f);
        CHECK(memcmp(&a,&b,sizeof a)!=0);
        const auto projection=store(XMMatrixPerspectiveFovRH(XM_PIDIV2,1,.1f,100000.f));
        for(const auto &eye:{left,right}) {
            CHECK(sky_card_matrix(identity,world,eye,projection,{0,1,0},a));
            const auto c=XMVector4Transform(XMVectorSet(0,0,0,1),load(a));
            CHECK(XMVectorGetZ(c)>0 && XMVectorGetZ(c)<XMVectorGetW(c));
        }
        // Actual high-elevation moon: preserve both eyes inside the far plane.
        world=store(XMMatrixScaling(20,-20,-20)*XMMatrixRotationZ(XM_PIDIV2)*XMMatrixTranslation(0,887.775574f,-147.831726f));
        for(float eye_x:{-.032f,.032f}) {
            const auto eye=store(XMMatrixInverse(nullptr,XMMatrixTranslation(eye_x,0,0)*XMMatrixRotationX(XMConvertToRadians(80.54583f))));
            CHECK(sky_card_matrix(identity,world,eye,projection,{0,1,0},a));
            for(float x:{-2.f,1.9375f}) for(float y:{-2.f,1.9375f}) {
                const auto c=XMVector4Transform(XMVectorSet(x,y,0,1),load(a));
                CHECK(XMVectorGetZ(c)>0 && XMVectorGetZ(c)<XMVectorGetW(c));
                CHECK(std::abs(XMVectorGetX(c))<XMVectorGetW(c) && std::abs(XMVectorGetY(c))<XMVectorGetW(c));
            }
        }
        world=store(XMMatrixTranslation(0,0,-10));CHECK(!sky_card_matrix(identity,world,left,identity,{0,1,0},a));
        world=store(XMMatrixRotationX(XM_PIDIV2)*XMMatrixTranslation(0,0,-900));CHECK(!sky_card_matrix(identity,world,left,identity,{0,1,0},a));
        CHECK(!sky_card_matrix(left,world,left,identity,{0,1,0},a));
    }
    SceneGeometry triangles; const float vertices[]{0,0,0,1,0,0,0,1,0,1,1,0};
    scene_add_triangles(triangles,vertices,12,4,nullptr,false,0,4,true);
    CHECK(triangles.triangles==std::vector<uint32_t>({0,1,2,2,1,3}));
    SceneGeometry invalid; const uint16_t bad[]{0,1,99}; scene_add_triangles(invalid,vertices,12,4,bad,false,0,3,false); CHECK(invalid.triangles.empty());
    CHECK(scenery_pose(1,1)==0); CHECK(scenery_pose(5,.249f)==0); CHECK(scenery_pose(5,.25f)==1);
    CHECK(scenery_pose(5,1)==4); CHECK(scenery_pose(3,.5f)==1); CHECK(scenery_pose(5,.5f)==2);
    CHECK(scenery_pose(0,0)==UINT_MAX); CHECK(scenery_pose(5,NAN)==UINT_MAX); CHECK(scenery_pose(5,INFINITY)==UINT_MAX);
    // (the game's phase past the end of a sway, as measured in La Theine: the last pose; below 0, the first)
    CHECK(scenery_pose(32,1.0019f)==31); CHECK(scenery_pose(5,1.01f)==4); CHECK(scenery_pose(5,-.01f)==0);
    const float lod_distances[]{100,400}; const DirectX::XMFLOAT3 origin{};
    CHECK(scenery_lod(lod_distances,{10,0,0},origin)==2); CHECK(scenery_lod(lod_distances,{10.01f,0,0},origin)==1);
    CHECK(scenery_lod(lod_distances,{20,0,0},origin)==1); CHECK(scenery_lod(lod_distances,{20.01f,0,0},origin)==0);
    CHECK(scenery_lod(lod_distances,{-10,0,0},origin)==2);
    CHECK(scenery_lod(lod_distances,{NAN,0,0},origin)==UINT_MAX);
    {   // Full detail: every band the game would draw becomes the near (most detailed) slot; an unreadable distance stays so.
        SceneRegistry detail; SceneObject piece; piece.lod_distance[0]=100; piece.lod_distance[1]=400; piece.origin={};
        CHECK(detail.lod(piece,{15,0,0})==1 && detail.lod(piece,{30,0,0})==0 && detail.lod(piece,{5,0,0})==2);
        detail.full_detail=true;
        CHECK(detail.lod(piece,{15,0,0})==2 && detail.lod(piece,{30,0,0})==2 && detail.lod(piece,{5,0,0})==2);
        CHECK(detail.lod(piece,{NAN,0,0})==UINT_MAX);
    }
    DirectX::XMFLOAT4X4 clip{}; DirectX::XMStoreFloat4x4(&clip,DirectX::XMMatrixIdentity());
    const CasterBounds box{{-.5f,-.5f,.1f},{.5f,.5f,.9f}};
    CHECK(scenery_visible(box,clip)); CHECK(!scenery_visible({{2,0,0},{3,1,1}},clip));
    CHECK(!scenery_visible({{-.5f,-.5f,-2},{.5f,.5f,-1}},clip));
    CHECK(scenery_visible({{-2,-2,-2},{2,2,2}},clip)); CHECK(scenery_visible({{1,0,0},{2,1,1}},clip));
    DirectX::XMStoreFloat4x4(&clip,DirectX::XMMatrixScaling(-2,.5f,1)); CHECK(scenery_visible(box,clip));
    DirectX::XMStoreFloat4x4(&clip,DirectX::XMMatrixTranslation(3,0,0)); CHECK(!scenery_visible(box,clip));
    CHECK(!scenery_visible({{1,0,0},{-1,1,1}},clip));
    {   // non-finite bounds or clip are never visible (bit test, no CRT call)
        const float nan=std::numeric_limits<float>::quiet_NaN(),inf=std::numeric_limits<float>::infinity();
        DirectX::XMFLOAT4X4 identity; DirectX::XMStoreFloat4x4(&identity,DirectX::XMMatrixIdentity()); CHECK(scenery_visible(box,identity));
        CHECK(!scenery_visible({{nan,-.5f,.1f},{.5f,.5f,.9f}},identity)); CHECK(!scenery_visible({{-.5f,-.5f,.1f},{inf,.5f,.9f}},identity));
        auto broken=identity; broken.m[3][3]=nan; CHECK(!scenery_visible(box,broken));
    }
    DirectX::XMStoreFloat4x4(&clip,DirectX::XMMatrixLookAtRH(DirectX::XMVectorZero(),DirectX::XMVectorSet(0,0,1,0),DirectX::XMVectorSet(0,-1,0,0))*DirectX::XMMatrixPerspectiveFovRH(1,1,.1f,100));
    CHECK(scenery_visible({{-.1f,-.1f,1},{.1f,.1f,2}},clip)); CHECK(!scenery_visible({{-.1f,-.1f,-2},{.1f,.1f,-1}},clip));
    uint32_t entity[24]{}, roster[2]{}, renderer[8]{}; entity[2]=42; roster[0]=uint32_t(uintptr_t(entity));
    SceneRegistry r; r.roster_ready=true; r.presence.entries=uintptr_t(roster); r.presence.limit=2; r.presence.entity_id=8; r.presence.actor=12;
    r.entity_layout={16,20,24,28,40,0}; r.layout.placement_step=1; r.layout.pool_step=16;
    ZoneLight light{}; light.player=1; light.renderer=uintptr_t(renderer);
    r.begin(&light,1); CHECK(r.objects.size()==1); CHECK(r.actor_objects.size()==1 && r.actor_objects.begin()->second==&r.objects.begin()->second); auto generation=r.objects.begin()->second.generation;
    CHECK(r.objects.begin()->second.actor==0); r.finish(); CHECK(r.objects.begin()->second.status==SceneStatus::Unsupported);
    r.objects.begin()->second.empty_interaction=true; r.finish();
    CHECK(r.objects.begin()->second.status==SceneStatus::Empty);
    r.objects.begin()->second.empty_interaction=false; r.finish();
    CHECK(r.objects.begin()->second.status==SceneStatus::Unsupported);
    r.objects.begin()->second.interaction_proxy=true; r.finish();
    CHECK(r.objects.begin()->second.status==SceneStatus::InteractionProxy);
    r.objects.begin()->second.interaction_proxy=false;
    r.begin(&light,2); CHECK(r.objects.begin()->second.generation==generation);
    entity[6]=64; r.begin(&light,3); CHECK(r.objects.begin()->second.invisible && r.objects.begin()->second.hidden); CHECK(r.objects.size()==1);
    entity[6]=0; entity[5]=(1u<<23); r.begin(&light,4); CHECK(r.objects.begin()->second.selection_hidden && !r.objects.begin()->second.invisible);
    entity[5]=1u<<14; r.begin(&light,4); CHECK(r.objects.begin()->second.base_hidden && !r.objects.begin()->second.event_hidden && r.objects.begin()->second.hidden);
    entity[5]=1u<<15; r.begin(&light,4); CHECK(r.objects.begin()->second.base_hidden && !r.objects.begin()->second.event_hidden);
    // The event bit is a request: the actor's hide word (read below) is what the game shows; with no actor it hides nothing.
    entity[5]=1u<<17; r.begin(&light,4); CHECK(!r.objects.begin()->second.base_hidden && r.objects.begin()->second.event_hidden && !r.objects.begin()->second.hidden);
    uint32_t actor[8]{}, vtable[1]{}; actor[0]=uint32_t(uintptr_t(vtable)); entity[3]=uint32_t(uintptr_t(actor)); r.actor_hide={4,4}; actor[1]=4;
    entity[5]=0; r.begin(&light,4); CHECK(r.objects.begin()->second.native_hide_known && r.objects.begin()->second.native_hidden && r.objects.begin()->second.hidden);
    entity[3]=0; r.begin(&light,4); CHECK(!r.objects.begin()->second.native_hide_known && !r.objects.begin()->second.native_hidden && !r.objects.begin()->second.hidden);
    entity[5]=0; auto mesh=std::make_shared<SceneGeometry>(); mesh->positions={{0,0,0},{1,0,0},{0,1,0}}; mesh->triangles={0,1,2};
    const auto k=r.objects.begin()->first; r.actors[123]=k; r.objects[k].actor=123; r.actor_geometry(123,456,mesh,9); r.finish(); CHECK(r.objects[k].geometry==mesh); CHECK(r.objects[k].status==SceneStatus::Stale);
    entity[10]=50; r.actor_interaction_proxy(123); CHECK(r.objects[k].interaction_proxy);
    r.objects[k].interaction_proxy=false; entity[10]=51; r.actor_interaction_proxy(123); CHECK(!r.objects[k].interaction_proxy);
    entity[10]=52; r.actor_interaction_proxy(123); CHECK(!r.objects[k].interaction_proxy); entity[10]=0;
    r.model_visit(123); r.finish(); CHECK(r.objects[k].status==SceneStatus::Current);
    const auto pose=r.objects[k].pose_version, material=r.objects[k].material_version, asset=r.objects[k].asset_generation;
    ++r.objects[k].asset_generation; r.finish(); CHECK(r.objects[k].status==SceneStatus::Stale && r.objects[k].pose_frame==r.frame);
    r.actor_geometry(123,456,std::make_shared<SceneGeometry>(*mesh),12);
    CHECK(r.objects[k].pose_version==pose && r.objects[k].material_version>material && r.objects[k].generation==generation);
    r.resource_retired(123); CHECK(r.actor_objects.at(k)==&r.objects.at(k)); CHECK(!r.objects[k].actor && r.objects[k].asset_generation>asset && r.objects[k].geometry==mesh && r.objects[k].generation==generation);
    r.begin(&light,5); CHECK(r.objects[k].geometry==mesh && r.objects[k].generation==generation);
    // Reset of an unregistered constructor must not follow the actor field.
    roster[0]=0; entity[3]=0xdeadbeef; r.reset_entity(uintptr_t(entity)); CHECK(r.objects.size()==1);
    roster[0]=uint32_t(uintptr_t(entity)); r.reset_entity(uintptr_t(entity)); CHECK(r.objects.empty()); CHECK(r.actor_objects.empty()); CHECK(r.resets==1);
    r.actors[123]=k; // Deliberately stale lookup after reset: callbacks must not resurrect it.
    r.resource_retired(123); r.model_visit(123); r.actor_drawn(123); r.actor_geometry(123,456,mesh,12); CHECK(r.objects.empty());
    entity[3]=0; r.begin(&light,6); CHECK(r.objects.begin()->second.generation!=generation);
    auto appearance=r.objects.begin()->second.asset_generation;
    r.objects.begin()->second.owned_assets=std::make_shared<OwnedActorAssets>();
    entity[10]=77; r.begin(&light,7); CHECK(r.objects.begin()->second.asset_generation>appearance);
    CHECK(!r.objects.begin()->second.owned_assets);
    entity[4]=(1u<<12); r.begin(&light,7); CHECK(r.objects.empty()); // Departed between two gathers of the SAME frame.
    r.begin(&light,8); CHECK(r.objects.empty()); CHECK(r.actor_objects.empty());
    entity[4]=0; r.begin(&light,9); auto epoch=r.epoch; r.begin(nullptr,10); CHECK(r.objects.empty() && r.assets.empty() && r.epoch>epoch); CHECK(r.actor_objects.empty());
    {   // Mounts (the live layout): the animal is its own record while rider and mount point at each other, and after
        // the dismount (both links cleared) until the game deletes it, which clears the entity's slot.
        const auto put=[](auto &v, size_t offset, auto value) { memcpy(v.data()+offset,&value,sizeof value); };
        const auto addr=[](const auto &v) { return uint32_t(uintptr_t(v.data())); };
        std::vector<uint8_t> e(0x200), list(8), rider(0x800), mount(0x800), table(0x400); uint32_t pools[8]{};
        SceneRegistry m; m.roster_ready=true; m.presence.entries=addr(list); m.presence.limit=2; m.presence.entity_id=8; m.presence.actor=0xa0;
        m.entity_layout={0x124,0x120,0x128,4,0xfc,0}; m.layout.placement_step=1; m.layout.pool_step=16; m.mount_link={0xa4,0x768};
        ZoneLight here{}; here.player=1; here.renderer=uintptr_t(pools);
        put(list,0,addr(e)); put(e,8,uint32_t(104)); put(e,0x74,uint32_t(0)); put(e,0xa0,addr(rider)); put(e,0xa4,addr(mount));
        put(rider,0,addr(table)); put(mount,0,addr(table)); // the class table the position getter is read from
        put(rider,0x70,addr(e)); put(mount,0x70,addr(e)); put(rider,0x768,addr(mount)); put(mount,0x768,addr(rider));
        const auto mount_record=[&]() -> const SceneObject * {
            for (const auto &[k,o] : m.objects) if (o.entity_id==(104u|scene_mount_id_bit)) return &o;
            return nullptr;
        };
        m.begin(&here,1); CHECK(m.objects.size()==2); CHECK(mount_record() && mount_record()->actor==addr(mount) && mount_record()->entity==addr(e));
        const auto mounted=mount_record()->generation;
        m.actor_tick(addr(mount),0,0,0); CHECK(mount_record()->actor_ticks==1);
        m.actor_tick(addr(rider),0,0,0); CHECK(mount_record()->actor_ticks==1); // The rider's tick is the rider's.
        m.begin(&here,2); CHECK(mount_record() && mount_record()->generation==mounted);
        // The dismount clears both links; the animal runs off in the slot and the same record follows it.
        put(mount,0x768,uint32_t(0)); put(rider,0x768,uint32_t(0)); m.begin(&here,3);
        CHECK(m.objects.size()==2 && mount_record() && mount_record()->actor==addr(mount) && mount_record()->generation==mounted);
        m.actor_tick(addr(mount),0,0,0); CHECK(mount_record()->actor_ticks==2);
        // One link only (the game clears both in one step, never across a frame) is no mount of this rider.
        put(mount,0x768,addr(rider)); m.begin(&here,4); CHECK(m.objects.size()==1 && !mount_record());
        put(mount,0x768,uint32_t(0)); put(rider,0x768,addr(mount)); m.begin(&here,5); CHECK(!mount_record());
        // The game deletes the animal and clears the slot: retired, and its updates are no one's.
        put(rider,0x768,uint32_t(0)); put(e,0xa4,uint32_t(0)); m.begin(&here,6); CHECK(m.objects.size()==1 && !mount_record());
        m.actor_tick(addr(mount),0,0,0); CHECK(m.objects.size()==1);
        put(e,0xa4,addr(mount)); put(rider,0x768,addr(mount)); put(mount,0x768,addr(rider));
        put(mount,0x70,uint32_t(0)); m.begin(&here,7); CHECK(!mount_record()); // Not this entity's.
        put(mount,0x70,addr(e)); m.begin(&here,8); CHECK(mount_record() && mount_record()->generation!=mounted); // A new mounting.
        m.reset_entity(addr(e)); CHECK(m.objects.empty()); // The entity's reset takes its mount too.
        m.mount_link={}; m.begin(&here,9); CHECK(m.objects.size()==1 && !mount_record()); // Unresolved: mounts stay the game's.
    }
    uint8_t placement[96]{}; placement[0]=2; auto *world=reinterpret_cast<DirectX::XMFLOAT4X4 *>(placement+16); world->_11=std::numeric_limits<float>::quiet_NaN();
    renderer[0]=1; renderer[1]=1; renderer[2]=uint32_t(uintptr_t(placement));
    SceneRegistry invalid_world; invalid_world.layout.placement_step=96; invalid_world.layout.pool_step=16; invalid_world.layout.pool_count=4; invalid_world.layout.pool_data=8; invalid_world.layout.placement_world=16;
    invalid_world.begin(&light,1); CHECK(invalid_world.objects.size()==1); CHECK(invalid_world.objects.begin()->second.status==SceneStatus::Unsupported && !invalid_world.objects.begin()->second.transform_frame);
    // Dormant loaded placements retain residency, without becoming visible through the owned path.
    invalid_world.layout.placement_lod=8;
    world->_11=world->_22=world->_33=world->_44=1; placement[0]=0;
    invalid_world.begin(&light,2); CHECK(invalid_world.objects.size()==1 && invalid_world.objects.begin()->second.hidden);
    CHECK(invalid_world.objects.begin()->second.admission==SceneryAdmission::Dormant);
    const auto dormant_generation=invalid_world.objects.begin()->second.generation;
    placement[0]=2; invalid_world.begin(&light,3);
    CHECK(!invalid_world.objects.begin()->second.hidden && invalid_world.objects.begin()->second.generation==dormant_generation);
    CHECK(invalid_world.objects.begin()->second.admission==SceneryAdmission::Ordinary);
    invalid_world.view_requested=invalid_world.view_compare=true;invalid_world.begin(&light,4);
    CHECK(invalid_world.view_native_drawn.size()==1);invalid_world.view_native_drawn[0]=1;invalid_world.view_owned_selection_visits=1;
    invalid_world.begin(&light,4);CHECK(invalid_world.view_native_drawn[0]==1 && invalid_world.view_owned_selection_visits==1);
    invalid_world.begin(&light,5);CHECK(invalid_world.view_native_drawn[0]==0 && invalid_world.view_owned_selection_visits==0);
    invalid_world.view_requested=invalid_world.view_compare=false;
    auto &fixed_transition=invalid_world.touch(SceneFamily::Fixed,uintptr_t(placement));
    CHECK(invalid_world.objects.size()==1 && fixed_transition.family==SceneFamily::Fixed && fixed_transition.generation==dormant_generation);
    auto &wind_transition=invalid_world.touch(SceneFamily::Wind,uintptr_t(placement));
    CHECK(invalid_world.objects.size()==1 && wind_transition.family==SceneFamily::Wind && wind_transition.generation==dormant_generation);
#ifdef XI12_TEST_ACTOR_ANIMATION
    {   // Cloth step, cases ported from Vana Client's cloth.rs tests (MIT).
        using namespace xi12::scene;
        const float identity[16]{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        ClothSpec spec; spec.one=2; spec.pins_one=1; spec.group1=1; spec.k[0]=spec.k[1]=.5f; spec.damping=.9f; spec.gravity=.1f;
        spec.edges={{0x8000,1,1.f}}; spec.source={0,0,0, 2,0,0}; spec.bones={0,0,0,0}; spec.required_bones=1;
        ClothFrame frame; frame.matrices=identity; frame.bones=1;
        ClothState state; cloth_step(spec,state,frame);
        CHECK(!state.reset && state.particles[1].cur[0]==2.f && state.particles[1].prev[0]==2.f); // first step snaps to the skin
        cloth_step(spec,state,frame);
        // Gravity 0.01 down, then four passes at k 0.5 halve the stretch each time: 1 + 1/16 along the edge.
        const auto &free=state.particles[1];
        CHECK(std::abs(std::sqrt(free.cur[0]*free.cur[0]+free.cur[1]*free.cur[1]+free.cur[2]*free.cur[2])-1.0625f)<1e-3f);
        CHECK(state.particles[0].cur[0]==0.f && state.particles[0].cur[1]==0.f); // the pinned end follows the skin
        // Wind: last step's normal plus the direction; against the wind, the difference.
        ClothSpec loose; loose.one=2; loose.pins_one=1; loose.damping=.9f; loose.gravity=.1f; loose.source={0,0,0, 0,0,0}; loose.bones={0,0,0,0}; loose.required_bones=1;
        ClothState gust; cloth_step(loose,gust,frame); // snap: normals default to +y
        frame.wind=true; frame.wind_dir[0]=-1; frame.wind_strength=.02f;
        cloth_step(loose,gust,frame);
        CHECK(std::abs(gust.particles[1].cur[0]+.002f)<1e-6f && std::abs(gust.particles[1].cur[1]-.012f)<1e-6f);
        ClothState against; cloth_step(loose,against,ClothFrame{identity,1}); against.particles[1].normal[0]=1; against.particles[1].normal[1]=0;
        cloth_step(loose,against,frame);
        CHECK(std::abs(against.particles[1].cur[0]+.004f)<1e-6f && std::abs(against.particles[1].cur[1]-.01f)<1e-6f);
        // The actor's move carries free particles by 0.75 - inertia (and their history by 0.75).
        ClothSpec carried=loose; carried.gravity=0; carried.damping=0; carried.inertia=.25f;
        ClothState moving; ClothFrame move{identity,1}; cloth_step(carried,moving,move); move.moved[0]=4;
        cloth_step(carried,moving,move); CHECK(moving.particles[1].cur[0]==2.f && moving.particles[1].prev[0]==2.f);
        // Normals: (0,1,0) plus cross(p2 - p0, p1 - p0) of every triangle, normalised.
        ClothSpec sheet; sheet.one=3; sheet.pins_one=3; sheet.source={0,0,0, 1,0,0, 0,0,1}; sheet.bones={0,0,0,0,0,0}; sheet.required_bones=1; sheet.triangles={{0,1,2}};
        ClothState flat; cloth_step(sheet,flat,ClothFrame{identity,1});
        for(const auto &q:flat.particles) CHECK(q.normal[0]==0.f && q.normal[1]==1.f && q.normal[2]==0.f);
        // A sphere pushes a free edge end out to its radius.
        ClothSpec ball; ball.one=2; ball.pins_one=1; ball.group1=1; ball.k[0]=ball.k[1]=0; ball.edges={{1,0x8000,1.f}}; // owned by the sphere its first (free) particle is near
        ball.source={0,3,0, 0,.5f,0}; ball.bones={0,0,0,0}; ball.required_bones=1; ball.spheres={0};
        ClothSphere sphere; sphere.bone=0; sphere.radius=1;
        ClothFrame hit{identity,1,&sphere,1}; ClothState pushed; cloth_step(ball,pushed,hit); cloth_step(ball,pushed,hit);
        CHECK(std::abs(pushed.particles[1].cur[1]-1.f)<1e-5f && pushed.particles[0].cur[1]==3.f);
        // Too few bones for the mesh: nothing is written.
        ClothState refused; ClothFrame none{identity,0}; cloth_step(spec,refused,none); CHECK(refused.reset && refused.particles.empty());
    }
    {   // Motion slots as the game's MotionQueue_UpdateAllChannels samples them: base slot 4 like 0..3, blend slots
        // 5 and 6 mixed in by the slot weight, and nodes that sample nothing.
        using namespace xi12::scene;
        RigData rig{3, Bytes(90)};
        const auto put = [&](unsigned bone, unsigned at, float v) { memcpy(rig.bind.data() + bone * 30 + at, &v, 4); };
        for (unsigned b = 0; b < 3; ++b) { put(b, 14, 1); rig.bind[b * 30] = uint8_t(b ? b - 1 : 0); if (b) put(b, 22, 1); }
        // A one-track clip of constants: bone, rotation (x, y, z, w), translation, scale.
        const auto clip = [](uint32_t bone, std::array<float, 4> q, std::array<float, 3> tr) {
            auto c = std::make_shared<ClipData>(); c->id = bone * 1000 + uint64_t(q[0] * 100); c->bytes.assign(0x3a + 84, 0);
            const uint16_t tracks = 1, frames = 4; const float frequency = 1;
            memcpy(c->bytes.data() + 0x32, &tracks, 2); memcpy(c->bytes.data() + 0x34, &frames, 2); memcpy(c->bytes.data() + 0x36, &frequency, 4);
            auto *k = c->bytes.data() + 0x3a; memcpy(k, &bone, 4);
            for (int i = 0; i < 4; ++i) memcpy(k + 20 + i * 4, &q[i], 4);
            for (int i = 0; i < 3; ++i) memcpy(k + 48 + i * 4, &tr[i], 4);
            const float one = 1; for (int i = 0; i < 3; ++i) memcpy(k + 72 + i * 4, &one, 4);
            return std::shared_ptr<const ClipData>(c);
        };
        const auto node = [](uint32_t layer, float weight, float amount, std::shared_ptr<const ClipData> c, float next = 0) {
            MotionInput m{}; m.state.layer = layer; m.state.weight = weight; m.state.amount = amount; m.state.next = next; m.clip = std::move(c); return m;
        };
        AnimationData base; for (auto &s : base.state.scale) s = 1; base.state.bones = 3; base.mask.assign(3, 128);
        const auto pose = [&](std::vector<MotionInput> nodes) { auto in = base; in.nodes = std::move(nodes); return animate(1, rig, in)->matrices; };
        const auto same = [](const std::vector<float> &a, const std::vector<float> &b, double limit) {
            double d = 0; for (size_t i = 0; i < a.size(); ++i) d = (std::max)(d, double(std::abs(a[i] - b[i]))); return a.size() == b.size() && d < limit;
        };
        const float s = std::sqrt(.5f);
        const auto turn = clip(2, {0, s, 0, s}, {0, .5f, 0});
        // Base slot 4 is sampled (slot 0..4 are the base slots).
        CHECK(same(pose({node(4, 1, 1, turn)}), pose({node(0, 1, 1, turn)}), 1e-7));
        CHECK(!same(pose({node(4, 1, 1, turn)}), pose({}), 1e-3));
        // Blend slot 5: its first node samples at full weight; the slot mixes in by amount x weight folded over its
        // nodes (0.4 x 0.5 = 0.2), rotation sign-corrected and unnormalised, translation linear.
        const std::array<float, 4> qa{0, 0, 0, 1}, qb{s, 0, 0, s};
        const auto a = clip(1, qa, {0, 1, 0}), b = clip(1, qb, {0, 2, 0});
        const float w = .2f, inv = float(1.0 - double(w));
        std::array<float, 4> mixed; for (int i = 0; i < 4; ++i) mixed[i] = float(double(inv) * qa[i] + double(w) * qb[i]);
        const float ty = float(2.0 * w + 1.0 * (1.0 - w));
        CHECK(same(pose({node(0, 1, 1, a), node(5, .5f, .4f, b)}), pose({node(0, 1, 1, clip(1, mixed, {0, ty, 0}))}), 1e-6));
        // A blend slot whose weight folds to 0 leaves the base pose.
        CHECK(same(pose({node(0, 1, 1, a), node(5, 1, 0, b)}), pose({node(0, 1, 1, a)}), 1e-7));
        // A node that samples nothing (no clip): nothing of it reaches the pose, but a following full-weight node
        // still hides the one before it (the game samples a node only when the next one's weight is not 1).
        CHECK(same(pose({node(0, 1, 1, a), node(0, .5f, 1, nullptr)}), pose({node(0, 1, 1, a)}), 1e-7));
        CHECK(same(pose({node(0, 1, 1, a, 1), node(0, 1, 1, nullptr)}), pose({}), 1e-7));
        // The reader: a node whose sample method is the base class's `ret 10h` is visited with no motion; any other
        // unknown method is refused.
        static uint8_t empty_method[3]{0xc2, 0x10, 0x00}, other_method[3]{0xc3, 0x90, 0x90};
        static uint32_t empty_table[16]{}, other_table[16]{};
        empty_table[0x38 / 4] = uint32_t(reinterpret_cast<uintptr_t>(empty_method));
        other_table[0x38 / 4] = uint32_t(reinterpret_cast<uintptr_t>(other_method));
        static uint32_t blend_node[0x80 / 4]{}, model[0xc0 / 4]{};
        blend_node[0] = uint32_t(reinterpret_cast<uintptr_t>(empty_table)); blend_node[0x34 / 4] = 77;
        float half = .5f; memcpy(&blend_node[0x10 / 4], &half, 4);
        model[(0x28 + 2 * 20) / 4] = uint32_t(reinterpret_cast<uintptr_t>(blend_node));
        unsigned visits = 0; uint32_t seen_handle = 1, seen_layer = 9; float seen_weight = 0;
        animation_input::motions(0x12345678, uint32_t(reinterpret_cast<uintptr_t>(model)), [&](uint32_t, uint32_t handle, Motion m) {
            ++visits; seen_handle = handle; seen_layer = m.layer; seen_weight = m.weight; });
        CHECK(visits == 1 && seen_handle == 0 && seen_layer == 2 && seen_weight == .5f);
        blend_node[0] = uint32_t(reinterpret_cast<uintptr_t>(other_table));
        bool refused = false;
        try { animation_input::motions(0x12345678, uint32_t(reinterpret_cast<uintptr_t>(model)), [&](uint32_t, uint32_t, Motion) {}); }
        catch (const std::runtime_error &) { refused = true; }
        CHECK(refused);
    }
    {   // Head-look replay: the eased point a pose stores, replayed with no further easing, gives that same pose.
        // Our capture relies on this: the game stores the eased point in the same step that poses the body.
        using namespace xi12::scene;
        RigData rig{3, Bytes(90)};
        const auto put = [&](unsigned bone, unsigned at, float v) { memcpy(rig.bind.data() + bone * 30 + at, &v, 4); };
        for (unsigned b = 0; b < 3; ++b) { put(b, 14, 1); rig.bind[b * 30] = uint8_t(b ? b - 1 : 0); if (b) put(b, 22, 1); }
        AnimationData in; in.state = {}; for (auto &s : in.state.scale) s = 1;
        in.state.bones = 3; in.mask.assign(3, 128);
        auto &look = in.look; look.active = true; look.weight = .6f; look.steps = 2;
        look.bone[0] = 1; look.bone[1] = 2; look.bone[2] = 2;
        const float offset4[3]{0, 0, .2f}; memcpy(look.offset[1], offset4, sizeof offset4);
        const float limits[3]{.6f, .4f, 1}; memcpy(look.limits[0], limits, sizeof limits); memcpy(look.limits[1], limits, sizeof limits);
        const float target[3]{2, 1.5f, 1}, eased[3]{0, 1, 3}; memcpy(look.target, target, 12); memcpy(look.eased, eased, 12);
        float stored[3]{};
        const auto first = animate(1, rig, in, stored);
        AnimationData still = in; still.look.active = false;
        const auto plain = animate(1, rig, still);
        AnimationData replay = in; memcpy(replay.look.eased, stored, 12); replay.look.steps = 0;
        float again[3]{};
        const auto second = animate(1, rig, replay, again);
        double turned = 0, replayed = 0, point = 0;
        for (size_t i = 0; i < first->matrices.size(); ++i) {
            turned = (std::max)(turned, double(std::abs(first->matrices[i] - plain->matrices[i])));
            replayed = (std::max)(replayed, double(std::abs(first->matrices[i] - second->matrices[i])));
        }
        for (int c = 0; c < 3; ++c) point = (std::max)(point, double(std::abs(stored[c] - again[c])));
        CHECK(turned > 1e-2 && replayed < 1e-5 && point < 1e-5);
        // A held weapon: the carry bone (2) takes the grip's (1) matrix and its child (3) follows it.
        RigData arm{4, Bytes(120)};
        const auto at = [&](unsigned bone, unsigned offset, float v) { memcpy(arm.bind.data() + bone * 30 + offset, &v, 4); };
        for (unsigned b = 0; b < 4; ++b) at(b, 14, 1);
        arm.bind[30] = 0; at(1, 22, 1); arm.bind[60] = 0; at(2, 18, 2); arm.bind[90] = 2; at(3, 22, .5f);
        AnimationData hold; hold.state = {}; for (auto &s : hold.state.scale) s = 1; hold.state.bones = 4; hold.mask.assign(4, 128);
        const auto loose = animate(2, arm, hold);
        hold.carry[1] = {true, 1, 2};
        const auto held = animate(2, arm, hold);
        const auto position = [](const PoseData &p, unsigned b) { return std::array<float, 3>{p.matrices[b*16+12], p.matrices[b*16+13], p.matrices[b*16+14]}; };
        CHECK((position(*loose, 2) == std::array<float, 3>{2, 0, 0}) && (position(*loose, 3) == std::array<float, 3>{2, .5f, 0}));
        CHECK((position(*held, 2) == std::array<float, 3>{0, 1, 0}) && (position(*held, 3) == std::array<float, 3>{0, 1.5f, 0}));
        CHECK(std::equal(held->matrices.begin() + 16, held->matrices.begin() + 32, held->matrices.begin() + 32));
        // Two easing steps move the stored point towards the target and keep its distance from point 3.
        CHECK(stored[0] > 0 && std::abs(std::sqrt(stored[0]*stored[0] + (stored[1]-1)*(stored[1]-1) + stored[2]*stored[2]) - 3.f) < 1e-4f);
    }
    {   // Body placement. Laid on flat ground a body stands as the plain body does; on a slope its up row is the
        // ground's, square to its other rows, and scale and position apply as for the plain body.
        using namespace xi12::scene;
        Animation body{}; body.scale[0] = 1.1f; body.scale[1] = .9f; body.scale[2] = 1.2f; body.direction[1] = .7f;
        body.position[0] = 3; body.position[1] = -2; body.position[2] = 5;
        const float flat[3]{0, -1, 0};
        const auto laid = animation_ground_root(body, flat), standing = animation_body_root(body);
        double most = 0;
        for (int i = 0; i < 16; ++i) most = (std::max)(most, double(std::abs(laid[i] - standing[i])));
        CHECK(most < 1e-6);
        float slope[3]{.2f, -.97f, .1f};
        const float length = std::sqrt(slope[0]*slope[0] + slope[1]*slope[1] + slope[2]*slope[2]);
        for (auto &c : slope) c /= length;
        const auto tilted = animation_ground_root(body, slope);
        const auto row = [&](int r) { return std::array<double, 3>{tilted[r*4] / body.scale[r], tilted[r*4+1] / body.scale[r], tilted[r*4+2] / body.scale[r]}; };
        const auto dot = [](const std::array<double, 3> &a, const std::array<double, 3> &b) { return a[0]*b[0] + a[1]*b[1] + a[2]*b[2]; };
        CHECK(std::abs(row(1)[0] + slope[0]) < 1e-6 && std::abs(row(1)[1] + slope[1]) < 1e-6 && std::abs(row(1)[2] + slope[2]) < 1e-6);
        CHECK(std::abs(dot(row(0), row(1))) < 1e-6 && std::abs(dot(row(0), row(2))) < 1e-6 && std::abs(dot(row(1), row(2))) < 1e-6);
        CHECK(std::abs(dot(row(0), row(0)) - 1) < 1e-6 && std::abs(dot(row(2), row(2)) - 1) < 1e-6);
        CHECK(tilted[12] == 3 && tilted[13] == -2 && tilted[14] == 5 && tilted[15] == 1 && tilted[3] == 0 && tilted[7] == 0 && tilted[11] == 0);
        // The game's choice of placement, on a stand-in actor and entity.
        std::vector<uint8_t> actor(0x900), entity(0x200);
        const auto a = uint32_t(reinterpret_cast<uintptr_t>(actor.data())), e = uint32_t(reinterpret_cast<uintptr_t>(entity.data()));
        memcpy(actor.data() + 0x70, &e, 4); memcpy(actor.data() + 0x82c, slope, 12);
        const auto status = [&](uint32_t v) { memcpy(entity.data() + 0x170, &v, 4); };
        CHECK(!animation_input::body_placement(a, body, true));
        status(2); CHECK(animation_input::body_placement(a, body, true) == tilted);
        status(3); CHECK(animation_input::body_placement(a, body, true) == tilted);
        const uint32_t upright = 1u << 20; memcpy(entity.data() + 0x120, &upright, 4);
        CHECK(!animation_input::body_placement(a, body, true));
        memset(entity.data() + 0x120, 0, 4); status(0);
        actor[0x878] = 3; CHECK(!animation_input::body_placement(a, body, true));
        actor[0x878] = 0xff; CHECK(!animation_input::body_placement(a, body, true));
        actor[0x878] = 1; CHECK(animation_input::body_placement(a, body, true) == tilted);
        bool refused = false;
        try { animation_input::body_placement(a, body, false); } catch (const std::runtime_error &) { refused = true; }
        CHECK(refused);
        actor[0x878] = 0;
        std::array<float, 16> scripted{}; for (int i = 0; i < 16; ++i) scripted[i] = float(i) * .5f;
        const auto held = uint32_t(reinterpret_cast<uintptr_t>(scripted.data())); memcpy(actor.data() + 0x5f8, &held, 4);
        CHECK(animation_input::body_placement(a, body, true) == scripted);
        // The placement replaces the body-state root of the whole pose.
        RigData one{1, Bytes(30)}; float unit = 1; memcpy(one.bind.data() + 14, &unit, 4);
        AnimationData in; in.state = body; in.state.bones = 1; in.mask.assign(1, 128); in.root = tilted;
        const auto pose = animate(3, one, in);
        CHECK(pose && std::equal(tilted.begin(), tilted.end(), pose->matrices.begin()));
    }
#endif
    {
        // Change-driven snapshot (R2): between full passes only door/lift parts, marker-toggled pieces and transports
        // are re-read; a run of the game's state pass (zone or interior load) re-reads every placement.
        uint32_t scene[16]{}; uint8_t places[2*96]{}; uint32_t part_record[3]{};
        ZoneLight zone{}; zone.player=1; zone.renderer=uintptr_t(scene);
        SceneRegistry r2; r2.layout.placement_step=96; r2.layout.pool_step=16; r2.layout.pool_count=4; r2.layout.pool_data=8;
        r2.layout.placement_world=16; r2.layout.placement_lod=8;
        r2.layout.fixed.records=36; r2.layout.fixed.count=40; r2.layout.fixed.record_step=12; r2.layout.fixed.placements=0; r2.layout.fixed.placement_count=8;
        r2.state_pass={80,84,999}; r2.incremental=true;
        scene[0]=1; scene[1]=2; scene[2]=uint32_t(uintptr_t(places)); scene[9]=uint32_t(uintptr_t(part_record)); scene[10]=1;
        part_record[0]=uint32_t(uintptr_t(places+96)); part_record[2]=1;
        const auto place=[&](unsigned i,float x){DirectX::XMStoreFloat4x4(reinterpret_cast<DirectX::XMFLOAT4X4 *>(places+i*96+16),DirectX::XMMatrixTranslation(x,0,0));};
        const auto object=[&](unsigned i){return r2.placement_object(uintptr_t(places+i*96));};
        places[0]=2; place(0,1); place(1,2);   // an ordinary piece and a door part (state 0, on the fixed list)
        r2.begin(&zone,1); CHECK(r2.full_passes==1 && r2.objects.size()==2);
        CHECK(object(0) && object(0)->family==SceneFamily::Scenery && !object(0)->dynamic && object(0)->origin.x==1);
        CHECK(object(1) && object(1)->family==SceneFamily::Fixed && object(1)->dynamic && object(1)->origin.x==2 && r2.dynamic.size()==1);
        place(0,5); place(1,7); r2.begin(&zone,2);
        CHECK(r2.full_passes==1 && object(1)->origin.x==7);   // the door part moves every frame
        CHECK(object(0)->origin.x==1);                        // the game rewrites ordinary pieces only through the state pass
        ++scene_state_passes; r2.begin(&zone,3); CHECK(r2.full_passes==2 && object(0)->origin.x==5 && object(1)->origin.x==7);
        r2.begin(&zone,4); CHECK(r2.full_passes==2 && r2.objects.size()==2);
        // A marker piece (the Mog House toggle) follows its state every frame.
        memcpy(places+84,&r2.state_pass.marker,4); ++scene_state_passes; r2.begin(&zone,5);
        CHECK(r2.full_passes==3 && r2.toggled.size()==1 && object(0)->dynamic && r2.dynamic.size()==2);
        places[0]=0; r2.begin(&zone,6);
        CHECK(r2.full_passes==3 && object(0)->hidden && object(0)->admission==SceneryAdmission::Dormant && r2.dynamic.size()==2);
        places[0]=2; place(0,9); r2.begin(&zone,7);
        CHECK(r2.full_passes==3 && !object(0)->hidden && object(0)->admission==SceneryAdmission::Ordinary && object(0)->origin.x==9);
        // No grid (nothing owned here): every view walks every object.
        unsigned visits=0; r2.for_each_candidate({0,0,0},1,nullptr,0,[&](const SceneObject &){++visits;}); CHECK(visits==r2.objects.size());
        // Without the contract every frame is a full pass.
        r2.incremental=false; r2.begin(&zone,8); r2.begin(&zone,9); CHECK(r2.full_passes==5);
        // A new pool (zone change): a new epoch and a full pass.
        r2.incremental=true; const auto before=r2.epoch; scene[1]=1; r2.begin(&zone,10); CHECK(r2.epoch>before && r2.full_passes==6 && r2.slots.size()==1);
        // A sub-area swap (a second pool comes and goes; the zone pool stays): the same epoch, the zone's pieces kept
        // with their generations; a full pass reads the part's pieces, and they are retired when the part goes.
        uint8_t part[96]{}; part[0]=2; DirectX::XMStoreFloat4x4(reinterpret_cast<DirectX::XMFLOAT4X4 *>(part+16),DirectX::XMMatrixTranslation(3,0,0));
        const auto zone_epoch=r2.epoch; const auto *kept=object(0); const auto kept_generation=kept?kept->generation:0; const auto zone_objects=r2.objects.size();
        scene[4]=1; scene[5]=1; scene[6]=uint32_t(uintptr_t(part)); r2.begin(&zone,11);
        const auto *piece=r2.placement_object(uintptr_t(part));
        CHECK(kept && r2.epoch==zone_epoch && r2.full_passes==7 && object(0)==kept && kept->generation==kept_generation);
        CHECK(piece && piece->origin.x==3 && r2.objects.size()==zone_objects+1 && r2.slots.size()==2);
        scene[5]=0; r2.begin(&zone,12);
        CHECK(r2.epoch==zone_epoch && r2.full_passes==8 && object(0)==kept && kept->generation==kept_generation && r2.objects.size()==zone_objects);
    }
    {
        // Candidates per view: cells outside the view's distance, frustum or light sphere are skipped; the
        // re-read pieces are always offered.
        SceneRegistry g; SceneObject a{}, b{}, d{};
        g.grid.origin_x=0; g.grid.origin_z=0; g.grid.cell=10; g.grid.width=3; g.grid.height=1;
        g.grid.start={0,1,1,2}; g.grid.members={&a,&b};
        const CasterBounds none{{FLT_MAX,FLT_MAX,FLT_MAX},{-FLT_MAX,-FLT_MAX,-FLT_MAX}};
        g.grid.bounds={{{0,0,0},{1,1,1}},none,{{20,0,0},{21,1,1}}}; g.dynamic={&d};
        const auto visit=[&](DirectX::XMFLOAT3 c,float radius,const DirectX::XMFLOAT4X4 *clip,float sphere){
            std::vector<const SceneObject *> seen; g.for_each_candidate(c,radius,clip,sphere,[&](const SceneObject &o){seen.push_back(&o);}); return seen;};
        CHECK((visit({0,0,0},FLT_MAX,nullptr,0)==std::vector<const SceneObject *>{&a,&b,&d}));
        CHECK((visit({0,0,0},5,nullptr,0)==std::vector<const SceneObject *>{&a,&d}));
        CHECK((visit({25,0,0},5,nullptr,0)==std::vector<const SceneObject *>{&b,&d}));
        DirectX::XMFLOAT4X4 clip; DirectX::XMStoreFloat4x4(&clip,DirectX::XMMatrixIdentity());
        CHECK((visit({0,0,0},FLT_MAX,&clip,0)==std::vector<const SceneObject *>{&a,&d}));
        CHECK((visit({20.5f,.5f,.5f},FLT_MAX,nullptr,1)==std::vector<const SceneObject *>{&b,&d}));
    }
    // Packaging discovery: never make the saved image executable or call any function from it.
    const bool data_only=argc>1 && std::string(argv[1])=="--data-only";
    if(data_only) printf("Data-only discovery: saved images stay read/write, no DLL entry point/imports/native calls.\n");
    for (int n=data_only?2:1;n<argc;++n) {
        auto image=map_image(argv[n]); CHECK(image); const auto t=ClientText::loaded(uintptr_t(image)); PlayerPresence p{}; SceneEntityLayout layout{};
        SceneViewLayout view{}; const auto view_error=discover_scene_view_layout(t,view); if(view_error) printf("view discovery: %s\n",view_error); CHECK(!view_error);
        CHECK(view.collision_owner==0x178 && view.selected_list==0x3912c && view.grid==0x60 && view.width==0x48 && view.height==0x4c);
        CHECK(view.origin_x==0x40 && view.origin_z==0x44 && view.object_list==0xa8 && view.object_min_y==0xb4 && view.object_max_y==0xb8 && view.object_subarea==0xbc);
        CHECK(view.own_flag==0xb && view.own_distance==0xd0 && view.distance_scale==0x39428 && view.general_distance==0x39424 && view.camera_position==0x390f0 && view.placement_position==0x1c);
        CHECK(view.pool_data_field==0x28 && view.pool_list_count_field==0x2c);
        if(!data_only) {
            const auto helper=t.find("83 EC 24 8B 4C 24 2C 53 56 57 8B 71 34 8B 79 30 8B 5C 24 34 D9 06 D8 27");CHECK(helper);
            const auto nt=reinterpret_cast<const IMAGE_NT_HEADERS32 *>(static_cast<uint8_t *>(image)+reinterpret_cast<const IMAGE_DOS_HEADER *>(image)->e_lfanew);
            DWORD old_protect=0;CHECK(VirtualProtect(image,nt->OptionalHeader.SizeOfImage,PAGE_EXECUTE_READWRITE,&old_protect));
            using NativeTriangle=uint8_t(__stdcall *)(const DirectX::XMFLOAT3 *,const void *);
            SceneViewTriangle triangle{{-1,0,-1},{1,0,-1},{0,0,1},{0,1,0}};
            const DirectX::XMFLOAT3 points[]{{0,0,0},{0,0,-1},{1,0,-1},{0,0,-1.00004f},{0,0,-1.00006f},{2,0,0},{0,0,1},{-.5f,0,0}};
            const DirectX::XMFLOAT3 normals[]{{0,1,0},{0,-1,0},{.1f,.9f,.2f}};
            for(const auto &normal:normals) {
                triangle.normal=normal;uint8_t context[0x3c]{};const DirectX::XMFLOAT3 inverse{-normal.x,-normal.y,-normal.z};
                memcpy(context+0x24,&inverse,12);
                const uint32_t pointers[]{uint32_t(uintptr_t(&triangle.a)),uint32_t(uintptr_t(&triangle.b)),uint32_t(uintptr_t(&triangle.c))};
                memcpy(context+0x30,pointers,sizeof pointers);
                for(const auto &point:points) CHECK(bool(reinterpret_cast<NativeTriangle>(helper)(&point,context))==scene_view_contains(triangle,point));
            }
        }
        { const auto anchor=t.find("83 EC 0C 56 8B F1 8D 8E ?? ?? ?? ?? E8 ?? ?? ?? ?? 89 86 ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0"); CHECK(anchor);
          auto byte=reinterpret_cast<uint8_t *>(anchor); const auto old=*byte; *byte=0xcc; SceneViewLayout missing{}; CHECK(discover_scene_view_layout(t,missing)); *byte=old; }
        VrCursorLayout cursor{}; CHECK(discover_vr_cursor(t,cursor));
        CHECK(cursor.project_slots.size()==7 && cursor.object_slots.size()==1 && cursor.object_position);
        auto *ret=reinterpret_cast<uint8_t *>(cursor.project+0x113);const auto saved_ret=*ret;*ret=0xc3;
        VrCursorLayout rejected{};CHECK(!discover_vr_cursor(t,rejected) && !rejected.project);*ret=saved_ret;
        auto *previous=reinterpret_cast<uint32_t *>(cursor.project_slots.front()-4);const auto saved_previous=*previous;*previous=0;
        CHECK(!discover_vr_cursor(t,rejected) && !rejected.project);*previous=saved_previous;
        {   // Entity index ranges from the client's own predicates.
            EntityRanges ranges{}; CHECK(!discover_entity_ranges(t,ranges));
            CHECK(ranges.players==0x400 && ranges.players_end==0x700 && ranges.dynamic_end==0x900);
            const auto other=t.find("8B 44 24 04 3D ?? ?? ?? ?? 73 03 B0 01 C3 3D ?? ?? ?? ?? 72 0A 3D ?? ?? ?? ?? 73 03 B0 01 C3 32 C0 C3");
            auto *bound=reinterpret_cast<uint8_t *>(other+16); const auto saved=*bound; // players' end 0x700 -> 0x701
            *bound=uint8_t(saved+1); EntityRanges disagree{}; CHECK(discover_entity_ranges(t,disagree) && !disagree.players_end); *bound=saved;
        }
        const auto update=discover_scene_actor_update(t); CHECK(update);
        auto update_byte=reinterpret_cast<uint8_t *>(update); const auto saved_update=*update_byte;
        *update_byte=0xcc; CHECK(!discover_scene_actor_update(t)); *update_byte=saved_update;
        const auto destructor=discover_scene_actor_destructor(t); CHECK(destructor);
        auto *destructor_byte=reinterpret_cast<uint8_t *>(destructor); const auto saved_destructor=*destructor_byte;
        *destructor_byte=0xcc; CHECK(!discover_scene_actor_destructor(t)); *destructor_byte=saved_destructor;
        const auto ready=discover_scene_actor_ready(t); CHECK(ready);
        for (const auto offset : {0u, 0x4du, 0x7fu, 0xc4u}) {
            auto *byte=reinterpret_cast<uint8_t *>(ready+offset); const auto saved=*byte;
            *byte=0xcc; CHECK(!discover_scene_actor_ready(t)); *byte=saved;
        }
#ifdef XI12_TEST_ACTOR_ANIMATION
        ActorRender render{};CHECK(!discover_actor_render(t,render));CHECK(render.animate);
        for(const auto offset:{0x18u,0x1cu,0x2au,0x2bu,0x40u,0x43u,0x4cu}) {
            auto *byte=reinterpret_cast<uint8_t *>(render.animate+offset);const auto saved=*byte;
            *byte=0xcc;ActorRender rejected{};CHECK(discover_actor_render(t,rejected));*byte=saved;
        }
        {   // Head-look: the turn routine and its frame-step source, verified on both saved builds.
            ActorPose pose{}; CHECK(!discover_actor_pose(t,pose));
            ActorLook look{}; CHECK(!discover_actor_look(t,pose.animate,look)); CHECK(look.turn);
            ActorLook none{}; CHECK(discover_actor_look(t,0,none) && !none.turn);
            for (const auto offset : {0x1fu,0x2bu,0x7bu,0x111u,0x185u,0x19eu,0x1b6u}) {
                auto *byte=reinterpret_cast<uint8_t *>(look.turn+offset); const auto saved=*byte;
                *byte=0xcc; ActorLook rejected{}; CHECK(discover_actor_look(t,pose.animate,rejected) && !rejected.turn); *byte=saved;
            }
            // Held weapons: the pose driver's pair selection and the two compose passes that carry them.
            ActorCarry carry{}; CHECK(!discover_actor_carry(t,pose,carry));
            CHECK(carry.engaged==0x83c && carry.hands==0x83e && carry.info[0]==0x10 && carry.info[1]==6 && carry.points[0]==0x7e && carry.points[1]==0x7f);
            for (const auto at : {pose.animate+0x15,pose.animate+0x3f,pose.animate+0x8c,pose.compose+0x22b,pose.compose+0x11b,
                                  t.branch(pose.compose+0x25c)+9,t.branch(pose.animate+0xae)+0x17}) {
                auto *byte=reinterpret_cast<uint8_t *>(at); const auto saved=*byte;
                *byte=0xcc; ActorCarry rejected{}; CHECK(discover_actor_carry(t,pose,rejected) && !rejected.engaged); *byte=saved;
            }
            // Body placement: both copies of the draw step, their readers and the ground routine they share.
            CHECK(!discover_actor_placement(t));
            const auto site=t.find("8D BE 98 09 00 00 51 8B CF E8 ?? ?? ?? ?? 8B 86 F8 05 00 00 85 C0 74 0D");
            const auto other=t.find("8D BE 98 09 00 00 51 8B CF E8 ?? ?? ?? ?? 8B 86 F8 05 00 00 3B C5 74 0D");
            const auto laid=site ? t.branch(site+94) : 0; CHECK(laid && other && t.branch(other+94)==laid);
            // ... and the place and turn sums: the turn offset, the place offset (in both copies) and the add itself.
            const auto moved=site+101+*reinterpret_cast<const int8_t *>(site+100), moved_other=other+101+*reinterpret_cast<const int8_t *>(other+100);
            for (const auto at : {site+15,site+50,site+87,other+50,other+87,t.branch(site+27)+4,t.branch(site+39)+0x16,t.branch(site+64)+8,
                                  laid+0x189,laid+0x1f2,laid+0x1fc,laid+0x2dc,laid+0x37f,site+105,other+105,moved+4,moved_other+4,
                                  t.branch(site+124)+13}) {
                auto *byte=reinterpret_cast<uint8_t *>(at); const auto saved=*byte;
                *byte=0xcc; CHECK(discover_actor_placement(t)); *byte=saved;
            }
        }
        {   // Cloth inputs come from the client's own solver/skin code, on both saved builds.
            ActorHooks model_hooks{}; CHECK(!discover_actor_hooks(t,model_hooks));
            // (The body draw's own return, seven stack arguments: refused when it takes another number off.)
            { auto *ret=reinterpret_cast<uint8_t *>(model_hooks.model+0xdc+7); *ret^=0x08; ActorHooks refused{}; CHECK(discover_actor_hooks(t,refused)!=nullptr); *ret^=0x08; }
            ClothClient cloth{}; CHECK(!discover_cloth_client(t,render.zone,model_hooks.draw[0],cloth));
            CHECK(cloth.ready && cloth.zone==render.zone && cloth.wind_direction==0x124 && cloth.wind_strength==0x134);
            CHECK(cloth.no_wind==0x17c && cloth.move==0x674+0x34);
            ClothClient wrong{}; CHECK(discover_cloth_client(t,render.zone+4,model_hooks.draw[0],wrong) && !wrong.ready);
            CHECK(discover_cloth_client(t,render.zone,0,wrong) && !wrong.ready);
            // The aura outline's passes, setting reader and scales, on both saved builds; a broken pass or no body
            // draw leaves bodies with an aura on the game's drawing.
            ActorRender aura=render; CHECK(!discover_actor_aura(t,model_hooks.model,aura));
            CHECK(aura.aura_setting && aura.aura_frame_step && aura.aura_radius_scale==0.0625f && std::fabs(aura.aura_degree-0.0174528f)<1e-6f);
            ActorRender none=render; CHECK(discover_actor_aura(t,0,none));
            const auto outline=t.branch(t.find("8B CF E8 ?? ?? ?? ?? 8B 15 ?? ?? ?? ?? 8B CE 52 E8 ?? ?? ?? ?? 8B CE E8 ?? ?? ?? ?? 8B CE E8 ?? ?? ?? ??")+0x1e);
            for (const auto offset : {0x1aau,0x276u,0x2a8u,0x541u,0x560u}) {
                auto *byte=reinterpret_cast<uint8_t *>(outline+offset); const auto saved=*byte;
                *byte=0xcc; ActorRender rejected=render; CHECK(discover_actor_aura(t,model_hooks.model,rejected)); *byte=saved;
            }
        }
#endif
        const auto late=discover_scene_actor_material(t); CHECK(late);
        for (const auto offset : {0u,0x6bu,0x7au,0x3ddu,0x4c5u,0x78du,0x7d0u,0x7e7u,0x7fau,0x80fu,0x827u,0x858u,0x867u,0x870u}) {
            auto *byte=reinterpret_cast<uint8_t *>(late+offset); const auto saved=*byte;
            *byte=0xcc; CHECK(!discover_scene_actor_material(t)); *byte=saved;
        }
        SceneActorClock clock{}; CHECK(discover_scene_actor_clock(t,clock));
        CHECK(clock.boundary && clock.delta && clock.state);
        auto *clock_byte=reinterpret_cast<uint8_t *>(clock.boundary); const auto saved_clock=*clock_byte;
        *clock_byte=0xcc; CHECK(!discover_scene_actor_clock(t,clock)); *clock_byte=saved_clock;
        const auto door=discover_empty_interaction_vtable(t); CHECK(door);
        auto draw=*reinterpret_cast<uint32_t *>(door+162*4);
        auto *opcode=reinterpret_cast<uint8_t *>(draw); const auto original=*opcode; *opcode=0xcc;
        CHECK(!discover_empty_interaction_vtable(t)); *opcode=original;
        auto reason=discover_player_presence(t,p); if(reason) printf("presence: %s\n",reason); CHECK(!reason);
        reason=discover_scene_entity_layout(t,p,layout); if(reason) printf("layout: %s\n",reason); CHECK(!reason);
        CHECK(layout.selection==0x120 && layout.exclusion==0x124 && layout.invisible==0x128 && layout.position==4 && layout.appearance==0xfc);
        {   // Mounts: the slot after the rider's and the link the dismount clears on both (as read live).
            SceneMountLink mount{}; reason=discover_scene_mount_link(t,p,mount); if(reason) printf("mount: %s\n",reason);
            CHECK(!reason && mount.slot==0xa4 && mount.link==0x768);
            const auto site=t.find("8B 8E ?? ?? ?? ?? 55 51 68 63 6F 66 66 8B 11 FF 92 98 02 00 00 8B 86 ?? ?? ?? ?? BB 20 20 20 20");
            CHECK(site);
            // The mount slot made the rider's, the skip when there is no mount, the rider's link made another field.
            for (const auto [offset, value] : {std::pair{40u, uint8_t(p.actor)}, {47u, uint8_t(0x21)}, {87u, uint8_t(0x6c)}}) {
                auto *byte=reinterpret_cast<uint8_t *>(site+offset); const auto old=*byte; *byte=value;
                SceneMountLink wrong{}; CHECK(discover_scene_mount_link(t,p,wrong) && !wrong.slot && !wrong.link); *byte=old;
            }
            auto other=p; other.actor=uint8_t(p.actor+4); SceneMountLink rider{}; CHECK(discover_scene_mount_link(t,other,rider) && !rider.slot);
        }
        // Remove each qualified signature and require reduced coverage, never a guess.
        for (auto anchor : {layout.reset,t.find("F6 81 ?? ?? ?? ?? 40 74 ?? 8A 54 24 0C 84 D2 74 ?? 8A 91 ?? ?? ?? ?? 80 FA 02 72 ?? 80 FA 63 77 ?? 5E 32 C0 5B C2 04 00")}) {
            auto byte=reinterpret_cast<uint8_t *>(anchor); const auto old=*byte; *byte=0xcc; SceneEntityLayout missing{}; CHECK(discover_scene_entity_layout(t,p,missing)); *byte=old;
        }
        auto reset_body=t; reset_body.start=layout.reset; reset_body.size=(std::min)(size_t(0x800),t.size-(layout.reset-t.start));
        for (auto signature : {"8B 4C 24 10 B8 00 00 00 01 3B C8 75 ?? 8B 8E ?? ?? ?? ?? 89 46 ??", "8D BE ?? ?? ?? ?? F3 AB AA 5F 5E 5B C2 04 00 90 90 90"}) {
            const auto anchor=reset_body.find(signature); CHECK(anchor);
            auto byte=reinterpret_cast<uint8_t *>(anchor); const auto old=*byte; *byte=0xcc; SceneEntityLayout missing{};
            CHECK(discover_scene_entity_layout(t,p,missing)); *byte=old;
        }
        std::vector<uint8_t> doubled(t.size*2); memcpy(doubled.data(),reinterpret_cast<void *>(t.start),t.size); memcpy(doubled.data()+t.size,reinterpret_cast<void *>(t.start),t.size);
        auto ambiguous=t; ambiguous.start=uintptr_t(doubled.data()); ambiguous.size=doubled.size(); SceneEntityLayout duplicate{}; CHECK(discover_scene_entity_layout(ambiguous,p,duplicate));
        CHECK(!discover_scene_actor_ready(ambiguous));
        CHECK(!discover_scene_actor_destructor(ambiguous));
        CHECK(!discover_scene_actor_material(ambiguous));
        CHECK(!discover_vr_cursor(ambiguous,rejected) && !rejected.project);
        EnvironmentHooks env{}; WorldCasterLayout world{}; SceneryLayout scenery{};
        CHECK(!discover_environment_hooks(t,env)); CHECK(!discover_world_caster_layout(t,env,world));
        CHECK(env.second_slot_offset==env.light_slot_offset+4);   // (the moon's slot, beside the sun's, when it lights with two)
        {   // the sun and moon's clock: the one ordinary arc call, its routine, the timer and the zone's fixed-time
            // field. A changed routine end (its RET size), an already-changed call (to code outside the client, as our
            // hook is, or elsewhere inside it) and an ambiguous image are refused: the stock path stays, never a guess.
            CelestialClockHooks clock{}; reason=discover_celestial_clock(t,clock); if(reason) printf("celestial clock: %s\n",reason);
            CHECK(!reason && *reinterpret_cast<const uint8_t *>(clock.call)==0xe8 && clock.update==clock.call+6 && t.branch(clock.call)==clock.update);
            CHECK(clock.timer && clock.server_offset && clock.zone && clock.fixed==0x1c8 && clock.seconds==12 && clock.milliseconds==16);
            printf("celestial clock: arc call +0x%X\n",unsigned(clock.call-uintptr_t(image)));
            auto *ret=reinterpret_cast<uint8_t *>(clock.update+0x98b); const auto saved_ret=*ret; *ret=0xc3;
            CelestialClockHooks rejected{}; CHECK(discover_celestial_clock(t,rejected)!=nullptr); *ret=saved_ret;
            auto *rel=reinterpret_cast<int32_t *>(clock.call+1); const auto saved_rel=*rel;
            *rel=int32_t(uintptr_t(&test_tint)-(clock.call+5));
            CelestialClockHooks patched{}; reason=discover_celestial_clock(t,patched);
            CHECK(reason && std::string(reason).find("stock celestial thiscall")!=std::string::npos);
            *rel=saved_rel+16;
            CHECK(discover_celestial_clock(t,patched)!=nullptr); *rel=saved_rel;
            CelestialClockHooks again{}; CHECK(!discover_celestial_clock(t,again) && again.call==clock.call && again.zone==clock.zone);
            CHECK(discover_celestial_clock(ambiguous,patched)!=nullptr);
            // The time-of-day reader beside it: the same zone, fixed-time field and clock the arc call pushes; another
            // clock, or the entry already patched (a jump), is refused.
            ZoneClockReader reader{}; reason=discover_zone_clock_reader(t,clock,reader); if(reason) printf("time-of-day reader: %s\n",reason);
            CHECK(!reason && *reinterpret_cast<const uint8_t *>(reader.entry)==0xa1 && reader.zone==clock.zone && reader.fixed==0x1c8 &&
                  reader.clock==t.data_operand(clock.call-5) && reader.camera);
            printf("time-of-day reader +0x%X\n",unsigned(reader.entry-uintptr_t(image)));
            CelestialClockHooks other=clock; other.call+=12; ZoneClockReader refused{};
            CHECK(discover_zone_clock_reader(t,other,refused)!=nullptr);
            auto *entry=reinterpret_cast<uint8_t *>(reader.entry); const auto saved_entry=*entry; *entry=0xe9;
            CHECK(discover_zone_clock_reader(t,clock,refused)!=nullptr); *entry=saved_entry;
            CHECK(discover_zone_clock_reader(ambiguous,clock,refused)!=nullptr);
            // The effects' share of the day (the lamps' clock tracks): both of the producer's writes, read by the effects'
            // own reader; the producer's entry a whole instruction for the detour. A changed scale is refused.
            uintptr_t share=0; reason=discover_effect_day(t,clock,share); if(reason) printf("effects' time of day: %s\n",reason);
            CHECK(!reason && share && *reinterpret_cast<const uint8_t *>(clock.producer)==0xa0 &&
                  t.data_operand(clock.producer+0x16b,4)==share && t.data_operand(clock.producer+0x1ea,4)==share);
            printf("effects' time of day: producer +0x%X\n",unsigned(clock.producer-uintptr_t(image)));
            auto *scale=reinterpret_cast<uint8_t *>(clock.producer+0x1e2); const auto saved_scale=*scale; *scale=0xd9;
            uintptr_t none=1; CHECK(discover_effect_day(t,clock,none)!=nullptr && !none); *scale=saved_scale;
            // The game's cave marker: the arc routine's own fixed-light test, the light set's blender and record, the
            // blender's outgoing weather and weight, the hour's two records. Any of them changed, another arc routine or an
            // ambiguous image: refused (caves judged by the light, as before).
            ZoneLightSets sets{}; reason=discover_zone_light_sets(t,clock,sets); if(reason) printf("cave marker: %s\n",reason);
            CHECK(!reason && sets.zone==clock.zone && sets.number==0x1b4);   // (the zone's number, from the game's own read of it)
            for (const uintptr_t site : { clock.update+0x2b+2, t.find("8B 4E 10 85 C9 74 05 E8 ?? ?? ?? ?? 8B 46 10 85 C0 74 14 8B 40 20 8B CE 50 E8")+21 }) {
                auto *b=reinterpret_cast<uint8_t *>(site); const auto saved=*b; *b^=4;
                ZoneLightSets refused{}; CHECK(discover_zone_light_sets(t,clock,refused)!=nullptr && !refused.zone); *b=saved;
            }
            {   // the blender's weight (+0x1C) and the hour's records' +0x30, each one byte changed
                const auto set=t.find("8B 4E 10 85 C9 74 05 E8 ?? ?? ?? ?? 8B 46 10 85 C0 74 14 8B 40 20 8B CE 50 E8");
                const auto blender=t.branch(t.branch(set+7),0xe9), hour=t.branch(blender+0x5b);
                for (const uintptr_t site : { blender+0x60+0x20, hour+0x255+0x27 }) {
                    auto *b=reinterpret_cast<uint8_t *>(site); const auto saved=*b; *b^=8;
                    ZoneLightSets refused{}; CHECK(discover_zone_light_sets(t,clock,refused)!=nullptr); *b=saved;
                }
            }
            CelestialClockHooks moved=clock; moved.update+=4; ZoneLightSets no_sets{};
            CHECK(discover_zone_light_sets(t,moved,no_sets)!=nullptr);
            CHECK(discover_zone_light_sets(ambiguous,clock,no_sets)!=nullptr);
            CHECK(!discover_zone_light_sets(t,clock,no_sets) && no_sets.zone==clock.zone);
        }
        {   // The marker read (zone_light_kind) over a made-up zone object: settled either way, a blend each way by the new
            // weather's weight, a blend between two of a kind, a blender with no hour record (its blended copy's bit), a weight
            // out of range, and nothing read without an object or a record.
            alignas(4) uint8_t object[0x1c0]{}, blender[0x40]{}, outgoing[0x40]{}, copy[4]{}, fixed_res[0x34]{}, sun_res[0x34]{};
            const auto put=[](uint8_t *at,size_t off,const void *p) { const uint32_t v=uint32_t(reinterpret_cast<uintptr_t>(p)); memcpy(at+off,&v,4); };
            const auto weight=[&](float w) { memcpy(blender+0x1c,&w,4); };
            fixed_res[0x30]=0x01; sun_res[0x30]=0x00;
            CHECK(!zone_light_kind(0).known && !zone_light_kind(uintptr_t(object)).known);
            put(object,0x18,copy); copy[0]=0x01;
            ZoneLightKind k=zone_light_kind(uintptr_t(object)); CHECK(k.known && !k.blending && k.fixed==1.f && k.from && k.to && k.zone==-1);
            const int32_t altaieu=33; memcpy(object+0x1b4,&altaieu,4);
            CHECK(zone_light_kind(uintptr_t(object),0x1b4).zone==33 && zone_light_kind(uintptr_t(object)).zone==-1);
            copy[0]=0x04; k=zone_light_kind(uintptr_t(object)); CHECK(k.known && !k.blending && k.fixed==0.f);   // (bit 2: a blended copy)
            put(object,0x10,blender);
            k=zone_light_kind(uintptr_t(object)); CHECK(!k.blending && k.fixed==0.f);   // a blender, nothing outgoing: settled
            put(blender,0x08,outgoing); put(blender,0x24,fixed_res); put(outgoing,0x24,sun_res); copy[0]=0x05; weight(0.25f);
            k=zone_light_kind(uintptr_t(object)); CHECK(k.blending && !k.from && k.to && k.weight==0.25f && k.fixed==0.25f);
            put(blender,0x24,sun_res); put(outgoing,0x24,fixed_res); weight(0.75f);
            k=zone_light_kind(uintptr_t(object)); CHECK(k.blending && k.from && !k.to && k.fixed==0.25f);
            put(blender,0x24,fixed_res); weight(0.5f);
            k=zone_light_kind(uintptr_t(object)); CHECK(k.blending && k.from && k.to && k.fixed==1.f);
            put(blender,0x24,nullptr); copy[0]=0x00;
            k=zone_light_kind(uintptr_t(object)); CHECK(k.blending && k.from && !k.to && k.fixed==0.5f);
            weight(7.f); k=zone_light_kind(uintptr_t(object)); CHECK(k.weight==1.f && k.fixed==0.f);
            weight(-1.f); k=zone_light_kind(uintptr_t(object)); CHECK(k.weight==0.f && k.fixed==1.f);
            weight(std::numeric_limits<float>::quiet_NaN()); k=zone_light_kind(uintptr_t(object)); CHECK(k.weight==0.f && k.fixed==1.f);
            put(object,0x18,nullptr); CHECK(!zone_light_kind(uintptr_t(object)).known);
        }
        {
            // R2's contract: the only writers of a placement's state are the state pass and the marker toggle.
            SceneStatePass states{}; const auto state_error=discover_scene_state_pass(t,world,states);
            if(state_error) printf("state pass: %s\n",state_error); CHECK(!state_error);
            CHECK(states.group==0xc0 && states.subarea==0xc4 && states.marker==999);
            // The zone load and the two interior loads, each a direct call after loading ECX.
            CHECK(states.calls.size()==3 && states.routine && std::all_of(states.calls.begin(),states.calls.end(),[&](uintptr_t c){return t.branch(c)==states.routine;}));
            const auto pass=t.find("8D 91 ?? ?? ?? ?? BF 02 00 00 00 8B 42 ?? 85 C0 74 ?? 8B 1A 8B 42 04 33 F6 85 DB 7E ?? 83 C0 ?? 8B 98 ?? ?? ?? ?? "
                                   "C6 00 02 85 DB 74 03 C6 00 00 8B 98 ?? ?? ?? ?? 8B A9 ?? ?? ?? ?? 3B DD 75 03 C6 00 01 8B 1A 46 05 ?? ?? ?? ?? 3B F3 7C ?? 83 C2 ?? 4F 75");
            const auto toggle=t.find("8A 54 24 04 53 55 56 57 81 C1 ?? ?? ?? ?? BF 02 00 00 00 BB ?? ?? ?? ?? 8B 41 ?? 85 C0 74 ?? 8B 29 8B 41 04 33 F6 85 ED 7E ?? "
                                     "83 C0 ?? 39 98 ?? ?? ?? ?? 75 02 88 10 8B 29 46 05 ?? ?? ?? ?? 3B F5 7C ?? 83 C1 ?? 4F 75 ?? 5F 5E 5D 5B C2 04 00");
            CHECK(pass && toggle);
            // A pass over other pools, a missing toggle, or a toggle over other fields: reduced coverage, never a guess.
            for (auto byte : {reinterpret_cast<uint8_t *>(pass+2),reinterpret_cast<uint8_t *>(pass+71),reinterpret_cast<uint8_t *>(toggle+79),reinterpret_cast<uint8_t *>(toggle+47),
                               reinterpret_cast<uint8_t *>(pass+89),reinterpret_cast<uint8_t *>(pass-4)}) {
                const auto old=*byte; *byte^=0x40; SceneStatePass missing{}; CHECK(discover_scene_state_pass(t,world,missing)); CHECK(!missing.routine && !missing.subarea && missing.calls.empty()); *byte=old;
            }
            SceneStatePass again{}; CHECK(!discover_scene_state_pass(t,world,again) && again.subarea==states.subarea);
            // A call site whose ECX is not loaded from a register is not counted as a caller.
            { auto *mov=reinterpret_cast<uint8_t *>(states.calls[0]-2); const auto old=*mov; *mov=0x90; SceneStatePass fewer{};
              CHECK(!discover_scene_state_pass(t,world,fewer) && fewer.calls.size()==2); *mov=old; }
        }
        reason=discover_scenery_layout(t,world,scenery); if(reason) printf("scenery: %s\n",reason); CHECK(!reason);
        CHECK(scenery.lod[0]==0x10 && scenery.lod[1]==0x14 && scenery.lod[2]==0x18);
        {   // Full detail's two bytes (the far and middle mesh-slot loads); code already changed to near-only is refused.
            uintptr_t instance=0,select=0;
            CHECK(!discover_scenery_detail(t,instance,select) && instance==scenery.instance && select==instance+0x1a2);
            auto *far_load=reinterpret_cast<uint8_t *>(select+28),*middle_load=reinterpret_cast<uint8_t *>(select+52);
            CHECK(*far_load==0x10 && *middle_load==0x14 && *reinterpret_cast<uint8_t *>(select+57)==0x18);
            *far_load=0x18; *middle_load=0x18;
            const char *changed=discover_scenery_detail(t,instance,select);
            CHECK(changed && std::string(changed).find("already changed")!=std::string::npos);
            SceneryLayout patched{}; CHECK(discover_scenery_layout(t,world,patched)==changed);
            *far_load=0x10; *middle_load=0x14;
            SceneryLayout again{}; CHECK(!discover_scenery_layout(t,world,again) && again.lod[0]==0x10);
            // Our own change: the originals noted before writing, a later discovery accepts it and reads them.
            note_scenery_detail(select); *far_load=0x18; *middle_load=0x18;
            SceneryLayout ours{}; CHECK(!discover_scenery_detail(t,instance,select) && !discover_scenery_layout(t,world,ours));
            CHECK(ours.lod[0]==0x10 && ours.lod[1]==0x14 && ours.lod[2]==0x18);
            *far_load=0x10; *middle_load=0x14;
        }
        CHECK(scenery.distance[0]==0xc8 && scenery.distance[1]==0xcc && scenery.two_sided==0x24 && scenery.bump_texture==0xbc && scenery.placement_cull==0xd4);
        CHECK(scenery.pool_light_table==0xc4);
        CHECK(scenery.inherited_light_slots==0x3945c);
        CHECK(scenery.drawn_counter==0x39448);
        // The visibility answering: the test, its body and its readback count, and the three named callers and the
        // character cadence; refused when the readback no longer counts bit 7.
        { ScreenVisibilityHooks v{}; reason=discover_screen_visibility(t,v); if(reason) printf("visibility: %s\n",reason);
          CHECK(!reason && v.query && v.impl && v.read && v.character_call && v.door_call && v.glow_call && v.character_gate);
          // The every-frame cadence's two objects, and the character box's four start values the true box replaces.
          CHECK(v.counter_object && v.mode_object);
          for(unsigned i=0;i<4;++i) CHECK(v.box_start[i] && *reinterpret_cast<const float *>(v.box_start[i])==(i<2?1000.f:-1000.f));
          // The game's own round shadows' branch (patched while ours are drawn); refused when its selector reads differently.
          { uintptr_t branch=0; CHECK(!discover_legacy_shadow_branch(t,branch) && branch);
            auto *at=reinterpret_cast<uint8_t *>(branch); *at^=0x10; uintptr_t refused=0; CHECK(discover_legacy_shadow_branch(t,refused)!=nullptr); *at^=0x10; }
          // Every-frame testing jumps from the `cmp` after the frame-of-four `jz` (the game's 39 AE) to the jz's own
          // target. With that jump written, TrueFPS's locator and its check up to the `jz` opcode still match, once.
          CHECK(*reinterpret_cast<const uint8_t *>(v.character_gate-2)==0x74 &&
                v.character_test==v.character_gate+*reinterpret_cast<const int8_t *>(v.character_gate-1) &&
                !memcmp(reinterpret_cast<const void *>(v.character_gate),"\x39\xae",2));
          { auto *at=reinterpret_cast<uint8_t *>(v.character_gate); const uint8_t saved[2]={at[0],at[1]};
            at[0]=0xeb; at[1]=uint8_t(v.character_test-(v.character_gate+2));
            CHECK(t.find("8B BE F0 09 00 00 E8 ?? ?? ?? ?? 25 03 00 00 80 79 05 48 83 C8 FC 40 3B C7 74")==v.character_gate-0x1b);   // unique
            at[0]=saved[0]; at[1]=saved[1]; }
          auto byte=reinterpret_cast<uint8_t *>(v.read+0x8b+16); const auto old=*byte; *byte^=0x01;
          ScreenVisibilityHooks w{}; CHECK(discover_screen_visibility(t,w)!=nullptr); *byte=old;
          // Per-eye visibility's borrowed fields, as the game's own test and character producer read them; refused when
          // the viewport stack's routine, the depth's place, or either call of the actor reads differently.
          const auto producer=t.find("8D 8C 24 AC 00 00 00 51 8B 0D ?? ?? ?? ?? 6A 02 E8 ?? ?? ?? ?? 8D 8C 24 44 01 00 00"),
              mode=t.find("A0 ?? ?? ?? ?? 84 C0 75 08 8B 44 24 40 85 C0 74 ?? 8A 96 B2 00 00 00"),cdx=t.data_operand(v.query+0x1d);
          CHECK(producer && mode && cdx && eye_query_fields_match(t,v,producer,mode,cdx));
          CHECK(!eye_query_fields_match(t,v,producer,mode,cdx+4));
          for(const uintptr_t at:{t.branch(v.impl+0x7c)+4,v.impl+0x3de+2,producer-0x196+8,mode-0xe+6}) {
              auto *field=reinterpret_cast<uint8_t *>(at); *field^=0x04; CHECK(!eye_query_fields_match(t,v,producer,mode,cdx)); *field^=0x04;
          }
          CHECK(eye_query_fields_match(t,v,producer,mode,cdx)); }
        // Ride zones: the moving-zone matrix the scenery routine multiplies a placement by (renderer + 0x38e1c on this
        // client); refused when the entry no longer matches or its placement operand disagrees with the layout.
        { uint32_t moving=0; reason=discover_moving_transform(t,scenery.instance,world,moving); if(reason) printf("moving: %s\n",reason);
          CHECK(!reason && moving==0x38e1c);
          for (auto offset : {0x1fu,0x27u}) { auto byte=reinterpret_cast<uint8_t *>(scenery.instance+offset); const auto old=*byte; *byte^=0x01;
            uint32_t missing=1; CHECK(discover_moving_transform(t,scenery.instance,world,missing) && !missing); *byte=old; } }
        // Ships, airships, furniture: the transport drawer's family. Its part walk, depth bias and draw test match the
        // layouts we read with; a drawer reading other part fields, another bias or another key limit is refused.
        { TransportCasterLayout transport{}; reason=discover_transport_caster(t,world,transport); if(reason) printf("transport: %s\n",reason);
          CHECK(!reason);
          RigidModelLayout rigid{}; reason=discover_rigid_model(t,transport,world,scenery,rigid); if(reason) printf("rigid: %s\n",reason);
          CHECK(!reason && rigid.draw && rigid.hide==0xb2 && rigid.key==0x8c && rigid.countdown==0x774 && rigid.alpha==0x770 && rigid.instance==0x5c8);
          for (auto offset : {0x545u,0x550u,0x57bu,0x5fcu,0x647u,0x652u,0x68bu,0x6e6u,0x700u,0x3feu}) {
              auto byte=reinterpret_cast<uint8_t *>(rigid.draw+offset); const auto old=*byte; *byte^=0x04;
              RigidModelLayout missing{}; CHECK(discover_rigid_model(t,transport,world,scenery,missing)!=nullptr); *byte=old;
          }
          const auto dispatch=t.find("56 6A 3C C7 05 ?? ?? ?? ?? 00 00 00 00 E8 ?? ?? ?? ?? 8B 35 ?? ?? ?? ?? 83 C4 04");
          auto *limit=reinterpret_cast<float *>(t.data_operand(dispatch+0xdc)); CHECK(limit && *limit==0.f);
          *limit=1.f; RigidModelLayout moved{}; reason=discover_rigid_model(t,transport,world,scenery,moved);
          CHECK(reason && std::string(reason)=="rigid model key limit"); *limit=0.f;
          {   // The key test's flag bit (C0, below or unordered): another bit is another rule.
              auto *bit=reinterpret_cast<uint8_t *>(dispatch+0xe4); CHECK(*bit==0x01); *bit=0x40;
              RigidModelLayout other{}; reason=discover_rigid_model(t,transport,world,scenery,other);
              CHECK(reason && std::string(reason)=="rigid model native admission"); *bit=0x01; }
          RigidModelLayout again{}; CHECK(!discover_rigid_model(t,transport,world,scenery,again) && again.draw==rigid.draw); }
        // The game's draw test for the family: the whole hide word, the countdown, the key not below 0 (NaN fails).
        CHECK(rigid_model_drawn(0,0,0.f) && rigid_model_drawn(0,0,-0.f) && rigid_model_drawn(0,0,12.5f));
        CHECK(!rigid_model_drawn(1,0,1.f) && !rigid_model_drawn(2,0,1.f) && !rigid_model_drawn(0x8000,0,1.f) &&
              !rigid_model_drawn(0,1,1.f) && !rigid_model_drawn(0,0,-1e-6f) && !rigid_model_drawn(0,0,std::numeric_limits<float>::quiet_NaN()));
        // The fixed-list (door/lever) routine's one call: a direct call the caller does not clean up after.
        CHECK(world.fixed.call && *reinterpret_cast<const uint8_t *>(world.fixed.call)==0xe8 && world.fixed.routine!=scenery.instance &&
              world.fixed.call+5+*reinterpret_cast<const int32_t *>(world.fixed.call+1)==world.fixed.routine &&
              *reinterpret_cast<const uint8_t *>(world.fixed.call+5)==0x33);
        LampLayout lamps{};const auto lamp_error=discover_lamps(t,lamps);
        if(lamp_error) printf("M2 discovery: %s\n",lamp_error);
        CHECK(!lamp_error);
        CHECK(lamps.position==0x54 && lamps.color==0xf8 && lamps.key==0x194 && lamps.gain==0x138);
        CHECK(lamps.range==0x19c && lamps.power==0x1a0 && lamps.power_ratio==0x1a4 && lamps.range_ratio==0x1a8);
        CHECK(lamps.stream==0xe8 && lamps.primary==0xfc && lamps.secondary==0x100 && lamps.override_matrix==0x108);
        CHECK(std::abs(lamps.rgb_scale-1.f/128.f)<1e-8f);
        const auto table_read=t.find("8B 56 ?? 33 FF 83 F8 03 89 54 24 1C");
        CHECK(table_read!=0);
        { auto byte=reinterpret_cast<uint8_t *>(table_read); const auto old=*byte; *byte=0xcc;
          SceneryLayout missing{}; CHECK(discover_scenery_layout(t,world,missing)); CHECK(!missing.instance); *byte=old; }
        SceneryInputLayout inputs{};
        reason=discover_scenery_inputs(t,scenery,inputs); if(reason) printf("inputs: %s\n",reason); CHECK(!reason);
        CHECK(inputs.area==0xe0 && inputs.default_light==0x39180 && inputs.default_ambient==0x39250 && inputs.dual==0x394a4);
        for (auto anchor : {inputs.directional,inputs.dual_directional,inputs.ambient,inputs.ambient_float,inputs.fog,inputs.tint}) {
            auto byte=reinterpret_cast<uint8_t *>(anchor); const auto old=*byte; *byte=0xcc;
            SceneryInputLayout missing{}; CHECK(discover_scenery_inputs(t,scenery,missing)); CHECK(!missing.directional); *byte=old;
        }
        uint8_t asset_memory[256]{}, group_memory[64]{}, part_memory[256]{};
        const auto store=[](uint8_t *base,unsigned offset,uint32_t value){memcpy(base+offset,&value,4);};
        store(asset_memory,world.cutout.asset_kind,1); store(asset_memory,world.asset_topology,D3DPT_TRIANGLESTRIP);
        auto decoded=read_scenery_asset(uintptr_t(asset_memory),world,scenery); CHECK(decoded->covered && decoded->empty && !decoded->groups);
        uint8_t empty_placement[1024]{};
        SceneRegistry empty_registry; empty_registry.layout=world; empty_registry.scenery_layout=scenery;
        empty_registry.scenery_layout.pool_light_table=0; // This fixture has no authored local-light table.
        empty_registry.layout.pool_mode=0; empty_registry.layout.pool_step=16; empty_registry.layout.pool_count=4; empty_registry.layout.pool_data=8;
        empty_registry.layout.fixed={}; empty_registry.layout.placement_step=sizeof empty_placement;
        empty_placement[world.placement_active]=2;
        DirectX::XMStoreFloat4x4(reinterpret_cast<DirectX::XMFLOAT4X4 *>(empty_placement+world.placement_world),DirectX::XMMatrixIdentity());
        for (auto offset:scenery.lod) store(empty_placement,offset,uint32_t(uintptr_t(asset_memory)));
        renderer[2]=uint32_t(uintptr_t(empty_placement));
        empty_registry.begin(&light,1);
        CHECK(empty_registry.objects.size()==1 && empty_registry.objects.begin()->second.status==SceneStatus::Empty);
        const auto empty_generation=empty_registry.objects.begin()->second.generation;
        wchar_t temp_dir[MAX_PATH],temp_file[MAX_PATH]; GetTempPathW(MAX_PATH,temp_dir); GetTempFileNameW(temp_dir,L"m1e",0,temp_file);
        empty_registry.dump(temp_file);
        std::ifstream dump(temp_file); std::string json((std::istreambuf_iterator<char>(dump)),{}); dump.close(); if (!std::getenv("XI12_KEEP_TEST_TEMP")) DeleteFileW(temp_file);
        CHECK(json.find("\"empty\":1")!=std::string::npos && json.find("\"unsupported\":0")!=std::string::npos);
        CHECK(json.find("\"status\":\"empty\"")!=std::string::npos);
        store(empty_placement,scenery.lod[0],0); empty_registry.begin(&light,2);
        CHECK(empty_registry.objects.begin()->second.status==SceneStatus::Unsupported && empty_registry.objects.begin()->second.generation==empty_generation);
        store(asset_memory,world.asset_groups,uint32_t(uintptr_t(group_memory))); store(asset_memory,world.asset_group_count,1);
        store(group_memory,0,1); store(group_memory,4,uint32_t(uintptr_t(part_memory)));
        const auto empty_revision=scenery_asset_revision(uintptr_t(asset_memory),world,scenery);
        CHECK(empty_revision==scenery_asset_revision(uintptr_t(asset_memory),world,scenery));
        store(part_memory,world.mesh_triangles,1);
        const auto nonempty_revision=scenery_asset_revision(uintptr_t(asset_memory),world,scenery);
        CHECK(empty_revision!=nonempty_revision);
        uint8_t texture_record[128]{};
        store(part_memory,scenery.texture,uint32_t(uintptr_t(texture_record)));
        const auto null_binding_revision=scenery_asset_revision(uintptr_t(asset_memory),world,scenery);
        store(texture_record,world.cutout.texture_primary,1);
        CHECK(null_binding_revision!=scenery_asset_revision(uintptr_t(asset_memory),world,scenery));
        store(texture_record,world.cutout.texture_primary,0); store(texture_record,world.cutout.texture_alternate,2);
        CHECK(null_binding_revision!=scenery_asset_revision(uintptr_t(asset_memory),world,scenery));
        store(part_memory,scenery.texture,0); store(part_memory,world.mesh_triangles,0);
        decoded=read_scenery_asset(uintptr_t(asset_memory),world,scenery); CHECK(decoded->covered && decoded->empty && decoded->parts==1);
        // Kind 3 draws bump triangles only, as the game does: a part with plain triangles and no bump triangles (its strip's
        // triangles all repeat a vertex) is skipped, and so is a part with bump triangles but no packed vertices.
        store(asset_memory,world.cutout.asset_kind,3); store(part_memory,world.mesh_triangles,1);
        decoded=read_scenery_asset(uintptr_t(asset_memory),world,scenery); CHECK(decoded->covered && decoded->empty && decoded->surfaces.empty());
        store(part_memory,world.mesh_triangles,0); store(part_memory,scenery.bump_triangles,1);
        decoded=read_scenery_asset(uintptr_t(asset_memory),world,scenery); CHECK(decoded->covered && decoded->empty && decoded->surfaces.empty());
        store(part_memory,scenery.bump_triangles,0);
        // The transport drawer's reading (plain_stream): every part's plain strip whatever the kind, a part without plain
        // vertices skipped; its revision follows the plain triangles, leaves out the bump texture, and differs from the
        // scenery routine's reading of the same model.
        {   store(part_memory,world.mesh_triangles,1); store(part_memory,scenery.bump_triangles,1);
            store(part_memory,scenery.bump_vertices,0x10); // never read in this mode (a scenery read would draw it)
            decoded=read_scenery_asset(uintptr_t(asset_memory),world,scenery,true);
            CHECK(decoded->covered && decoded->empty && decoded->plain_stream && decoded->kind==3);
            CHECK(refresh_scenery_textures(*decoded,world,scenery));
            store(part_memory,scenery.bump_vertices,0);   // the scenery reading's revision does read it
            const auto plain=scenery_asset_revision(uintptr_t(asset_memory),world,scenery,true);
            CHECK(plain!=scenery_asset_revision(uintptr_t(asset_memory),world,scenery));
            store(part_memory,world.mesh_triangles,2); CHECK(plain!=scenery_asset_revision(uintptr_t(asset_memory),world,scenery,true));
            uint64_t textures=0,plain_textures=0; scenery_asset_revision(uintptr_t(asset_memory),world,scenery,plain_textures,true);
            store(part_memory,scenery.bump_texture,uint32_t(uintptr_t(texture_record)));
            CHECK(scenery_asset_revision(uintptr_t(asset_memory),world,scenery,textures,true) && textures==plain_textures);
            store(part_memory,scenery.bump_texture,0); store(part_memory,scenery.bump_vertices,0);
            store(part_memory,scenery.bump_triangles,0); store(part_memory,world.mesh_triangles,0); }
        store(asset_memory,world.cutout.asset_kind,4); CHECK(!read_scenery_asset(uintptr_t(asset_memory),world,scenery)->covered);
        store(asset_memory,world.cutout.asset_kind,2); decoded=read_scenery_asset(uintptr_t(asset_memory),world,scenery);
        CHECK(!decoded->covered && std::string(decoded->reason)=="unqualified split scenery topology");
        store(asset_memory,world.asset_topology,D3DPT_TRIANGLELIST); decoded=read_scenery_asset(uintptr_t(asset_memory),world,scenery,true);
        CHECK(!decoded->covered && std::string(decoded->reason)=="split scenery in the transport drawer");
        store(asset_memory,world.asset_topology,D3DPT_TRIANGLESTRIP);
        for (auto offset : {0u,0x1a2u,0x237u,0x2d3u,0x36fu,0x411u,0xfcbu,0xfd7u,0x11a6u,0x1237u}) {
            auto byte=reinterpret_cast<uint8_t *>(scenery.instance+offset); const auto old=*byte; *byte=0xcc;
            SceneryLayout missing{}; CHECK(discover_scenery_layout(t,world,missing)); CHECK(!missing.instance); *byte=old;
        }
        VirtualFree(image,0,MEM_RELEASE); printf("PASS saved-image discovery + rejection: %s\n",argv[n]);
    }
    printf("PASS %u checks (synthetic registry/lifetime + saved-image discovery)\n",checks);
}
