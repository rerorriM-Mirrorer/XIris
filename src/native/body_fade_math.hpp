#pragma once
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace xi12::native {
struct BodyNearInput {
    std::array<float,3> point{};
    float outer=.5f,inner=.2f,scalar=1;
    bool blocked=false,fishing=false,half=false,no_fade=false;
    float fishing_distance=0;
};
inline void body_near_size(BodyNearInput &in,double measured_outer,bool size_chunk) {
    if(measured_outer>.5 && size_chunk){in.outer=float(measured_outer);in.inner=float(double(in.outer)-double(.4f));}
}
// Native near-camera cylinder, including its asymmetric height test and early return.
// Subtract/multiply outputs and the saved horizontal distance are single precision in the native routine.
inline float body_near(const BodyNearInput &in,const std::array<float,3> &eye) {
    float d[3],s[3];
    for(unsigned i=0;i<3;++i){d[i]=in.point[i]-eye[i];s[i]=d[i]*d[i];}
    if(in.point[1]<eye[1])s[1]=0;
    const double horizontal=std::sqrt(double(s[0])+s[2]);
    const float saved_horizontal=float(horizontal);
    double result=in.scalar;
    bool tail=true;
    if(horizontal<in.outer) {
        if(std::sqrt(double(s[1]))>in.outer)tail=false; // native early return, before non-camera tail
        else if(saved_horizontal<in.inner)result=0;
        else result=float((double((std::max)(saved_horizontal,0.f))-in.inner)/(double(in.outer)-in.inner)*result);
    }
    if(tail) {
        if(in.blocked)result=0;
        if(in.fishing && in.fishing_distance<2.5f)
            result=in.fishing_distance<1.f?0:float((double((std::max)(in.fishing_distance,0.f))-1)*double(2.f/3.f)*result);
        if(in.half)result=.5f;
        if(result>1)result=1;
    }
    return in.no_fade?1.f:float(result); // caller's override is after the entire native producer
}
// x87 compares: an unordered (NaN) near fade takes the scaled branch, an unordered product is kept (and draws
// nothing), only a product above 1 is capped.
inline uint8_t body_draw_alpha(float arrival,float near_camera) {
    double p=!(near_camera>=.8f)?double(near_camera)*1.25:1.;p*=arrival;
    if(p>1)p=1;
    if(!(p>double(1e-4f)))return 0;
    return uint8_t(int(128.*p));
}
// The target flash's strength (0 to 1), as the game's light routine draws it (0x100CB4F0 in the local client): while
// it runs it counts its timer (actor +0x844, a float) down from 40 and pulls the flat light toward 220 by t / 20 rising,
// then (40 - t) / 20 falling, t the timer as it found it. A timer that moved ran it; one just started (selection bit 4
// newly set) was at 40: no flash yet. Eased (smoothstep): the game's timing and peak, without its straight line's
// corners, which show at our frame rate.
inline float target_flash(uint32_t pulse_before,uint32_t pulse_after,uint32_t selection_before) {
    if(pulse_after==pulse_before || !(selection_before&4))return 0;
    float t;std::memcpy(&t,&pulse_before,sizeof t);
    const float f=std::clamp((t<=20.f ? t : 40.f-t)*.05f,0.f,1.f);
    return f*f*(3-2*f);
}
} // namespace xi12::native
