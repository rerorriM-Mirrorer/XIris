#include "vr_camera_math.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
using namespace DirectX;
using xi12::native::vr_level_from_camera;
static unsigned checks;
static void equal(FXMMATRIX a, CXMMATRIX b) {
    XMFLOAT4X4 x,y; XMStoreFloat4x4(&x,a); XMStoreFloat4x4(&y,b);
    for(unsigned i=0;i<16;++i) if(std::abs((&x._11)[i]-(&y._11)[i])>0.00002f) std::abort();
    ++checks;
}
int main() {
    for(float pitch : {-1.f,-.7f,-.3f,0.f,.3f,.7f,1.f}) {
        // Orbit about the character, not a translated stationary camera.
        const auto camera = XMMatrixTranslation(0,0,8)*XMMatrixRotationX(pitch)*XMMatrixTranslation(4,-2,6);
        const auto view = XMMatrixInverse(nullptr,camera);
        XMFLOAT4X4 v; XMStoreFloat4x4(&v,view);
        const auto normal = vr_level_from_camera(v._22,v._23,false);
        equal(view*normal,view); // exact VR-C default, game pitch retained
        for(float yaw : {-1.1f,0.f,.8f}) {
            const auto head=XMMatrixRotationRollPitchYaw(.13f,yaw,.1f)*XMMatrixTranslation(.12f,.08f,-.03f);
            const auto eye=XMMatrixTranslation(-.032f,0,0)*head;
            const auto expected=view*XMMatrixInverse(nullptr,eye);
            equal(view*normal*XMMatrixInverse(nullptr,eye),expected);
            // Optional follow is a change of traversal basis, cancelled in the eyes.
            const auto reference=view*normal*XMMatrixInverse(nullptr,head);
            equal(reference*head*XMMatrixInverse(nullptr,eye),expected);
        }
        const auto level=vr_level_from_camera(v._22,v._23,true);
        const auto up=XMVector3TransformNormal(XMVectorSet(v._21,v._22,v._23,0),level);
        if(std::abs(XMVectorGetZ(up))>0.00001f) std::abort();
        ++checks;
    }
    // Zoom: a point `ahead` in front of the game camera (FFXI looks along -z) is `zoom` times nearer to the moved eyes, so
    // it looks `zoom` times bigger; no zoom, zooming out, or nothing ahead leaves the eyes at the game's camera.
    using xi12::native::vr_zoom_forward;
    for(float zoom : {1.25f,2.55f,4.f}) for(float ahead : {2.f,6.f,15.f}) {
        const auto moved=XMMatrixTranslation(0,0,vr_zoom_forward(zoom,ahead));
        const float z=XMVectorGetZ(XMVector3TransformCoord(XMVectorSet(0,.4f,-ahead,1),moved));
        if(std::abs(-ahead/z-zoom)>0.0001f) std::abort();
        ++checks;
    }
    for(float zoom : {1.f,.69f,0.f,-1.f,NAN,INFINITY}) { if(vr_zoom_forward(zoom,6)!=0) std::abort(); ++checks; }
    for(float ahead : {0.f,-3.f,NAN}) { if(vr_zoom_forward(2.55f,ahead)!=0) std::abort(); ++checks; }
    std::printf("VR camera: %u orbit/head/follow/optional-level/zoom checks passed\n",checks);
}
