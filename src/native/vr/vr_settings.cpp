#include "vr_settings.hpp"
#include "command_file.hpp"
#include <windows.h>
#include <atomic>
#include <mutex>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <cstring>
#include <cstddef>
namespace xi12::native {
namespace {
struct Entry{const char *name;size_t offset;float low,high;bool integral;};
#define OPTION(name,low,high,integral) {#name,offsetof(VrOptions,name),low,high,integral}
constexpr Entry entries[]={
    OPTION(ui_dist,.5f,5.f,false),OPTION(ui_size,20,140,false),OPTION(ui_down,-60,60,false),
    OPTION(labelscale,.25f,3,false),OPTION(cursorscale,.25f,3,false),
    OPTION(level,0,1,true),OPTION(follow,0,1,true),OPTION(scale,.25f,1.5f,false),
    OPTION(menu_width,640,7680,true),OPTION(menu_height,480,4320,true),OPTION(zoom,0,1,true)};
#undef OPTION
std::mutex mutex;
std::atomic<uint32_t> revision{0};
std::atomic<uint32_t> debug_skip{0}, hud_hide{0};
VrOptions current;
std::wstring filename;
CommandFile commands;
float &field(VrOptions &o,const Entry &e){return *reinterpret_cast<float *>(reinterpret_cast<char *>(&o)+e.offset);}
bool valid(float v,const Entry &e){return std::isfinite(v) && v>=e.low && v<=e.high && (!e.integral || std::trunc(v)==v);}
std::wstring wide(const char *p){return std::wstring(p,p+std::strlen(p));}
void changed(){current.revision=revision.fetch_add(1,std::memory_order_release)+1;}
bool save(){
    for(const auto &e:entries){wchar_t text[64];swprintf_s(text,L"%.7g",double(field(current,e)));
        if(!WritePrivateProfileStringW(L"vr",wide(e.name).c_str(),text,filename.c_str()))return false;}
    return true;
}
}
void vr_settings_init(const std::wstring &path,const VrOptions &defaults,const std::wstring &command_path){
    std::lock_guard<std::mutex> lock(mutex);filename=path;
    commands.open(command_path);current=defaults;
    for(const auto &e:entries){
        wchar_t text[64];GetPrivateProfileStringW(L"vr",wide(e.name).c_str(),L"",text,64,filename.c_str());
        wchar_t *end;const float value=std::wcstof(text,&end);
        if(end!=text && *end==0 && valid(value,e))field(current,e)=value;
    }
    changed();
}
bool vr_settings_poll(VrOptions &cached){
    // Optional standalone channel: one atomically-renamed command at a time.
    // Only the render thread polls; exported calls remain immediate/mutex guarded.
    if(char line[256];commands.claim(line)) commands.answer(line[0] && xi12_vr_command(line)!=0);
    if(cached.revision==revision.load(std::memory_order_acquire))return false;
    std::lock_guard<std::mutex> lock(mutex);cached=current;return true;
}
}
namespace xi12::native { uint32_t vr_debug_skip(){return debug_skip.load(std::memory_order_relaxed);}
uint32_t vr_hud_hidden(){return hud_hide.load(std::memory_order_relaxed);} }
extern "C" int __cdecl xi12_vr_settings(xi12::native::VrOptions *out,unsigned bytes){
    using namespace xi12::native;if(!out || bytes!=sizeof *out)return 0;
    std::lock_guard<std::mutex> lock(mutex);if(filename.empty())return 0;*out=current;return 1;
}
extern "C" int __cdecl xi12_vr_command(const char *line){
    using namespace xi12::native;if(!line || strnlen(line,256)==256)return 0;
    char name[32]{},extra[2]{};float value=0;
    const int count=std::sscanf(line,"%31s %f %1s",name,&value,extra);
    std::lock_guard<std::mutex> lock(mutex);if(filename.empty())return 0;
    if(count==1){
        // Exact matches also reject malformed numbers/trailing tokens.
        if(std::strcmp(line,"save")==0)return save();
        if(std::strcmp(line,"recenter")==0){++current.recenter;changed();return 1;}
        if(std::strcmp(line,"restart")==0){++current.restart;changed();return 1;}
        return 0;
    }
    if(count!=2)return 0;
    if(std::strcmp(name,"hud_hide")==0){
        if(!(value>=0 && value<=127 && std::trunc(value)==value))return 0;
        hud_hide.store(uint32_t(value),std::memory_order_relaxed);return 1;
    }
#ifdef XI12_SCENE_DEBUG
    // Measurement switches (inspection build only; nothing in the normal build reads them as anything but 0).
    if(std::strcmp(name,"debugskip")==0){
        if(!(value>=0 && value<=63 && std::trunc(value)==value))return 0;
        debug_skip.store((debug_skip.load(std::memory_order_relaxed)&0xffff0000u)|uint32_t(value),std::memory_order_relaxed);return 1;
    }
    if(std::strcmp(name,"debugclass")==0){
        if(!(value>=0 && value<=63 && std::trunc(value)==value))return 0;
        debug_skip.store((debug_skip.load(std::memory_order_relaxed)&0xffffu)|(uint32_t(value)<<16),std::memory_order_relaxed);return 1;
    }
#endif
    for(const auto &e:entries)if(std::strcmp(name,e.name)==0){
        if(!valid(value,e))return 0;
        if(field(current,e)!=value){field(current,e)=value;changed();}return 1;
    }
    return 0;
}
