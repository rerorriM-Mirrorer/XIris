#include "../src/native/body_fade_math.hpp"
#include "../src/native/body_glow.hpp"
#include <cstdio>
#include <cstring>
#include <limits>
#include <cstdlib>
using namespace xi12::native;
static unsigned checks=0;
static void check(bool value,const char *name){++checks;if(!value){std::printf("FAIL %s\n",name);std::exit(1);}}
int main(){
    BodyNearInput in;
    auto at=[&](float h,float y=0){return body_near(in,{h,y,0});};
    check(at(1)==1,"outside");check(at(.5f)==1,"outer");check(at(.2f)==0,"inner");check(at(0)==0,"inside");
    check(std::abs(at(.35f)-.5f)<1e-6f,"partial");check(body_draw_alpha(1,at(.35f))==79 || body_draw_alpha(1,at(.35f))==80,"native ramp truncation");
    check(at(0,1)==0,"point above eye ignores height");check(at(0,-1)==1,"eye above point early-return");
    in.half=true;check(at(0)==.5f,"half overrides zero");check(at(0,-1)==1,"height early-return bypasses tail");
    in.no_fade=true;check(at(0)==1,"caller override after half");in.no_fade=false;in.half=false;
    in.blocked=true;check(at(1)==0,"blocked");in.half=true;check(at(1)==.5f,"half after blocked");
    in={};in.fishing=true;in.fishing_distance=.5f;check(at(1)==0,"fishing inside");
    in.fishing_distance=1.75f;check(std::abs(at(1)-.5f)<1e-6f,"fishing partial");
    in.fishing_distance=2.5f;check(at(1)==1,"fishing outside");
    in={};body_near_size(in,.5,true);check(in.outer==.5f && in.inner==.2f,"default size boundary");
    body_near_size(in,2,false);check(in.outer==.5f,"size chunk required");
    body_near_size(in,2,true);check(in.outer==2 && in.inner==1.6f,"large native radii");
    check(at(1)==0,"large inside");check(std::abs(at(1.8f)-.5f)<1e-6f,"large partial");check(at(2)==1,"large leaving");
    in={};in.scalar=.5f;check(at(1)==.5f,"authored model alpha");check(body_draw_alpha(1,at(1))==80,"native authored alpha scaling");
    check(body_draw_alpha(.5f,1)==64,"arrival");check(body_draw_alpha(0,1)==0,"arrival zero");
    check(body_draw_alpha(1,.8f)==128,"near plateau");check(body_draw_alpha(1,0)==0,"near zero");
    check(body_draw_alpha(2,1)==128,"cap");check(body_draw_alpha(1,std::numeric_limits<float>::quiet_NaN())==0,"NaN");
    check(body_draw_alpha(std::numeric_limits<float>::infinity(),0)==0,"zero times infinity");
    // The glow: the game's own pixels at 1 024 x 768, the same share of the height on any other screen.
    {
        const auto near_to=[](double a,double b){return std::abs(a-b)<1e-3;};
        const float lens=1.8229f;   // the game's camera (_22); _11 is that over the screen's shape
        float s[2];
        glow_shift(3.125,.5,lens*3/4,lens,lens,s);
        check(near_to(s[0]*1024,std::sin(.5)*3.125) && near_to(s[1]*768,std::cos(.5)*3.125),"the game's pixels at 1024 x 768");
        glow_shift(3.125,.5,lens*2160/5120,lens,lens,s);
        check(near_to(s[0]*5120,std::sin(.5)*3.125*2160/768) && near_to(s[1]*2160,std::cos(.5)*3.125*2160/768),"2.8 times as many at 5120 x 2160");
        check(near_to(s[0]*4096*5120/4096,std::sin(.5)*3.125*2160/768),"a circle on the screen from a picture with pixels that are not square");
        const float narrow=s[1];
        glow_shift(3.125,.5,.9f,.8f,lens,s);
        check(near_to(s[1],narrow*.8f/lens) && near_to(s[0]/.9f*std::cos(.5),s[1]/.8f*std::sin(.5)),"an eye's wider lens: the same angle");
        uint32_t w,h;
        copy_size(1024,768,w,h);check(w==256 && h==256,"the game's small picture at 1024 x 768");
        copy_size(5120,2160,w,h);check(w==1280 && h==720,"five times as fine at 5120 x 2160");
        copy_size(800,600,w,h);check(w==256 && h==256,"never coarser than the game's");
    }
    {   // the target flash (issue 98): t / 20 rising from 40, (40 - t) / 20 falling, eased, only while the game's routine ran
        auto bits=[](float f){uint32_t u;std::memcpy(&u,&f,4);return u;};
        check(target_flash(bits(30),bits(29),4)==.5f,"flash halfway up");
        check(target_flash(bits(20),bits(19),4)==1,"flash at its peak");
        check(std::abs(target_flash(bits(5),bits(4),4)-.15625f)<1e-6f,"flash falling, eased");
        check(std::abs(target_flash(bits(38),bits(37),4)-.028f)<1e-6f,"flash starting softly");
        check(target_flash(bits(30),bits(30),4)==0,"timer still: no flash");
        check(target_flash(bits(12),bits(40),0)==0,"just selected: the timer starts at 40");
    }
    std::printf("body fade: %u checks passed\n",checks);
}
