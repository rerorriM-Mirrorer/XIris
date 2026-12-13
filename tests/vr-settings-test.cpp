#include "vr_settings.hpp"
#include <windows.h>
#include <cstdio>
#include <cmath>
using namespace xi12::native;
int main(){
    unsigned checks=0;
#define CHECK(x) do{++checks;if(!(x)){std::printf("FAIL %d: %s\n",__LINE__,#x);return 1;}}while(0)
    wchar_t temp[MAX_PATH];CHECK(GetTempPathW(MAX_PATH,temp));
    const auto file=std::wstring(temp)+L"xi12-vr-settings-"+std::to_wstring(GetCurrentProcessId())+L".ini";
    // (a file left by an earlier run with the same process id would give its saved values instead of the defaults)
    DeleteFileW(file.c_str());DeleteFileW((file+L".command.done").c_str());DeleteFileW((file+L".command.result").c_str());
    vr_settings_init(file);VrOptions o;
    CHECK(vr_settings_poll(o));CHECK(!vr_settings_poll(o));
    CHECK(o.ui_dist==1.5f && o.ui_size==70 && o.ui_down==10 && o.level==0 && o.follow==0 && o.zoom==1 && o.scale==1);
    CHECK(!xi12_vr_settings(nullptr,sizeof o));CHECK(!xi12_vr_settings(&o,sizeof(o)-1));
    const char *bad[]={"","unknown 1","ui_dist .49","ui_dist 5.01","ui_size 0","ui_down 90","labelscale 0","cursorscale 4",
        "follow .5","level 2","zoom .5","zoom 2","scale nan","scale inf","scale .1","scale 2","menu_width 639","menu_height 800.5",
        "ui_dist 2 junk","ui_dist 2junk","restart garbage","save extra","recenter 1"};
    for(auto s:bad)CHECK(!xi12_vr_command(s));
    const char *good[]={"ui_dist .5","ui_dist 5","ui_dist 2.25","ui_size 90","ui_down -20","labelscale 1.2","cursorscale 1.5",
        "follow 1","level 1","zoom 0","scale .75","menu_width 1920","menu_height 1080"};
    for(auto s:good)CHECK(xi12_vr_command(s));
    CHECK(xi12_vr_settings(&o,sizeof o));CHECK(o.ui_dist==2.25f && o.scale==.75f && o.menu_width==1920);
    const auto revision=o.revision;
    CHECK(xi12_vr_command("recenter"));CHECK(xi12_vr_command("restart"));CHECK(vr_settings_poll(o));
    CHECK(o.recenter==1 && o.restart==1 && o.revision==revision+2);
    CHECK(xi12_vr_command("save"));
    vr_settings_init(file);CHECK(xi12_vr_settings(&o,sizeof o));
    CHECK(o.ui_dist==2.25f && o.labelscale==1.2f && o.cursorscale==1.5f && o.follow==1 && o.level==1 && o.zoom==0 && o.menu_height==1080);
    CHECK(o.recenter==0 && o.restart==0);
    CHECK(WritePrivateProfileStringW(L"vr",L"ui_dist",L"nan",file.c_str()));
    CHECK(WritePrivateProfileStringW(L"vr",L"menu_width",L"8192",file.c_str()));
    vr_settings_init(file);CHECK(xi12_vr_settings(&o,sizeof o));CHECK(o.ui_dist==1.5f && o.menu_width==3440 && o.scale==.75f);
    const auto channel=file+L".command";
    vr_settings_init(file,{},channel);
    if(FILE *f=_wfopen((channel+L".new").c_str(),L"wb")){fputs("ui_dist 3.25\n",f);fclose(f);}else CHECK(false);
    CHECK(MoveFileExW((channel+L".new").c_str(),channel.c_str(),MOVEFILE_REPLACE_EXISTING));
    CHECK(vr_settings_poll(o));CHECK(o.ui_dist==3.25f);
    CHECK(GetFileAttributesW((channel+L".done").c_str())!=INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW((channel+L".result").c_str())!=INVALID_FILE_ATTRIBUTES);
    if(FILE *f=_wfopen(channel.c_str(),L"wb")){fputs("scale 9\n",f);fclose(f);}else CHECK(false);
    Sleep(260);CHECK(!vr_settings_poll(o));CHECK(o.scale==.75f);
    char result[32]{};if(FILE *f=_wfopen((channel+L".result").c_str(),L"rb")){fread(result,1,sizeof(result)-1,f);fclose(f);}else CHECK(false);
    CHECK(std::strcmp(result,"rejected\n")==0);
    for(const auto &f:{file,channel+L".done",channel+L".result"}) DeleteFileW(f.c_str());
    std::printf("VR settings: %u range/ABI/command/request/persistence/standalone-channel checks passed\n",checks);
    return 0;
}
