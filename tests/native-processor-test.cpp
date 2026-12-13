// Isolated native ABI checks. Maps an unpacked client as DATA, never runs its entry point,
// imports, factory, game loop or network. Executes only the verified arithmetic routines.
#include "client_discovery.hpp"
#include "native_owned_memory.hpp"
#include "game_smooth.hpp"
#include "game_time.hpp"
#include "game_waits.hpp"
#include <Windows.h>
#include <DirectXMath.h>
#include <fstream>
#include <string>
#include <vector>
#include <cstdio>
#include <cmath>
#include <cstring>
namespace xi12 { void log(const char *, ...) {} }
using namespace xi12::native;
using namespace DirectX;
#define CHECK(x) do { if(!(x)){printf("FAIL %u: %s\n",__LINE__,#x);return 1;}++checks; } while(0)
using Transpose=void(__thiscall *)(uintptr_t,float *,const float *);
using Multiply=void(__thiscall *)(uintptr_t,float *,const float *,const float *);
uintptr_t fault_pc=0;
int transpose_filter(EXCEPTION_POINTERS *e) {
 fault_pc=uintptr_t(e->ExceptionRecord->ExceptionAddress);
 return e->ExceptionRecord->ExceptionCode==EXCEPTION_ACCESS_VIOLATION?EXCEPTION_EXECUTE_HANDLER:EXCEPTION_CONTINUE_SEARCH;
}
// A separate destructor-free SEH boundary: intentional negative controls never crash a game/process or show a dialog.
bool matrix_faults(uintptr_t fn,uintptr_t processor,float *out,const float *in,const float *other=nullptr) {
 fault_pc=0;
 __try {
  if(other)reinterpret_cast<Multiply>(fn)(processor,out,in,other);
  else reinterpret_cast<Transpose>(fn)(processor,out,in);
  return false;
 }
 __except(transpose_filter(GetExceptionInformation())) {return true;}
}
int main(int argc,char **argv) {
 unsigned checks=0;
 CHECK(argc==2 || argc==3);
 const bool force_bad=argc==3 && !strcmp(argv[2],"--misaligned-halo");CHECK(argc==2 || force_bad);
 std::ifstream f(argv[1],std::ios::binary);CHECK(bool(f));
 std::vector<char> raw((std::istreambuf_iterator<char>(f)),{});
 auto dos=reinterpret_cast<const IMAGE_DOS_HEADER *>(raw.data());
 auto nt=reinterpret_cast<const IMAGE_NT_HEADERS32 *>(raw.data()+dos->e_lfanew);
 auto mem=static_cast<uint8_t *>(VirtualAlloc(reinterpret_cast<void *>(nt->OptionalHeader.ImageBase),nt->OptionalHeader.SizeOfImage,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
 CHECK(mem && uintptr_t(mem)==nt->OptionalHeader.ImageBase);
 memcpy(mem,raw.data(),nt->OptionalHeader.SizeOfHeaders);
 auto sec=IMAGE_FIRST_SECTION(nt);
 for(unsigned i=0;i<nt->FileHeader.NumberOfSections;++i)if(sec[i].SizeOfRawData)memcpy(mem+sec[i].VirtualAddress,raw.data()+sec[i].PointerToRawData,sec[i].SizeOfRawData);
 auto text=ClientText::loaded(uintptr_t(mem));
 uintptr_t scalar=0,simd=0;
 for(auto p=text.rdata_start;p+0x84<=text.rdata_start+text.rdata_size;p+=4) {
  const auto method=*reinterpret_cast<const uintptr_t *>(p+0x50);
  if(text.matches(method,"8B 44 24 0C 8B 4C 24 08 D9 00 D9 40 04 D9 40 08") && text.matches(method+0x5b,"C2 0C 00")) scalar=method;
  if(text.matches(method,"56 57 8B 74 24 10 8B 7C 24 14 0F 28 26 0F 28 6E 10 0F 28 76 20 0F 28 7E 30") &&
     text.matches(method+0x65,"C2 0C 00")) {CHECK(!simd);simd=method;}
 }
 const auto flare87=text.find("53 8B 5C 24 10 85 DB 0F 8E ?? ?? ?? ?? 8B 4C 24 14 8B 54 24 18 56 8B 74 24 0C 57 8B 7C 24 14 D9 01 D8 0E");
 const auto flareSSE=text.find("51 53 8B 5C 24 14 8D 91 A0 0B 00 00 85 DB 89 54 24 04 0F 8E ?? ?? ?? ?? 8B 4C 24 10 56 57 8B 74 24 20 0F 28 26");
 printf("discovered point=%x/%x flare=%x/%x rdata=%x:%x\n",unsigned(scalar),unsigned(simd),unsigned(flare87),unsigned(flareSSE),unsigned(text.rdata_start),unsigned(text.rdata_size));
 CHECK(scalar && simd && flare87 && flareSSE);
 DWORD prior;CHECK(VirtualProtect(reinterpret_cast<void *>(text.start),text.size,PAGE_EXECUTE_READ,&prior));
 alignas(16) uint8_t object[0xbb0]{};
 alignas(16) XMFLOAT4X4 view,projection;
 XMStoreFloat4x4(&view,XMMatrixIdentity());XMStoreFloat4x4(&projection,XMMatrixIdentity());
 using Point=XMFLOAT3 *(__thiscall *)(uintptr_t,XMFLOAT3 *,const XMFLOAT4X4 *,const XMFLOAT3 *);
 using Project=void(__thiscall *)(uintptr_t,const XMFLOAT4 *,XMFLOAT3 *,unsigned,const XMFLOAT4X4 *,const XMFLOAT4X4 *,float,float);
 uintptr_t tables[2]{};
 for(auto p=text.rdata_start;p+0xc0<=text.rdata_start+text.rdata_size;p+=4) {
  const auto method=*reinterpret_cast<const uintptr_t *>(p+0x80);
  if(method==flare87) {CHECK(!tables[0]);tables[0]=p;}
  if(method==flareSSE) {CHECK(!tables[1]);tables[1]=p;}
 }
 CHECK(tables[0] && tables[1]);
 {   // The gamepad search: found, its call leads into the game, the search is a routine of its own; a call someone else redirected is left alone
  PadSearchCall pad{};CHECK(!discover_pad_search(text,pad));
  CHECK(text.contains(pad.search) && pad.search!=pad.call && text.branch(pad.call)==pad.search && pad.enabled>=text.data_start && pad.enabled<text.data_start+text.data_size);
  DWORD was;CHECK(VirtualProtect(reinterpret_cast<void *>(pad.call+1),4,PAGE_READWRITE,&was));
  auto &relative=*reinterpret_cast<uint32_t *>(pad.call+1);const auto own=relative;relative=0x70000000u-uint32_t(pad.call);
  PadSearchCall taken{};CHECK(discover_pad_search(text,taken) && !taken.call);
  relative=own;CHECK(!discover_pad_search(text,taken) && taken.search==pad.search);
  CHECK(VirtualProtect(reinterpret_cast<void *>(pad.call+1),4,was,&was));
 }
 {   // A lit lantern's copied flame: the generators' own op stream (its first six bytes whole instructions, for the hook)
     // and the model drawer's view test, its one call leading to it; a call someone else redirected is not taken
  const auto run=discover_generator_run(text);CHECK(run && text.matches(run,"83 EC 4C 53 55 56"));
  uintptr_t site=0,test=0;CHECK(!discover_model_view(text,site,test) && site && text.branch(site)==test);
  DWORD was;CHECK(VirtualProtect(reinterpret_cast<void *>(site+1),4,PAGE_READWRITE,&was));
  auto &relative=*reinterpret_cast<uint32_t *>(site+1);const auto own=relative;relative=0x70000000u-uint32_t(site);
  uintptr_t taken_site=0,taken_test=0;CHECK(discover_model_view(text,taken_site,taken_test) && !taken_site);
  relative=own;CHECK(!discover_model_view(text,taken_site,taken_test) && taken_site==site && taken_test==test);
  CHECK(VirtualProtect(reinterpret_cast<void *>(site+1),4,was,&was));
  // The effect matrix builder's near push (the builder as discover_effect_element finds it): its cutoff, 0.2; elsewhere none
  const auto builder=text.find("83 EC 08 A1 ?? ?? ?? ?? 53 8B D9 55 8B 88 90 0A 00 00 56 57 8B BC 88 10 0A 00 00 41 89 88 90 0A 00 00 8A 83 0C 01 00 00 A8 01");
  CHECK(builder && discover_card_push(text,builder)==.2f && !discover_card_push(text,builder+1) && !discover_card_push(text,0));
  // The camera's widest view (VR zoom): 242, read through the camera's focal length (+0x2F4, which the game copies from
  // +0x2F8 each frame); not for another field or object, nor when what Page Down writes differs from what it compares with.
  const auto apply=text.find("A1 ?? ?? ?? ?? 85 C0 74 0C 8B 88 F8 02 00 00 89 88 F4 02 00 00");
  const auto camera=apply ? text.data_operand(apply+1) : 0;
  CHECK(camera && discover_widest_focal(text,camera,0x2f4)==242.f && !discover_widest_focal(text,camera,0x2f8) &&
      !discover_widest_focal(text,camera+4,0x2f4));
  const auto down=text.find("D8 1D ?? ?? ?? ?? DF E0 F6 C4 05 7A ?? C7 44 24 ?? 00 00 72 43 E8 ?? ?? ?? ?? 8B 54 24 ?? 52 E9");
  CHECK(down);
  DWORD wide_was=0;CHECK(VirtualProtect(reinterpret_cast<void *>(down+17),4,PAGE_EXECUTE_READWRITE,&wide_was));
  auto *wide=reinterpret_cast<float *>(down+17);*wide=243.f;CHECK(!discover_widest_focal(text,camera,0x2f4));*wide=242.f;
  CHECK(VirtualProtect(reinterpret_cast<void *>(down+17),4,wide_was,&wide_was));
 }
 {   // The game's clock: the two tick functions 0x30 apart, both and movement on the app object the divisor setter names, the
     // frame timing among the game's own code; a tick function already taken (another tool's jump in its padding) is left alone
  GameClockSites clock{};CHECK(!discover_game_clock(text,clock));
  CHECK(clock.tick[1]==clock.tick[0]+0x30 && clock.app_slot>=text.data_start && clock.app_slot<text.data_start+text.data_size);
  CHECK(text.contains(clock.move,5) && text.contains(clock.timing) && *reinterpret_cast<const uint8_t *>(clock.move)==0xA1);
  CHECK(*reinterpret_cast<const uint32_t *>(clock.tick[0]+2)==clock.app_slot && *reinterpret_cast<const uint32_t *>(clock.move+1)==clock.app_slot);
  DWORD was;CHECK(VirtualProtect(reinterpret_cast<void *>(clock.tick[1]+33),5,PAGE_READWRITE,&was));
  auto *pad=reinterpret_cast<uint8_t *>(clock.tick[1]+33);pad[0]=0xE9;
  GameClockSites taken{};CHECK(discover_game_clock(text,taken) && !taken.app_slot);
  pad[0]=0x90;CHECK(!discover_game_clock(text,taken) && taken.tick[0]==clock.tick[0]);
  CHECK(VirtualProtect(reinterpret_cast<void *>(clock.tick[1]+33),5,was,&was));
  // The searches that check a call into the tick (the characters' clock, head-look, the aura, the head fade) take the tick
  // function as the game has it, and the jump in its padding that the game's calls lead to under XIris's timing, each as the
  // function; nothing else (character shadows were once lost to XIris's own patch).
  CHECK(tick_function(text,clock.tick[0])==clock.tick[0] && tick_function(text,clock.tick[1])==clock.tick[1]);
  CHECK(!tick_function(text,clock.tick[0]+1) && !tick_function(text,0) && !tick_function(text,clock.tick[0]+33));
  CHECK(VirtualProtect(reinterpret_cast<void *>(clock.tick[0]+33),1,PAGE_READWRITE,&was));
  auto *entry=reinterpret_cast<uint8_t *>(clock.tick[0]+33);entry[0]=0xE9;
  CHECK(tick_function(text,clock.tick[0]+33)==clock.tick[0] && !tick_function(text,clock.tick[0]+34));
  entry[0]=0x90;CHECK(VirtualProtect(reinterpret_cast<void *>(clock.tick[0]+33),1,was,&was));
  // The game's calls into them: every one a `call` into one of the two (218 in the two builds checked, the game's only way in)
  const auto calls=tick_calls(text,clock.tick);printf("tick calls: %zu\n",calls.size());
  CHECK(calls.size()>=200);
  for(const auto c:calls)CHECK(text.branch(c)==clock.tick[0] || text.branch(c)==clock.tick[1]);
  // Smooth motion: every routine this client has found, each site and each tick reader checked (nothing written)
  unsigned present=0;std::string left;const unsigned found=smooth_find(text,clock.tick,present,left);
  if(found!=present)printf("smooth motion: %u of %u (%s)\n",found,present,left.c_str());
  CHECK(present>=43 && found==present);
  // Cutscenes: the local event flag (reader and cleanup agree) and the focused menu, both in the game's data
  CutsceneSites cut{};CHECK(!discover_cutscene(text,cut));
  CHECK(cut.event_flag>=text.data_start && cut.event_flag<text.data_start+text.data_size && cut.menu_focus>=text.data_start &&
        cut.menu_focus<text.data_start+text.data_size && cut.event_flag!=cut.menu_focus);
  // The waits counted in frames: all eight, the timeout's limit 3600, every slot in the game's data, the cursors' classes apart
  GameWaitSites waits{};std::string waits_missing;discover_game_waits(text,clock.app_slot,waits,waits_missing);
  if(!waits_missing.empty())printf("waits not found: %s\n",waits_missing.c_str());
  CHECK(game_waits_found(waits)==8 && waits_missing.empty() && waits.watchdog_limit==3600 && waits.shutdown);
  const auto in_data=[&](uintptr_t v){return v>=text.data_start && v<text.data_start+text.data_size;};
  CHECK(in_data(waits.watchdog) && in_data(waits.camera_grace) && in_data(waits.caret_slot) && text.contains(waits.caret_timer));
  for(int i=0;i<4;++i)CHECK(in_data(waits.cursors[i].slot) && waits.cursors[i].vtable && (i==0 || waits.cursors[i].vtable!=waits.cursors[i-1].vtable));
  GameWaitSites none{};discover_game_waits(text,0,none,waits_missing);CHECK(!none.shutdown && game_waits_found(none)==7);
  // XIris's change itself, on this copy: the game's calls sent to a jump in the padding after each tick function. The
  // functions' own 33 bytes stay as the game has them (Nameplate and TrueFPS find them by those bytes; XIris once wrote over
  // them), each call leads to the jump after the function it called, and the searches still take both as the tick function.
  // A second time finds no call left to move and changes nothing.
  uint8_t own[2][33];for(int i=0;i<2;++i)memcpy(own[i],reinterpret_cast<const void *>(clock.tick[i]),33);
  std::vector<uintptr_t> called;for(const auto c:calls)called.push_back(text.branch(c));
  const uintptr_t answer=0x70000000u;   // (never run here)
  CHECK(tick_calls_move(text,clock.tick,answer)==calls.size());
  for(int i=0;i<2;++i) {
   const auto *pad=reinterpret_cast<const uint8_t *>(clock.tick[i]+33);uint32_t to;memcpy(&to,pad+1,4);
   CHECK(!memcmp(own[i],reinterpret_cast<const void *>(clock.tick[i]),33) && pad[0]==0xE9 && uintptr_t(pad)+5+to==answer);
   CHECK(tick_function(text,clock.tick[i])==clock.tick[i] && tick_function(text,clock.tick[i]+33)==clock.tick[i]);
  }
  for(size_t i=0;i<calls.size();++i)CHECK(text.branch(calls[i])==called[i]+33);
  CHECK(tick_calls(text,clock.tick).empty());
  const std::vector<uint8_t> changed(reinterpret_cast<const uint8_t *>(text.start),reinterpret_cast<const uint8_t *>(text.start)+text.size);
  CHECK(!tick_calls_move(text,clock.tick,answer+0x100) && !memcmp(changed.data(),reinterpret_cast<const void *>(text.start),text.size));
 }
 EyeProcessor missing;
 CHECK(!discover_eye_processor(text,0,missing) && !missing.flare);
 CHECK(!discover_eye_processor(text,text.rdata_start+text.rdata_size-4,missing));
 alignas(16) float scalar_product[16]{};
 for(unsigned variant=0;variant<2;++variant) {
  EyeProcessor contract;CHECK(discover_eye_processor(text,tables[variant],contract));
  CHECK(contract.point==(variant?simd:scalar) && contract.flare==(variant?flareSSE:flare87) && contract.sse==bool(variant));
  *reinterpret_cast<uintptr_t *>(object)=tables[variant];
  auto point=reinterpret_cast<Point>(contract.point);
  auto project=reinterpret_cast<Project>(contract.flare);
  for(float z:{-4.f,0.f,4.f}) {
   alignas(16) XMFLOAT4 input{2,3,z,1},centre{},screen{};
   point(uintptr_t(object),reinterpret_cast<XMFLOAT3 *>(&centre),&view,reinterpret_cast<const XMFLOAT3 *>(&input));
   CHECK(centre.x==2 && centre.y==3 && centre.z==z);
   project(uintptr_t(object),&input,reinterpret_cast<XMFLOAT3 *>(&screen),1,&view,&projection,640,360);
   CHECK(screen.x==1920 && screen.y==-720 && screen.z==1);
  }
  // Run the actual bounds helper too: its pool and virtual matrix multiply
  // must use the selected cohort, not just a naked SSE point function.
  const auto slot=text.data_operand(contract.bounds+0x2f);CHECK(slot);
  *reinterpret_cast<uintptr_t *>(slot)=uintptr_t(object);
  for(unsigned i=0;i<32;++i)*reinterpret_cast<uintptr_t *>(object+0xa10+i*4)=uintptr_t(object+0x10+i*64);
  *reinterpret_cast<unsigned *>(object+0xa90)=0;
  alignas(16) XMFLOAT4 corners[8];
  for(unsigned i=0;i<8;++i)corners[i]={i&1?1.f:-1.f,i&2?1.f:-1.f,i&4?-3.f:-5.f,1};
  alignas(16) float rect[4]{};
  using Bounds=void(__thiscall *)(uintptr_t,float *,const XMFLOAT4 *,unsigned,const XMFLOAT4X4 *,const XMFLOAT4X4 *,float,float);
  reinterpret_cast<Bounds>(contract.bounds)(uintptr_t(object),rect,corners,8,&view,&projection,640,360);
  CHECK(rect[0]==0 && rect[1]==0 && rect[2]==1280 && rect[3]==720);
  CHECK(*reinterpret_cast<unsigned *>(object+0xa90)==0);
  // Consumer regression: production storage and vt+0x74 -> vt+0x20 thunk -> vt+0x24 -> vt+0xbc.
  // The shared rotation wrapper/thunk are NOT themselves the concrete selected matrix multiply.
  // Discover from the validated cohort table; RE numeric addresses are evidence, never lookup keys.
  const auto transpose=*reinterpret_cast<const uintptr_t *>(tables[variant]+0xbc),multiply=*reinterpret_cast<const uintptr_t *>(tables[variant]+0x20);
  const auto concrete=*reinterpret_cast<const uintptr_t *>(tables[variant]+0x24);
  CHECK(text.contains(transpose,16) && text.contains(concrete,16) && text.matches(multiply,"8B 01 FF 60 24"));
  if(variant)CHECK(text.matches(transpose,"8B 4C 24 08 8B 54 24 04 0F 28 39") && text.matches(concrete,"51 53 55 8B 6C 24 10 8B D9 56"));
  alignas(16) float input[16],output[16];for(unsigned k=0;k<16;++k)input[k]=float(k+1);
  CHECK(!matrix_faults(transpose,uintptr_t(object),output,input));
  bool equal=true;for(unsigned y=0;y<4;++y)for(unsigned x=0;x<4;++x)equal&=output[y*4+x]==input[x*4+y];CHECK(equal);
  alignas(16) uint8_t bad[16*sizeof(float)+16]{};memcpy(bad+8,input,sizeof input);
  const auto *unaligned=reinterpret_cast<const float *>(bad+8);
  CHECK(matrix_faults(transpose,uintptr_t(object),output,unaligned)==bool(variant));
  if(variant)CHECK(fault_pc==transpose+8); // actual MOVAPS at local +6f578
  // Transpose stores use MOVLPS/MOVHPS, not MOVAPS: its destination really CAN be unaligned.
  CHECK(!matrix_faults(transpose,uintptr_t(object),reinterpret_cast<float *>(bad+8),input));
  memcpy(bad+8,input,sizeof input);
  CHECK(!matrix_faults(multiply,uintptr_t(object),output,input,&view._11));
  if(!variant)memcpy(scalar_product,output,sizeof output);CHECK(!memcmp(output,scalar_product,sizeof output));
  CHECK(matrix_faults(multiply,uintptr_t(object),output,unaligned,&view._11)==bool(variant));
  if(variant)CHECK(fault_pc==transpose+8);
  CHECK(matrix_faults(multiply,uintptr_t(object),reinterpret_cast<float *>(bad+8),input,&view._11)==bool(variant));
  if(variant)CHECK(fault_pc>concrete && fault_pc<concrete+0x300);
  memcpy(bad+8,input,sizeof input);
  CHECK(!matrix_faults(multiply,uintptr_t(object),output,&view._11,unaligned));CHECK(!memcmp(output,scalar_product,sizeof output));
  printf("%s transpose +%x / multiply +%x: misaligned first source and multiply destination %s; transpose output/second multiply source accepted\n",variant?"SSE":"x87",unsigned(transpose-uintptr_t(mem)),unsigned(concrete-uintptr_t(mem)),variant?"caught (expected +6f578 / MOVAPS store)":"accepted (scalar)");
  // Allocate the EXACT production snapshot/container, cross many heap nodes and exercise its native matrices.
  EyeHaloQueue halos(257);
  for(auto &halo:halos) {
   CHECK((uintptr_t(halo.element)&15)==0 && (uintptr_t(halo.element+0x60)&15)==0 && (uintptr_t(halo.element+0xa0)&15)==0);
   auto *from=halo.element+0x60+(force_bad && variant?8:0);memcpy(from,input,sizeof input);
   const bool fault=matrix_faults(multiply,uintptr_t(object),reinterpret_cast<float *>(halo.element+0xa0),reinterpret_cast<float *>(from),&view._11);
   if(fault)printf("production halo multiply fault +%x (forced legacy layout=%u)\n",unsigned(fault_pc-uintptr_t(mem)),force_bad);
   CHECK(!fault); // --misaligned-halo MUST fail on real +6f578 through the native consumer's multiply chain
   CHECK(!memcmp(halo.element+0xa0,scalar_product,sizeof scalar_product));
  }
  NativeFloatVector palette;
  for(unsigned bones=1;bones<=128;++bones){palette.resize(bones*16);CHECK(!(uintptr_t(palette.data())&15));
   memcpy(palette.data(),input,sizeof input);CHECK(!matrix_faults(multiply,uintptr_t(object),output,palette.data(),&view._11));}
  // Contract failures must not select a partial cohort or an arbitrary method.
  auto &method=*reinterpret_cast<uintptr_t *>(tables[variant]+0x80);const auto saved=method;
  method=contract.point;CHECK(!discover_eye_processor(text,tables[variant],missing) && !missing.point);method=saved;
  printf("%s native point +%x, flare +%x and bounds +%x executed: aligned matrices, padded input, balanced pool and stack ABI OK\n",variant?"SSE":"x87",unsigned(uintptr_t(point)-uintptr_t(mem)),unsigned(uintptr_t(project)-uintptr_t(mem)),unsigned(contract.bounds-uintptr_t(mem)));
 }
 printf("PASS %u checks (isolated native arithmetic; NOT a game test)\n",checks);
}
