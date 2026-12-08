#include "scenery_renderer.hpp"
#include "lamps.hpp"
#include "xi.hpp"
#include "pipeline.hpp"
#include "rt_assets.hpp"
#include "look_motion.hpp"
#include "look_settings.hpp"
#include <d3dcompiler.h>
#include <algorithm>
#include <cfloat>
#include <cstddef>

namespace xi12::native {
using namespace DirectX;
using Microsoft::WRL::ComPtr;
namespace {
// Packed equations follow the original VS1.1/PS1.1 programs; fixed-function
// keeps its vertex clamp, MODULATE2X color and MODULATE4X alpha ordering.
constexpr char shader[] = R"(
struct PointLight { float4 position; float4 diffuse; float4 attenuation; float4 ambient; };
cbuffer Object : register(b0) {
 row_major float4x4 world_to_clip; row_major float4x4 normal_matrix;
 row_major float4x4 world_to_view;
 float4 direction; float4 diffuse; float4 ambient; float4 material;
 float4 direction2; float4 diffuse2; float4 fog_color; float4 fog_params;
 float4 shadow_flags; float4 half_pixel;
 PointLight points[4];
 float4 own;        // our own sun light: toward the celestial light (view space, unit); w the tangent frame's handedness
 float4 own_view;   // x: the "sun only" view (the term is our light alone); y: the rounded-rock mode, 1 flat, 0 round;
                    // z: the painted colours' shade taken out (0 none to 1 all); w: this draw adds our light (its own light is not the zone's)
 float4 own_color;  // for a draw that adds it: the zone's sun or moon colour (the game's, tinted); w (every draw):
                    // round rock's cut softened, 0 by the true face to 1 by the smooth normal
 float4 own_local;  // ... and the way toward it in the piece's own space (unit; the bump path's normals live there)
 float4 bounce;     // bounce light: x on; y the meters' light scaled; z the least light, as a share of the ambient; w: their light alone (a check)
 row_major float4x4 view_to_world;   // ... the main view's space to the world's (row vectors)
 float4 bounce_grid[3];              // ... each grid's first cell and its meter spacing (look_bounce_read.hlsli)
 float4 bounce_middle;               // ... the point the grids are centred on; w: cells up or down to each grid's middle
 float4 closed;     // closed-in places (with bounce light): x the open sky's edge (bounce_closed; 0: off), y how much of the
                    // game's light is kept there (the indoor dial), w: the check view's open sky edge (0: off)
 float4 least;      // bounce light: the least light anywhere, a colour (minimum brightness; 0 none), meters or not
 float4 maps;       // material maps (material_maps.hpp): x their tilt's strength on this draw (0: none); y the check view:
                    // 1 maps, 2 missing from pack, 3 + class for labelled scenery (class 0 unassigned). z is its roughness byte.
};
Texture2D base_map : register(t0); Texture2D normal_map : register(t1);
Texture2D mat_normal : register(t2); Texture2D mat_rm : register(t3);   // the material maps (empty views without)
SamplerState sampler0 : register(s0); SamplerState sampler1 : register(s1);
)" R"(
// Bounce light: the helper's light meters, and how they are read (the same
// text the helper reads them with).
Texture2D<float4> bounce_light : register(t36); Texture2D<float2> bounce_reach : register(t37);
SamplerState bounce_linear : register(s5);
)"
#include "look_bounce_read.inc"
R"(
struct Input { float3 p:POSITION; float3 n:NORMAL; float4 color:COLOR; float2 uv:TEXCOORD0; float3 t:TANGENT; };
struct Vertex { float4 p:SV_Position; float4 color:COLOR; float2 uv:TEXCOORD0; float3 tangent_light:TEXCOORD1;
 float3 direct:TEXCOORD2; float3 indirect:TEXCOORD3; float fog:TEXCOORD4;
 float3 add:TEXCOORD15;   // a draw that adds our sun or moon (own_view.w): its smooth share of it, else 0
 float3 view_at:BOUNCE0; float3 view_n:BOUNCE1;   // the point and the piece's own normal in the view's space (bounce light)
 float clip_w:BOUNCE2;   // the clip w (a cut-out's own card, ps_sun_cut)
 float3 kept:BOUNCE3;    // closed-in places: the game's light, its ambient and the zone's light at the dial (closed.y);
                         // plain: all of it (as `direct`), bump: what `indirect` holds
};
Vertex vs_main(Input v) {
 Vertex o; o.p=mul(float4(v.p,1),world_to_clip); o.color=v.color.bgra; o.uv=v.uv;
 float fd=material.x>.5 ? o.p.w : abs(mul(float4(v.p,1),world_to_view).z);
 o.fog=fog_params.z>.5 ? saturate((fog_params.y-fd)/(fog_params.y-fog_params.x)) : 1;
 float3 local=0;
 float3 point_position=material.x>.5 ? v.p : mul(float4(v.p,1),world_to_view).xyz;
 float3 point_normal=material.x>.5 ? v.n : mul(float4(v.n,0),normal_matrix).xyz;
 if(material.x<.5 && fog_params.w>.5 && dot(point_normal,point_normal)>0) point_normal=normalize(point_normal);
 for(uint i=0;i<(uint)material.w;++i) {
  if(material.x<.5 && points[i].position.w<0) {
   local+=points[i].diffuse.rgb*max(dot(point_normal,-points[i].position.xyz),0)+points[i].ambient.rgb;
   continue;
  }
  float3 delta=points[i].position.xyz-point_position; float d2=dot(delta,delta);
  if(d2>0 && d2<=points[i].position.w) {
   float inv=rsqrt(d2), ndl=max(dot(delta,point_normal)*inv,0);
   float3 contribution;
   if(material.x>.5) contribution=points[i].diffuse.rgb*points[i].diffuse.w*ndl/d2;
   else {
    float den=dot(points[i].attenuation.xyz,float3(1,sqrt(d2),d2)); float att=den>0 ? rcp(den) : 1;
    contribution=(points[i].diffuse.rgb*ndl+points[i].ambient.rgb)*att;
   }
   local+=contribution;
  }
 }
 if(material.x>.5) {
  // The original does not normalize these vectors. COLOR1 clamps at the VS output.
  float3 tl=float3(dot(v.t,direction.xyz),dot(cross(v.n,v.t),direction.xyz),dot(v.n,direction.xyz));
  o.tangent_light=saturate(tl*.5+.5);
  o.direct=diffuse.rgb*o.color.rgb; o.indirect=(ambient.rgb+local)*o.color.rgb;
  o.kept=(ambient.rgb*closed.y+local)*o.color.rgb;
 } else {
  float3 n=point_normal;
  float3 d=diffuse.rgb*max(dot(n,-direction.xyz),0);
  float3 d2=diffuse2.rgb*max(dot(n,-direction2.xyz),0);
  o.direct=saturate((ambient.rgb+d+d2+local)*o.color.rgb);
  o.indirect=saturate((ambient.rgb+d*(1-shadow_flags.z)+d2*(1-shadow_flags.w)+local)*o.color.rgb);
  o.kept=saturate((ambient.rgb*closed.y+d*lerp(1,closed.y,shadow_flags.z)+d2*lerp(1,closed.y,shadow_flags.w)+local)*o.color.rgb);
  o.tangent_light=0;
 }
 // A piece whose own light is not the zone's (a covered area's) keeps that light and adds our sun or moon: its smooth
 // share, from the piece's own normals as the game would light it.
 o.add=0;
 if(own_view.w>.5) o.add=own_color.rgb*max(material.x>.5 ? dot(v.n,own_local.xyz) : dot(point_normal,own.xyz),0)*o.color.rgb;
 o.view_at=mul(float4(v.p,1),world_to_view).xyz; o.view_n=mul(float4(v.n,0),world_to_view).xyz;
 o.clip_w=o.p.w;
 o.p.xy+=half_pixel.xy*o.p.w;
 return o;
}
// The pixel's colour with the celestial light's visibility given; `shadowed`: the same with that light taken away
// entirely (the ray-traced sun's term is the difference; ps_main never uses it, and the compiler drops it there).
// `added`: our sun or moon on a draw that adds it (own_view.w), in the colour only; such a draw's own light is not the
// celestial one, so the bump path's stays in `shadowed` too (the plain path's already does: its z and w are 0).
// Bounce light: where the helper's light meters know this pixel's place, their light takes the place of the game's flat
// ambient, and is never less than the share of that ambient kept as the least light (`swap`, added wherever the ambient
// was), nor than the least light anywhere (`least`: minimum brightness, of the zone's ambient, where the meters are or
// not). Asked for with the piece's own smooth normal, bent by its relief where given (`lit_n`; its true face where that
// normal looks away from it), from a point lifted off the true face.
// Closed-in places (closed.x): where the meters around a piece see no
// open sky (a lift car under the Metalworks' roof, the Eldieme Necropolis, Fei'Yin) it keeps the game's light as the
// game gives it: nothing traced (no sun or moon of ours added either), no meters' light in the ambient's place, its
// ambient and the zone's light at the indoor dial (closed.y). Our lamps come on top. Between open and closed the two
// blend, the traced light's share (the term) with them.
// `cutout`: the program may draw a cut-out (material.y); ps_sun_own never does, and without the test that could discard
// its pixels the card can test depth before shading.
// `own_bump`: a bump piece's normal in the game's tangent frame from the material maps (w 1; ps_sun_own), in place of the
// game's own bump map (w 0). `lit_n`: the normal the meters are asked with, bent by the piece's relief (ps_sun_own's
// rn; 0: the smooth one).
float4 shade(Vertex v,float visibility,out float3 shadowed,float3 added,bool cutout,float4 own_bump,float3 lit_n) {
 float4 texel=(material.x<.5 && material.z<.5) ? float4(0,0,0,1) : base_map.Sample(sampler0,v.uv);
 float3 face=cross(ddy(v.view_at),ddx(v.view_at)),swap=0,alone=0;   // (the slopes outside the branch)
 float inside=0,no_sky=0;
 [branch] if(bounce.x>.5) {
  face=dot(face,face)>0 ? normalize(face) : -normalize(v.view_at);
  if(dot(face,v.view_at)>0) face=-face;
  float3 n=dot(lit_n,lit_n)>0 ? lit_n : dot(v.view_n,v.view_n)>0 ? normalize(v.view_n) : face;
  if(dot(n,face)<0) n=face;
  float sky;
  const float4 met=bounce_read(mul(float4(v.view_at,1),view_to_world).xyz,normalize(mul(float4(n,0),view_to_world).xyz),
                               normalize(mul(float4(face,0),view_to_world).xyz),sky);
  alone=met.rgb*bounce.y;
  swap=(max(alone,max(met.a*bounce.z*ambient.rgb,least.rgb))-met.a*ambient.rgb)*v.color.rgb;
  if(closed.x>0) inside=bounce_closed(met,sky,closed.x);
  if(closed.w>0) no_sky=bounce_closed(met,sky,closed.w);
 }
 float3 rgb,rgb0=2*texel.rgb*(material.x>.5 ? v.indirect+swap : saturate(v.indirect+swap)),kept;
 if(material.x>.5) {
  float3 n=normal_map.Sample(sampler1,v.uv).xyz*2-1;
  if(own_bump.w>.5) n=own_bump.xyz;
  const float3 lit=v.direct*saturate(dot(n,v.tangent_light*2-1));
  rgb=2*texel.rgb*(lit*visibility+v.indirect+added+swap);
  if(own_view.w>.5) rgb0=2*texel.rgb*(lit+v.indirect+swap);
  kept=2*texel.rgb*(lit*lerp(1,closed.y,shadow_flags.z)+v.kept);
 } else {
  rgb=2*texel.rgb*saturate(lerp(v.indirect,v.direct,visibility)+added+swap);
  kept=2*texel.rgb*saturate(v.kept);
 }
 [branch] if(inside>0) { rgb=lerp(rgb,kept,inside); rgb0=lerp(rgb0,kept,inside); }
 float4 color=saturate(float4(rgb,4*texel.a*v.color.a));
 if(cutout && material.y>.5) clip(floor(color.a*255+.5)-96.5);
 color.rgb=lerp(fog_color.rgb,color.rgb,saturate(v.fog));
 shadowed=lerp(fog_color.rgb,saturate(rgb0),saturate(v.fog));
 if(bounce.w>.5) color.rgb=shadowed=saturate(alone);   // the check view: the meters' light alone, as on a white surface
 // The check view of where no sky is seen: violet by how closed in, at the closed-in rule's edge or the fill's.
 if(closed.w>0) color.rgb=shadowed=lerp(color.rgb,float3(.75,.2,.9),.7*no_sky);
 return color;
}
float4 ps_main(Vertex v):SV_Target {
 float3 shadowed;
 return shade(v,1,shadowed,0,true,0,0);
}
)" R"(
// The ray-traced sun: today's colour in full light, and beside it the
// celestial light's share of it (where this surface receives that light: shadow_flags.y) and this surface's depth as
// the depth buffer gets it (its depth bias in half_pixel.z), so the helper can tell it is still the surface shown. A
// ground layer (a blended scenery surface: the game's layer, drawn without depth writes and with its layer bias, on its
// own scenery) blends its share over the share below by its alpha, as it blends its colour, and the
// helper traces the ground under it; a transport's blended layers keep only the share below. Negated on a cut-out
// while trees and fences cast (half_pixel.w): the helper traces those pixels from their own point.
struct SunOut { float4 color:SV_Target0; float4 term:SV_Target1; float depth:SV_Target2; };
SunOut ps_sun(Vertex v) {
 SunOut o; float3 shadowed;
 o.color=shade(v,1,shadowed,v.add,true,0,0);   // a cut-out that adds our light: its smooth share (v.add), traced from its point
 o.term=float4(shadow_flags.y>.5 || own_view.w>.5 ? max(o.color.rgb-shadowed,0) : 0,o.color.a);
 o.depth=v.p.z+half_pixel.z;
 if(half_pixel.w>.5) o.depth=-o.depth;
 return o;
}
#ifdef XI12_OWN
// Our own sun and moon light, for our scenery that is not a cut-out: the
// celestial light's share of each pixel comes from the surface's true face, so a face turned from the light gets none and
// the helper's ray, from the exact point, decides the rest. Ambient, the zone's other light, lamps and fog stay the game's.
// Beside it the depth (the depth buffer's own value: SV_Position.z already carries the draw's bias, pipeline.cpp) and the
// surface the helper starts its ray from (the exact clip w; the true face normal).
struct OwnVertex { Vertex v; float4 at:TEXCOORD12; float3 tangent:TEXCOORD13; float3 sun:TEXCOORD14; };
OwnVertex vs_own(Input i) {
 // The painted colours' dial (own_view.z: how much of their shade is taken out, 0 none to 1 all): a colour painted
 // darker than the game's neutral grey is brightened toward it, its hue kept; a brighter one (a glowing piece) is left
 // as it is. (The stream's order is blue, green, red: vs_main turns it.) look_bounce.hlsl's rays do the same.
 if(own_view.z>0) { const float l=2*dot(i.color.xyz,float3(.114,.587,.299)); if(l<1) i.color.xyz*=1+own_view.z*(1/max(l,.05)-1); }
 OwnVertex o; o.v=vs_main(i);
 o.at=float4(mul(float4(i.p,1),world_to_view).xyz,o.v.p.w);   // the view-space point; the clip w
 o.tangent=mul(i.t,(float3x3)world_to_view);
 // The plain path's own celestial light before its clamp (vs_main's d and d2 where they are the zone's light), for the
 // sun-only view.
 float3 n=mul(float4(i.n,0),normal_matrix).xyz;
 if(fog_params.w>.5 && dot(n,n)>0) n=normalize(n);
 o.sun=material.x>.5 ? 0 : (diffuse.rgb*max(dot(n,-direction.xyz),0)*shadow_flags.z+diffuse2.rgb*max(dot(n,-direction2.xyz),0)*shadow_flags.w)*o.v.color.rgb;
 // A bump piece that adds our light: the way toward it in the game's own tangent frame (as vs_main's tangent_light).
 if(material.x>.5 && own_view.w>.5)
  o.sun=saturate(float3(dot(i.t,own_local.xyz),dot(cross(i.n,i.t),own_local.xyz),dot(i.n,own_local.xyz))*.5+.5);
 return o;
}
// A unit vector in 16 + 16 bits, octahedral (x low, y high; look_sun.hlsl's unoct reads it).
uint oct16(float3 n) {
 n/=abs(n.x)+abs(n.y)+abs(n.z);
 const float2 e=n.z>=0 ? n.xy : (1-abs(n.yx))*float2(n.x>=0 ? 1 : -1,n.y>=0 ? 1 : -1);
 const int2 q=int2(round(clamp(e,-1,1)*32767));
 return (uint(q.x)&0xFFFF)|(uint(q.y)<<16);
}
// Material maps (material_maps.hpp): `base` tilted by the map (`tilt`: its x and y, DirectX's way, green toward +v) on a
// frame made from the screen slopes of the point (dp1, dp2) and of its uv (du1, du2): the game's meshes carry no tangents
// (Vana Client's zone.wgsl surface()). The frame's sign from the slopes' own turn against `base`, so it holds whichever
// way a face is wound or turned. No tilt: `base`.
float3 bend(float3 base,float2 tilt,float3 dp1,float3 dp2,float2 du1,float2 du2) {
 const float3 p2=cross(dp2,base),p1=cross(base,dp1);
 const float s=dot(cross(dp1,dp2),base)<0 ? -1 : 1;
 const float3 t=(p2*du1.x+p1*du2.x)*s,b=(p2*du1.y+p1*du2.y)*s;
 const float len=max(dot(t,t),dot(b,b));
 if(!(len>1e-20)) return base;
 const float k=rsqrt(len);
 return normalize(t*k*tilt.x+b*k*tilt.y+base*sqrt(max(1-dot(tilt,tilt),0)));
}
// A lamp's glass (closed.z's 4: SceneRegistry::lamp_glass) in the normal's second lowest bit: the helper's lamps light it
// evenly, whichever way it faces.
// Path tracing's fog: which of the frame's fog colours this piece is fogged toward (closed.z: 0 none of them, 1 to 3),
// in the lowest bit of each half of the lamp surface's normal (a 65 535th of its range: every reader may ignore it).
uint fog_marked(uint n) { const uint i=uint(closed.z+.5); return (n&0xFFFEFFFCu)|(i&1)|((i&4)>>1)|((i&2)<<15); }
)" R"(
struct OwnOut { float4 color:SV_Target0; float4 term:SV_Target1; float depth:SV_Target2; uint2 surface:SV_Target3; uint2 lamps:SV_Target4; float4 paint:SV_Target5; };
OwnOut ps_sun_own(OwnVertex o) {
 // The material maps' slopes and texels before any branch (they take derivatives): the map's tilt at the draw's
 // strength, less its average tilt (its last level: ground tiles laid at different turns lit each tile apart, Vana's
 // checkerboard), and never past 72 degrees. Empty views (no maps) give none.
 const float3 dp1=ddx(o.at.xyz),dp2=ddy(o.at.xyz); const float2 du1=ddx(o.v.uv),du2=ddy(o.v.uv);
 float2 tilt=(mat_normal.Sample(sampler0,o.v.uv).rg-mat_normal.SampleLevel(sampler0,o.v.uv,16).rg)*2*maps.x;
 if(dot(tilt,tilt)>.9025) tilt*=.95*rsqrt(dot(tilt,tilt));
 float map_rough=0;
 [branch] if(maps.x>0) map_rough=mat_rm.SampleGrad(sampler0,o.v.uv,du1,du2).r;
 uint2 cell=0;
 [branch] if(maps.w!=0) {
  // The base texture wraps, except for clamped scenery. The matching cell's kind stays hard (the check view); its
  // roughness blends between the four nearest cells' centres (hard, each cell showed as a square of shine on the ground).
  const float2 uv=maps.w<0 ? saturate(o.v.uv) : frac(o.v.uv);
  const int top=(int(abs(maps.w))-1)*32;
  const int2 at=min(int2(uv*32),31);
  cell.y=uint(mat_rm.Load(int3(at.x,at.y+top,0)).a*255+.5);
  const float2 f=uv*32-.5,w=f-floor(f);
  int2 lo=int2(floor(f)),hi=lo+1;
  if(maps.w<0) { lo=clamp(lo,0,31); hi=clamp(hi,0,31); } else { lo&=31; hi&=31; }
  // (an unassigned cell takes the texture's label, or the pack's typical 0.42 without one: what the shine reads for it)
  const float4 rs=float4(mat_rm.Load(int3(lo.x,lo.y+top,0)).r,mat_rm.Load(int3(hi.x,lo.y+top,0)).r,
                         mat_rm.Load(int3(lo.x,hi.y+top,0)).r,mat_rm.Load(int3(hi.x,hi.y+top,0)).r);
  const float4 q=rs>0 ? rs : (maps.z>0 ? maps.z/255 : .42);
  const float r=lerp(lerp(q.x,q.y,w.x),lerp(q.z,q.w,w.x),w.y);
  cell.x=max(uint(r*255+.5),1u);
 }
 // The triangle's own plane (every lane of the quad lies on it), turned to the side the camera sees.
 float3 n=cross(dp2,dp1);
 n=dot(n,n)>0 ? normalize(n) : -normalize(o.at.xyz);
 if(dot(n,o.at.xyz)>0) n=-n;
 Vertex v=o.v; const bool bump=material.x>.5;
 // It receives the light where the game's own light here is the zone's (plain: either directional light; bump: its one).
 const bool receives=shadow_flags.y>.5 && (shadow_flags.z>.5 || (!bump && shadow_flags.w>.5));
 const float3 cs=diffuse.rgb*shadow_flags.z+diffuse2.rgb*shadow_flags.w;   // the game's celestial colour (tinted)
 const float ndl=dot(n,own.xyz);
 float3 m=bump ? normal_map.Sample(sampler1,v.uv).xyz*2-1 : float3(0,0,1);
 // The facing the cut is made by: the true face's, or by the dial (own_color.w) the piece's own smooth normal's (the
 // true face's where that one shows its other side, as the lamp surface's below). The true face is one value over a triangle, so
 // its cut is a step along the triangle's edge; the smooth normal changes across a triangle and is shared at its edges,
 // so its cut is a fade that runs across them.
 float3 sn=dot(v.view_n,v.view_n)>0 ? normalize(v.view_n) : n;
 if(dot(sn,n)<0) sn=n;
 // The dial softens the cut of the pieces that receive the zone's light (rock in the open). A covered or indoor piece's
 // added light keeps the true face's cut: softened, a wall turned from the moon near a corner (its smooth normals lean
 // around it) took a share whose ray, from the wall's far side at a grazing angle, changed its answer every frame
 // (the Metalworks' grain).
 const float cut=lerp(ndl,dot(sn,own.xyz),receives ? own_color.w : 0);
 // The material maps' relief in our sun or moon: flat, the true face bent by the map lit as the true face is; round, the
 // game's rounded light by how much more or less the bent smooth normal faces the light (0 to twice). `rn` also goes to
 // the lamp surface, so path tracing's lamps, bounces, mirrors and grain remover take the relief. None: as before.
 const bool mapped=maps.x>0;
 const float3 fn=mapped ? bend(n,tilt,dp1,dp2,du1,du2) : n;
 float3 rn=mapped ? bend(sn,tilt,dp1,dp2,du1,du2) : sn;
 // A bump piece without our maps: the game's own bump map bends the smooth normal on the game's tangent frame, so our
 // light (the meters, lamps, bounces and grain remover) keeps the relief the game's own light, which ours replaces, drew.
 if(bump && !mapped) {
  float3 t=o.tangent-sn*dot(sn,o.tangent);
  t=dot(t,t)>1e-12 ? normalize(t) : normalize(cross(sn,abs(sn.x)<.9 ? float3(1,0,0) : float3(0,1,0)));
  const float3 g=m.x*t+m.y*own.w*cross(sn,t)+m.z*sn;
  if(dot(g,g)>1e-12) rn=normalize(g);
 }
 const float fndl=dot(fn,own.xyz),relief=mapped && !bump ? min(saturate(dot(rn,own.xyz))/max(dot(sn,own.xyz),.05),2) : 1;
 // A bump piece (the game's kind 3: much of the zones' ground and walls) with our maps takes them in place of the game's
 // own bump map (as Vana Client does), as a normal in the game's tangent frame: on the true face in the flat mode (as the
 // frame below), on the smooth normal in the round one (as its vertex light was made).
 if(bump && mapped) {
  const bool flat=own_view.y>.5; const float3 base=flat ? n : sn,bent=flat ? fn : rn;
  float3 t=o.tangent-base*dot(base,o.tangent);
  t=dot(t,t)>1e-12 ? normalize(t) : normalize(cross(base,abs(base.x)<.9 ? float3(1,0,0) : float3(0,1,0)));
  m=float3(dot(bent,t),dot(bent,own.w*cross(base,t)),dot(bent,base));
 }
 // Remix's soften (rtx.shadowTerminator.soften, after Chiang, Li and Burley 2019) on that facing: none from behind
 // it, whole within 2.9 to 8.6 degrees of it, the wider the more the normal map tilts.
 const float soft=smoothstep(0,lerp(.14944,.04998,saturate(m.z*rsqrt(max(dot(m,m),1e-8)))),cut);
 float visibility=1;
 if(receives) {
  if(own_view.y>.5) {   // flat: the brightness of the true face
   if(bump) {   // the normal map on a frame stood on the true face (the game's tangent, its handedness)
    float3 t=o.tangent-n*dot(n,o.tangent);
    t=dot(t,t)>1e-12 ? normalize(t) : normalize(cross(n,abs(n.x)<.9 ? float3(1,0,0) : float3(0,1,0)));
    v.tangent_light=saturate(float3(dot(t,own.xyz),dot(own.w*cross(n,t),own.xyz),ndl)*.5+.5);
    v.direct=cs*v.color.rgb; visibility=soft;
   } else v.direct=saturate(v.indirect+v.color.rgb*cs*max(fndl,0));
  } else visibility=soft*relief;   // round: the game's own sun light, gone where the true face turns from it
 }
 // A piece whose own light is not the zone's (a covered area's): that light stays as the game gives it, and our sun or
 // moon comes on top, shaped as a receiving piece's is (round: the piece's own smooth share, gone where the true face
 // turns away; flat: the true face's). The ray then keeps or removes it.
 const bool adds=!receives && own_view.w>.5;
 float3 added=0;
 if(adds) {
  if(bump) {
   float3 tl=o.sun;
   if(own_view.y>.5) {
    float3 t=o.tangent-n*dot(n,o.tangent);
    t=dot(t,t)>1e-12 ? normalize(t) : normalize(cross(n,abs(n.x)<.9 ? float3(1,0,0) : float3(0,1,0)));
    tl=saturate(float3(dot(t,own.xyz),dot(own.w*cross(n,t),own.xyz),ndl)*.5+.5);
   }
   added=v.color.rgb*own_color.rgb*saturate(dot(m,tl*2-1))*soft;
  } else added=own_view.y>.5 ? v.color.rgb*own_color.rgb*max(fndl,0) : v.add*soft*relief;
 }
 OwnOut r; float3 shadowed; r.color=shade(v,visibility,shadowed,added,false,float4(m,bump && mapped ? 1 : 0),rn);   // (never a cut-out: state() picks it for alpha_mode != 1 only)
 r.term=float4(receives || adds ? max(r.color.rgb-shadowed,0) : 0,r.color.a);
 [branch] if(own_view.x>.5) {   // sun only: our light alone (no ambient, other light or lamps), fogged toward black
  const float4 texel=(!bump && material.z<.5) ? float4(0,0,0,1) : base_map.Sample(sampler0,v.uv);
  const float3 alone=adds ? saturate(added) : !receives ? 0 : bump ? v.direct*saturate(dot(m,v.tangent_light*2-1))*visibility :
                     own_view.y>.5 ? saturate(v.color.rgb*cs*max(fndl,0)) : saturate(o.sun)*soft*relief;
  r.term.rgb=saturate(v.fog)*saturate(2*texel.rgb*alone);
 }
 r.depth=o.v.p.z;
 // ... and the material maps' roughness (1 to 255 in 255ths; 0: no maps) in the lowest 4 bits of each half of the true
 // face (a 2 048th of its range: every reader may ignore it; look_bounce.hlsl's truth_pixel reads it for the shine).
 const uint rough=mapped ? clamp(uint(map_rough*255+.5),1u,255u) : cell.x ? cell.x : uint(maps.z);
 r.surface=uint2(asuint(o.at.w),(oct16(n)&0xFFF0FFF0u)|(rough&15)|((rough>>4)<<16));
 // Lamps and torches as our own lights (written only where the lamp surface is a target): what the helper lights this
 // pixel by: the surface's own colour (its texture times its painted colour, half of what a light of 1 shows), the
 // fog's share, and the piece's smooth normal turned to the side the camera sees (sn), bent by the material maps or the
// game's own bump map (rn).
 float3 own_colour=((!bump && material.z<.5) ? float3(0,0,0) : base_map.Sample(sampler0,v.uv).rgb)*v.color.rgb;
 // The material maps' check: green where this texture has maps, red where the pack has none for it, over the picture and
 // over the own colour path tracing lights.
 if(maps.y>=3) {
  // Unassigned, stone, wood, metal, sand, soil, snow, fabric, paper, vegetation, ice, ceramic and water imagery.
  static const float3 classes[13]={float3(.22,.22,.22),float3(.52,.60,.72),float3(.66,.32,.12),
    float3(.12,.78,.93),float3(.93,.73,.25),float3(.46,.22,.12),float3(.8,.94,1),
    float3(.70,.26,.75),float3(.91,.78,.62),float3(.25,.70,.18),
    float3(.42,.84,1),float3(.81,.38,.20),float3(.12,.33,.85)};
  const float3 tint=classes[cell.y ? cell.y : uint(maps.y)-3];
  r.color.rgb=tint; own_colour=tint*.5;
 } else if(maps.y>.5) {
  const float3 tint=maps.y<1.5 ? float3(.1,.85,.1) : float3(.9,.1,.1);
  r.color.rgb=lerp(r.color.rgb,tint,.55); own_colour=lerp(own_colour,tint*.5,.6);
 }
 const uint3 q=uint3(saturate(own_colour)*255+.5);
 r.lamps=uint2(q.x|(q.y<<8)|(q.z<<16)|(uint(saturate(v.fog)*255+.5)<<24),fog_marked(oct16(rn)));
 r.paint=float4(saturate(own_colour),r.color.a);   // (where it is a target: a ground layer blends it by its alpha)
 return r;
}
// A cut-out (a tree, a fence) under our own light: ps_sun, and beside it its own card as our scenery writes its surface
// (the exact clip w; the card's plane, turned to the side the camera sees): its depth is marked, so the helper traces it
// from its own point, and with the card it starts that ray from the exact point, off the card on the light's side (a
// ray that started on the card and ran along it met its own card: whole leaf cards going dark and coming back as a bush
// swayed under a high moon). And while lamps and torches are our own lights, the lamp surface: its own colour, the fog's
// share, and its smooth normal as the game lights by it (whichever side it shows).
struct CutOut { float4 color:SV_Target0; float4 term:SV_Target1; float depth:SV_Target2; uint2 surface:SV_Target3; uint2 lamps:SV_Target4; };
CutOut ps_sun_cut(Vertex v) {
 const SunOut s=ps_sun(v);
 CutOut o; o.color=s.color; o.term=s.term; o.depth=s.depth;
 float3 card=cross(ddy(v.view_at),ddx(v.view_at));
 card=dot(card,card)>0 ? normalize(card) : -normalize(v.view_at);
 if(dot(card,v.view_at)>0) card=-card;
 o.surface=uint2(asuint(v.clip_w),oct16(card));
 const float3 own_colour=((material.x<.5 && material.z<.5) ? float3(0,0,0) : base_map.Sample(sampler0,v.uv).rgb)*v.color.rgb;
 const uint3 q=uint3(saturate(own_colour)*255+.5);
 const float3 n=dot(v.view_n,v.view_n)>0 ? normalize(v.view_n) : float3(0,0,-1);
 o.lamps=uint2(q.x|(q.y<<8)|(q.z<<16)|(uint(saturate(v.fog)*255+.5)<<24),fog_marked(oct16(n)));
 return o;
}
#endif
)";
struct Constants {
 XMFLOAT4X4 clip, normal, view;
 XMFLOAT4 direction,diffuse,ambient,material,direction2,diffuse2,fog_color,fog_params,shadow_flags,half_pixel;
 struct Point { XMFLOAT4 position,diffuse,attenuation,ambient; } points[4];
 XMFLOAT4 own,own_view,own_color,own_local;   // our own sun light only (zero otherwise)
 XMFLOAT4 bounce; XMFLOAT4X4 view_to_world; XMFLOAT4 bounce_grid[3]; XMFLOAT4 bounce_middle;   // bounce light only (zero otherwise)
 XMFLOAT4 closed;   // ... and closed-in places
 XMFLOAT4 least;    // ... and the least light anywhere
 XMFLOAT4 maps;     // the material maps' strength on this draw (0: none)
};
static_assert(offsetof(Constants,bounce)%16==0 && sizeof(Constants)%16==0,"the shader's Object block");
XMFLOAT4 unpack_color(DWORD value) { return {float((value>>16)&255)/255,float((value>>8)&255)/255,float(value&255)/255,float(value>>24)/255}; }

}
bool SceneryRenderer::pipeline() {
    if (root_) return true;
    if (pipeline_attempted_) return false;
    pipeline_attempted_ = true;
    // (the base map, the game's bump map, and the material maps' two)
    D3D12_DESCRIPTOR_RANGE textures{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,4,0,0,0}, sampler{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER,2,0,0,0};
    D3D12_DESCRIPTOR_RANGE bounce_pictures{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,2,36,0,0};   // bounce light: the meters' light and reach
    D3D12_ROOT_PARAMETER parameters[4]{};
    parameters[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[1].ParameterType=parameters[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable={1,&textures}; parameters[2].DescriptorTable={1,&sampler};
    D3D12_STATIC_SAMPLER_DESC fixed{};
    fixed.Filter=D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;   // s5: linear, clamped (the meters' pictures)
    fixed.AddressU=fixed.AddressV=fixed.AddressW=D3D12_TEXTURE_ADDRESS_MODE_CLAMP; fixed.MaxAnisotropy=1;
    fixed.ComparisonFunc=D3D12_COMPARISON_FUNC_NEVER; fixed.MaxLOD=FLT_MAX; fixed.ShaderRegister=5;
    bounce_parameter_=3u;   // after the others
    parameters[bounce_parameter_].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; parameters[bounce_parameter_].DescriptorTable={1,&bounce_pictures};
    D3D12_ROOT_SIGNATURE_DESC desc{bounce_parameter_+1,parameters,1,&fixed,D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    std::string program=shader;
#ifdef XI12_SCENE_DEBUG
    if(cfg_int("native.m1_scenery_test_tint",0)) program.replace(program.find("return color;"),13,"return float4(1,0,1,color.a);");
#endif
    // Through the shader cache: compiled on the render thread they held a zone's first frame for half a second, every session.
    const auto compile=[&](const std::string &text,const char *entry,const char *target,ComPtr<ID3DBlob> &out) {
        out=r_->shaders->compile(text,entry,target,nullptr,D3DCOMPILE_OPTIMIZATION_LEVEL3); return out!=nullptr;   // (failures logged there)
    };
    ComPtr<ID3DBlob> blob,error;
    if (FAILED(D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error)) ||
        !compile(program,"vs_main","vs_5_0",vs_) || !compile(program,"ps_main","ps_5_0",ps_) || !compile(program,"ps_sun","ps_5_0",sun_ps_)) {
        log("native: scenery color shader failed: %s",error?static_cast<const char *>(error->GetBufferPointer()):"a shader (the line before)"); return false;
    }
    // Our own sun light's pair, from the same text with its block in. Without it our own light is unavailable and the sun
    // keeps today's path; the rest is unaffected.
    const std::string own="#define XI12_OWN 1\n"+program;
    if(!compile(own,"vs_own","vs_5_0",own_vs_) || !compile(own,"ps_sun_own","ps_5_0",own_ps_)) {
        log("native: scenery: our own sun light's shaders failed, so it is unavailable");
        own_vs_.Reset(); own_ps_.Reset();
    }
    // A cut-out's lamp surface (lamps and torches as our own lights on trees and fences): without it they keep the game's.
    else if(!compile(own,"ps_sun_cut","ps_5_0",cut_ps_)) {
        log("native: scenery: the cut-outs' lamp surface shader failed, so trees, fences and characters keep the game's lamp light");
        cut_ps_.Reset();
    }
    return SUCCEEDED(r_->dev->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&root_)));
}
ID3D12PipelineState *SceneryRenderer::state(DXGI_FORMAT color,DXGI_FORMAT depth,const ScenerySurface &surface,bool reverse_cull,unsigned bias,bool rigid,bool ours) {
    const unsigned cull=surface.two_sided ? D3D12_CULL_MODE_NONE : reverse_cull ? D3D12_CULL_MODE_FRONT : D3D12_CULL_MODE_BACK;
    const bool sun=sun_;   // the ray-traced sun's two targets beside the colour
    const bool own=sun && sun_own_;   // our own sun light: its surface as a fourth target, for every draw of the pass
    ours=ours && own;                 // this draw lit by our own light (not a cut-out)
    const bool lamps=own && sun_lamps_;   // lamps and torches as our own lights: the lamp surface as a fifth target
    const bool paint=lamps && sun_paint_;  // ... and the layered own colour as a sixth
    const bool wire=wireframe_;   // Ashita's /fillmode
    const uint64_t key=unsigned(color)|(uint64_t(unsigned(depth))<<16)|(uint64_t(cull)<<32)|(uint64_t(surface.blend)<<36)|(uint64_t(bias)<<40)|(uint64_t(rigid)<<49)|(uint64_t(sun)<<50)|(uint64_t(own)<<51)|(uint64_t(ours)<<52)|(uint64_t(lamps)<<53)|(uint64_t(paint)<<54)|(uint64_t(wire)<<55);
    auto found=pipelines_.find(key); if(found!=pipelines_.end()) return found->second.Get();
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
    p.pRootSignature=root_.Get(); p.VS={vs_->GetBufferPointer(),vs_->GetBufferSize()}; p.PS={ps_->GetBufferPointer(),ps_->GetBufferSize()};
    // Stream 1 is the whole vertex (upload); these offsets and look_motion.cpp's COLOR/TEXCOORD follow SceneryVertex.
    static_assert(offsetof(SceneryVertex,normal)==12 && offsetof(SceneryVertex,color)==24 && offsetof(SceneryVertex,uv)==28 && offsetof(SceneryVertex,tangent)==36);
    const D3D12_INPUT_ELEMENT_DESC input[]{
        {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT,1,12,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"COLOR",0,DXGI_FORMAT_R8G8B8A8_UNORM,1,24,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,1,28,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"TANGENT",0,DXGI_FORMAT_R32G32B32_FLOAT,1,36,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0}};
    p.InputLayout={input,5u}; p.SampleMask=UINT_MAX; p.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    p.RasterizerState.FillMode=wire?D3D12_FILL_MODE_WIREFRAME:D3D12_FILL_MODE_SOLID; p.RasterizerState.CullMode=D3D12_CULL_MODE(cull); p.RasterizerState.DepthClipEnable=TRUE;
    p.RasterizerState.DepthBias=-int(bias);
    auto &blend=p.BlendState.RenderTarget[0]; blend.RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_ALL;
    blend.BlendEnable=surface.blend; blend.SrcBlend=D3D12_BLEND_SRC_ALPHA; blend.DestBlend=D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOp=blend.BlendOpAlpha=D3D12_BLEND_OP_ADD; blend.SrcBlendAlpha=D3D12_BLEND_SRC_ALPHA; blend.DestBlendAlpha=D3D12_BLEND_INV_SRC_ALPHA;
    p.DepthStencilState.DepthEnable=TRUE; p.DepthStencilState.DepthWriteMask=surface.blend && !rigid?D3D12_DEPTH_WRITE_MASK_ZERO:D3D12_DEPTH_WRITE_MASK_ALL;
    p.DepthStencilState.DepthFunc=D3D12_COMPARISON_FUNC_LESS_EQUAL;
    p.NumRenderTargets=1; p.RTVFormats[0]=color; p.DSVFormat=depth; p.SampleDesc.Count=1;
    if(sun) {   // the sun term and our depth: surfaces that write depth write both; a blended one blends its term in and leaves the depth alone
        p.PS={sun_ps_->GetBufferPointer(),sun_ps_->GetBufferSize()};
        p.NumRenderTargets=3; p.RTVFormats[1]=DXGI_FORMAT_R8G8B8A8_UNORM; p.RTVFormats[2]=DXGI_FORMAT_R32_FLOAT;
        p.BlendState.IndependentBlendEnable=TRUE;
        for(unsigned i=1;i<3;++i) p.BlendState.RenderTarget[i].RenderTargetWriteMask=surface.blend && i==2?0:D3D12_COLOR_WRITE_ENABLE_ALL;
        if(surface.blend) {   // a ground layer's share over the share below, as its colour (a transport's layers: the share below only)
            auto &t=p.BlendState.RenderTarget[1]; t.BlendEnable=TRUE;
            t.SrcBlend=t.SrcBlendAlpha=rigid?D3D12_BLEND_ZERO:D3D12_BLEND_SRC_ALPHA; t.DestBlend=t.DestBlendAlpha=D3D12_BLEND_INV_SRC_ALPHA;
            t.BlendOp=t.BlendOpAlpha=D3D12_BLEND_OP_ADD;
        }
        if(own) {   // the surface beside our depth: written with it by our own light's draws and by a cut-out (its own card), never blended
            p.NumRenderTargets=4; p.RTVFormats[3]=DXGI_FORMAT_R32G32_UINT;
            if(ours) { p.VS={own_vs_->GetBufferPointer(),own_vs_->GetBufferSize()}; p.PS={own_ps_->GetBufferPointer(),own_ps_->GetBufferSize()}; }
            const bool cut=!ours && !surface.blend && cut_ps_;
            if(cut) p.PS={cut_ps_->GetBufferPointer(),cut_ps_->GetBufferSize()};
            p.BlendState.RenderTarget[3].RenderTargetWriteMask=(ours || cut) && !surface.blend ? D3D12_COLOR_WRITE_ENABLE_ALL : 0;
            if(lamps) {   // the lamp surface: written with the surface, by the same draws
                p.NumRenderTargets=5; p.RTVFormats[4]=DXGI_FORMAT_R32G32_UINT;
                p.BlendState.RenderTarget[4].RenderTargetWriteMask=(ours || cut) && !surface.blend ? D3D12_COLOR_WRITE_ENABLE_ALL : 0;
                if(paint) {   // the own colour: a solid piece of ours writes it, its ground layer blends over it as its colour (not a
                              // transport's: they keep the share below); cut-outs are marked and read the lamp surface
                    p.NumRenderTargets=6; p.RTVFormats[5]=DXGI_FORMAT_R8G8B8A8_UNORM;
                    auto &t=p.BlendState.RenderTarget[5];
                    t.RenderTargetWriteMask=ours && !(surface.blend && rigid) ? D3D12_COLOR_WRITE_ENABLE_ALL : 0;
                    t.BlendEnable=surface.blend; t.SrcBlend=t.SrcBlendAlpha=D3D12_BLEND_SRC_ALPHA; t.DestBlend=t.DestBlendAlpha=D3D12_BLEND_INV_SRC_ALPHA;
                    t.BlendOp=t.BlendOpAlpha=D3D12_BLEND_OP_ADD;
                }
            }
        }
    }
    ComPtr<ID3D12PipelineState> result;
    // A failure is kept as well, and said once: every draw with this key would ask for it again, every frame.
    if(const HRESULT built=r_->dev->CreateGraphicsPipelineState(&p,IID_PPV_ARGS(&result));FAILED(built))
        log("native: scenery: a pipeline could not be built (error 0x%08x, key 0x%llx): the draws that need it are left out, and it is not tried again",
            unsigned(built),static_cast<unsigned long long>(key));
    return pipelines_.emplace(key,std::move(result)).first->second.Get();
}
const SceneryRenderer::AssetBuffers *SceneryRenderer::upload(const std::shared_ptr<SceneryAsset> &asset) {
    if(const auto found=assets_.find(asset.get());found!=assets_.end()) {
        if(!found->second.owner.expired()) return &found->second;
        // An expired entry the colour pass's retirement sweep has not met yet: a
        // refreshed asset can reuse the address of an expired cache key.
        r_->buffer_free(found->second.memory);
        assets_.erase(found);
    }
    // One range for the whole model, each surface starting on 16 bytes: creating it is bookkeeping in the renderer's
    // buffer memory, and the data is copied through the upload ring before this submission's draws.
    const auto surface_bytes=[](const ScenerySurface &s) {
        return uint64_t(s.vertices.size())*(sizeof(SceneryVertex)+12*s.poses.size())+uint64_t(s.indices.size())*4;
    };
    uint64_t total=0;
    for(const auto &s:asset->surfaces) total=((total+15)&~uint64_t(15))+surface_bytes(s);
    AssetBuffers cache; cache.owner=asset;
    for(const auto &s:asset->surfaces)
        if(s.water) log("native: scenery: the water's surface: model '%s', %u corners",asset->name,unsigned(s.vertices.size()));
        else if(s.water_sheet) log("native: scenery: the water's surface as a picture (out of the rays): model '%s', %u corners",asset->name,unsigned(s.vertices.size()));
    uint8_t *data=nullptr;
    if(total) {
        cache.memory=r_->buffer_alloc(total);
        if(!cache.memory.res) return nullptr;
        data=r_->buffer_fill(cache.memory,0,total);
        if(!data) {r_->buffer_free(cache.memory);return nullptr;}
    }
    uint64_t at=0;
    for (const auto &s:asset->surfaces) {
        at=(at+15)&~uint64_t(15);
        const auto vb=UINT(s.vertices.size()*sizeof(SceneryVertex)), pose_bytes=UINT(s.vertices.size()*12), ib=UINT(s.indices.size()*4);
        const uint64_t index_offset=uint64_t(vb)+uint64_t(pose_bytes)*s.poses.size();
        auto *cursor=data+at; memcpy(cursor,s.vertices.data(),vb); cursor+=vb;
        for(const auto &pose:s.poses) { memcpy(cursor,pose.data(),pose_bytes); cursor+=pose_bytes; }
        memcpy(cursor,s.indices.data(),ib);
        SurfaceBuffer b;
        // The attributes read the whole vertex (their offsets skip the position): AMD bounds a stream in whole strides, so a
        // view starting inside the vertex lost each surface's last one (dark, smeared triangles; issue 6).
        const auto gpu=cache.memory.gpu+at; b.attributes={gpu,vb,sizeof(SceneryVertex)};
        if(s.poses.empty()) b.positions.push_back({gpu,vb,sizeof(SceneryVertex)});
        else for(unsigned pose=0;pose<s.poses.size();++pose) b.positions.push_back({gpu+vb+uint64_t(pose)*pose_bytes,pose_bytes,12});
        b.indices={gpu+index_offset,ib,DXGI_FORMAT_R32_UINT}; b.count=UINT(s.indices.size()); cache.surfaces.push_back(std::move(b));
        at+=surface_bytes(s);
    }
    // A zone's models arrive as one burst through the upload ring. Passes set their state before their per-draw
    // uploads, and a full ring submits (ending the list under that state): keep room for the rest of the frame. Here,
    // before any pass state, a submission is safe.
    r_->reserve_upload(32ull<<20);
    return &assets_.emplace(asset.get(),std::move(cache)).first->second;
}
// A piece of the water's surface as it is placed (turned any way about the upright, never tilted): its height and the
// box on the ground round it, joined to a piece already noted at that height that it touches. A box may reach past the
// water's edge; that only matters where ground lies under the water's level without being under water.
void SceneryRenderer::note_water(const XMFLOAT4X4 &m,const ScenerySurface &s) {
    if(fabsf(m._12)>1e-3f || fabsf(m._32)>1e-3f || fabsf(m._21)>1e-3f || fabsf(m._23)>1e-3f) return;
    Water w; w.height=s.height*m._22+m._42;
    w.box[0]=w.box[1]=FLT_MAX; w.box[2]=w.box[3]=-FLT_MAX;
    for(unsigned i=0;i<4;++i) {
        const float x=s.box[i&1 ? 2 : 0],z=s.box[i&2 ? 3 : 1],wx=x*m._11+z*m._31+m._41,wz=x*m._13+z*m._33+m._43;
        w.box[0]=(std::min)(w.box[0],wx); w.box[1]=(std::min)(w.box[1],wz); w.box[2]=(std::max)(w.box[2],wx); w.box[3]=(std::max)(w.box[3],wz);
    }
    for(size_t i=0;i<water_.size();) {
        const Water &o=water_[i];
        if(fabsf(o.height-w.height)>0.05f || w.box[0]>o.box[2]+1.f || w.box[2]<o.box[0]-1.f || w.box[1]>o.box[3]+1.f || w.box[3]<o.box[1]-1.f) { ++i; continue; }
        w.box[0]=(std::min)(o.box[0],w.box[0]); w.box[1]=(std::min)(o.box[1],w.box[1]); w.box[2]=(std::max)(o.box[2],w.box[2]); w.box[3]=(std::max)(o.box[3],w.box[3]);
        water_.erase(water_.begin()+i);
        i=0;   // (the larger box may now touch another)
    }
    water_.push_back(w);
}
const std::vector<SceneryRenderer::Draw> &SceneryRenderer::select(const SceneRegistry &scene,const XMFLOAT4X4 &vp,const XMFLOAT3 &eye,unsigned view_id,bool &complete) {
    auto &opaque=draws_,&blend=blend_; opaque.clear(); blend.clear();
    if(view_id<2) water_.clear();   // (the flat view's or, in the headset, the left eye's: flat scenery is not drawn there)
    if(scene.view_requested && !scene.view_ready) {complete=false;return opaque;}
    const auto view_list=scene.view_requested?scene_view_query(scene.view_grid,eye).list:0;
#ifdef XI12_SCENE_DEBUG
    auto &sample=views_[view_id]; sample={}; sample.frame=r_->frame; sample.epoch=scene.epoch; sample.eye=eye; sample.clip=vp;
#endif
    // A view the game's own rules decide (main view, eyes) records its camera, so a piece in a cell wholly outside
    // the view is known to be decided without being visited (SceneRegistry::selected_for_view).
    if(view_id<3 && scene.view_requested) {scene.view_clip[view_id]=vp;scene.view_clip_ready[view_id]=true;}
    const auto visit=[&](const SceneObject &o) {
#ifdef XI12_SCENE_DEBUG
        if ((inspection_filter_==1 && o.status==SceneStatus::Current) ||
            (inspection_filter_==2 && o.family!=SceneFamily::Scenery && o.family!=SceneFamily::Fixed && o.family!=SceneFamily::Transport) ||
            (inspection_filter_==3 && o.family!=SceneFamily::Wind) ||
            (inspection_filter_==4 && o.family!=SceneFamily::Actor)) return;
#endif
#ifdef XI12_SCENE_DEBUG
        if(view_id==0) scene.record_view_stage(o,1);
#endif
        if(!((view_id==1 || view_id==2 || independent_view_)?covers_eye(scene,o):covers(scene,o))) return;
#ifdef XI12_SCENE_DEBUG
        if(view_id==0) scene.record_view_stage(o,2);
#endif
        if(!scene.view_admits(o,view_list,eye)) return;
#ifdef XI12_SCENE_DEBUG
        if(view_id==0) scene.record_view_stage(o,3);
#endif
        const auto lod=scene.lod(o,eye); if(lod>=3) return;
        const auto &asset=o.lods[lod]; if(!asset || !asset->covered || asset->empty) return;
        // The water's surfaces in reach, in view or not (a pixel under water may be in view when its piece's corners are not).
        if(view_id<2) for(const auto &s:asset->surfaces) if(s.water) note_water(o.world,s);
#ifdef XI12_SCENE_DEBUG
        if(view_id==0) scene.record_view_stage(o,4);
#endif
        // Quantize the shared game phase for this view's selected LOD, not the high LOD's pose count.
        const auto poses=asset->surfaces.front().poses.size();
        const auto pose=poses?scenery_pose(unsigned(poses),scene.wind_phase(o)):0; if(pose==UINT_MAX) {complete=false;return;}
        XMFLOAT4X4 clip; XMStoreFloat4x4(&clip,XMLoadFloat4x4(&o.world)*XMLoadFloat4x4(&vp));
        if(!scenery_visible(asset->bounds,clip)) {
            // Wholly outside this view (every corner of the selected level's exact bounds beyond one clip plane): the
            // game's own draw of it would produce no pixels, so this view has decided the piece as well.
#ifdef XI12_SCENE_DEBUG
            if(!scene.keep_outside)
#endif
            if(view_id<3 && scene.view_requested) scene.record_view_selection(o,view_id);
#ifdef XI12_SCENE_DEBUG
            if(view_id==0) sample.outside.push_back(o.producer);
#endif
            return;
        }
#ifdef XI12_SCENE_DEBUG
        if(view_id==0) scene.record_view_stage(o,5);
#endif
        const auto *buffers=upload(asset); if(!buffers) {complete=false;return;}
#ifdef XI12_SCENE_DEBUG
        if(view_id==0) scene.record_view_stage(o,6);
#endif
        if(view_id<3 && scene.view_requested) scene.record_view_selection(o,view_id);
#ifdef XI12_SCENE_DEBUG
        if(view_id==0 && scene.view_compare) ++scene.view_owned_selection_visits;
#endif
#ifdef XI12_SCENE_DEBUG
        ++sample.lods[lod];
        if(view_id==0) sample.selected.push_back(o.producer);
        if((view_id==1 || view_id==2) && !o.local_lights_ready) sample.inherited.push_back(o.producer);
#endif
        const float x=o.origin.x-eye.x,y=o.origin.y-eye.y,z=o.origin.z-eye.z;
        for(unsigned s=0;s<asset->surfaces.size();++s) {
            (asset->surfaces[s].blend && o.family!=SceneFamily::Transport?blend:opaque).push_back({&o,asset.get(),&buffers->surfaces[s],s,pose,x*x+y*y+z*z});
        }
    };
    scene.for_each_candidate(eye,scene.view_radius(),&vp,0,visit);
    std::stable_sort(blend.begin(),blend.end(),[](const Draw &a,const Draw &b){return a.distance>b.distance;});
    opaque.insert(opaque.end(),blend.begin(),blend.end());
#ifdef XI12_SCENE_DEBUG
    sample.surfaces=unsigned(opaque.size());
    if(scene.view_compare && view_id==0 && !opaque.empty()) {
        static unsigned audit_logs=0;
        if(audit_logs++<8) log("native: M1 audit select frame=%llu registry=%p visits=%u surfaces=%zu",r_->frame,&scene,scene.view_owned_selection_visits,opaque.size());
    }
#endif
    return opaque;
}
D3D12_SAMPLER_DESC SceneryRenderer::base_sampler(bool clamp,float mip_bias,bool filtered) const {
    auto sampler=samplers_[0];
    if(!sampler.MaxAnisotropy) { sampler.Filter=D3D12_FILTER_MIN_MAG_MIP_LINEAR; sampler.MaxLOD=FLT_MAX; sampler.MaxAnisotropy=1; sampler.ComparisonFunc=D3D12_COMPARISON_FUNC_NEVER; }
    sampler.AddressU=sampler.AddressV=clamp?D3D12_TEXTURE_ADDRESS_MODE_CLAMP:D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    add_mip_bias(sampler,mip_bias);
    add_aniso(sampler,aniso_ && filtered);   // (the motion pass's cut-outs cover what the colour pass covers)
    return sampler;
}
bool SceneryRenderer::covers(const SceneRegistry &,const SceneObject &o) const {
    return owned_scenery_geometry(o) && o.local_lights_ready && o.area_input && o.area_input->ready;
}
bool SceneryRenderer::covers_eye(const SceneRegistry &,const SceneObject &o) const {
    return owned_scenery_geometry(o) && o.eye_local_lights_ready && o.area_input && o.area_input->ready;
}
#ifdef XI12_SCENE_DEBUG
void SceneryRenderer::dump_views(FILE *file) const {
    fprintf(file,",\"scenery_views\":[");
    for(unsigned i=0;i<views_.size();++i) {
        const auto &v=views_[i];
        fprintf(file,"%s{\"view\":%u,\"frame\":%llu,\"epoch\":%llu,\"lod_objects\":[%u,%u,%u],\"surfaces\":%u,\"eye\":[%.9g,%.9g,%.9g],\"clip\":[",i?",":"",i,v.frame,v.epoch,v.lods[0],v.lods[1],v.lods[2],v.surfaces,v.eye.x,v.eye.y,v.eye.z);
        for(unsigned n=0;n<16;++n) fprintf(file,"%s%.9g",n?",":"",reinterpret_cast<const float *>(&v.clip)[n]);
        fprintf(file,"],\"inherited_placements\":[");
        for(size_t n=0;n<v.inherited.size();++n) fprintf(file,"%s%u",n?",":"",unsigned(v.inherited[n]));
        fprintf(file,"],\"selected_placements\":[");
        for(size_t n=0;n<v.selected.size();++n) fprintf(file,"%s%u",n?",":"",unsigned(v.selected[n]));
        fprintf(file,"],\"outside_placements\":[");
        for(size_t n=0;n<v.outside.size();++n) fprintf(file,"%s%u",n?",":"",unsigned(v.outside[n]));
        fprintf(file,"]}");
    }
    fprintf(file,"]");
}
#endif
void SceneryRenderer::shutdown() {
    if(!r_) return;
    materials_.close(*r_);
    material_grids_.destroy(device_);
    for(auto &[a,c]:assets_) r_->buffer_free(c.memory);
    assets_.clear(); for(auto &[key,p]:pipelines_) r_->release_later(p.Detach()); pipelines_.clear();
    r_->release_later(root_.Detach()); vs_.Reset(); ps_.Reset(); own_vs_.Reset(); own_ps_.Reset(); pipeline_attempted_ = false; uploaded_epoch_ = UINT64_MAX;
}
bool SceneryRenderer::render(const SceneRegistry &scene,Image &color,Image &depth,const XMFLOAT4X4 &vp,const XMFLOAT3 &eye,const ZoneLight *light,const XMFLOAT4X4 &view,const LookShift &shift) {
    if(!r_ || !color.res || !depth.res) return false;
    r_->ensure_open(); r_->transition(color.res,color.state,D3D12_RESOURCE_STATE_RENDER_TARGET); r_->transition(depth.res,depth.state,D3D12_RESOURCE_STATE_DEPTH_WRITE);
    const auto df=format_info(depth.format).srv;
    SceneryTarget target{color.real_width(),color.real_height(),color.res->GetDesc().Format,   // the picture's real size
        df==DXGI_FORMAT_R16_UNORM?DXGI_FORMAT_D16_UNORM:df==DXGI_FORMAT_R32_FLOAT?DXGI_FORMAT_D32_FLOAT:DXGI_FORMAT_D24_UNORM_S8_UINT,
        color.rtv_handle(device_,0),depth.dsv_handle(device_)};
    target.jitter[0]=shift.x; target.jitter[1]=shift.y; target.mip_bias=shift.bias;   // (main view only)
    return render(scene,target,vp,eye,light,view);
}
bool SceneryRenderer::render(const SceneRegistry &scene,const SceneryTarget &target,const XMFLOAT4X4 &vp,const XMFLOAT3 &eye,const ZoneLight *light,const XMFLOAT4X4 &view) {
    if(!r_ || !pipeline()) return false;
    for(auto i=assets_.begin();i!=assets_.end();) {
        if(i->second.owner.expired()) { r_->buffer_free(i->second.memory); i=assets_.erase(i); } else ++i;
    }
    const bool report=uploaded_epoch_!=scene.epoch || uploaded_surface_version_!=scene.surface_version;
    if(report) {
        LARGE_INTEGER preload_started,preload_ended,preload_frequency; QueryPerformanceCounter(&preload_started);
        unsigned admitted=0,ready=0;
        for(const auto &[key,asset]:scene.surface_assets) {
            if(!asset->covered || asset->empty) continue;
            ++admitted; if(!upload(asset)) continue; ++ready;
            for(const auto &s:asset->surfaces) for(auto *t:{s.texture.Get(),s.normal_map.Get()}) if(t) static_cast<Texture8 *>(t)->img.upload_dirty(device_);
        }
        uploaded_epoch_=scene.epoch;
        uploaded_surface_version_=scene.surface_version;
        QueryPerformanceCounter(&preload_ended); QueryPerformanceFrequency(&preload_frequency);
        log("native: scenery zone preload epoch=%llu assets=%u/%u (all resident LODs/poses) ms=%.2f",scene.epoch,ready,admitted,
            1e3*double(preload_ended.QuadPart-preload_started.QuadPart)/double(preload_frequency.QuadPart));
    }
    bool complete=true; const auto &opaque=select(scene,vp,eye,target.view_id,complete);
    if(motion_) for(int clamp=0;clamp<2;++clamp) motion_->cut_samplers[clamp]=base_sampler(clamp,target.mip_bias);   // the cut-out covers the same pixels
    last_surfaces_=unsigned(opaque.size());
#ifdef XI12_SCENE_DEBUG
    if(trace_) fprintf(trace_,"owned view %u target %ux%u shift %.6g %.6g bias %.6g\n",target.view_id,target.width,target.height,
        target.jitter[0],target.jitter[1],target.mip_bias);   // what this call's draws take
#endif
    if(report) log("native: scenery owned color epoch=%llu selected_surfaces=%zu target=%ux%u",scene.epoch,opaque.size(),target.width,target.height);
    // Material maps on our own light's pieces (the bump pieces' in place of the game's own): read and put on the GPU here,
    // before the pass sets its state (a large upload may submit the list), as far as the frame's budget goes; a piece
    // whose maps wait draws without them this frame.
    const bool maps=sun_own_ && (material_strength_>0 || material_check_) && materials_.ready();
    if(sun_own_ && material_labels_ && (!material_grids_.res || material_grids_.any_dirty))
        prepare_material_grids(material_grids_,device_);
    const bool grids=material_grids_.srv!=UINT_MAX && !material_grids_.any_dirty;
    const auto mappable=[](const SceneObject &o,const ScenerySurface &s) { return s.texture && o.alpha_mode!=1; };
    if(maps) {
        materials_.begin(*r_);
        D3D12_CPU_DESCRIPTOR_HANDLE views[2];
        unsigned bump=0,cut=0,plain=0;
        for(const auto &d:opaque) {
            const auto &s=d.asset->surfaces[d.surface];
            bump+=s.bump; cut+=d.object->alpha_mode==1; plain+=!s.texture;
            if(mappable(*d.object,s)) materials_.prepare(*r_,static_cast<Texture8 *>(s.texture.Get())->img,views,true,s.texture_identity);
        }
        materials_.census(unsigned(opaque.size()),bump,cut,plain);
        if(materials_.spent()) r_->reserve_upload(32ull<<20);
    }
    r_->ensure_open();
    if(sun_) { const D3D12_CPU_DESCRIPTOR_HANDLE targets[6]{target.rtv,sun_rtv_[0],sun_rtv_[1],sun_rtv_[2],sun_rtv_[3],sun_paint_rtv_}; r_->list->OMSetRenderTargets(sun_paint_?6:sun_lamps_?5:sun_own_?4:3,targets,FALSE,&target.dsv); }
    else r_->list->OMSetRenderTargets(1,&target.rtv,FALSE,&target.dsv);
    // Our own sun light, once for the pass: toward the zone's light in view space (the direction the helper's ray takes),
    // and the view's handedness (with each piece's own, the tangent frame's).
    XMFLOAT3 own_light{}; const bool own_view_mirrored=XMVectorGetX(XMMatrixDeterminant(XMLoadFloat4x4(&view)))<0;
    if(sun_own_ && light) {
        const XMVECTOR travels=sun_ray_set_ ? XMVectorSet(sun_ray_[0],sun_ray_[1],sun_ray_[2],0) : XMVectorSet(light->light.Direction.x,light->light.Direction.y,light->light.Direction.z,0);
        XMStoreFloat3(&own_light,-XMVector3Normalize(XMVector3TransformNormal(travels,XMLoadFloat4x4(&view))));
    }
    const D3D12_VIEWPORT viewport{0,0,float(target.width),float(target.height),0,1}; const D3D12_RECT scissor{0,0,LONG(target.width),LONG(target.height)};
    r_->list->RSSetViewports(1,&viewport); r_->list->RSSetScissorRects(1,&scissor);
    r_->list->SetGraphicsRootSignature(root_.Get()); r_->list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    // Bounce light: the meters' two pictures for the pass (empty views without it), and what each draw reads them by.
    const bool bounce=bounce_on_ && bounce_.pictures[0].ptr && bounce_.pictures[1].ptr;
    {
        const D3D12_CPU_DESCRIPTOR_HANDLE pictures[2]{bounce ? bounce_.pictures[0] : r_->null_srv_2d,bounce ? bounce_.pictures[1] : r_->null_srv_2d};
        r_->list->SetGraphicsRootDescriptorTable(bounce_parameter_,r_->gpu_srv_table(pictures,2));
    }
    XMFLOAT4X4 view_to_world{}; XMStoreFloat4x4(&view_to_world,XMMatrixInverse(nullptr,XMLoadFloat4x4(&view)));
    // Descriptor tables and the pipeline are set only when they differ from the previous draw. The two sampler
    // tables (wrap, and clamp for alpha mode 2) are built once.
    ID3D12PipelineState *bound_pso=nullptr;
    SIZE_T bound_textures[4]{SIZE_MAX,SIZE_MAX,SIZE_MAX,SIZE_MAX}; int bound_sampler=-1;
    D3D12_GPU_DESCRIPTOR_HANDLE sampler_tables[2]{}; bool sampler_ready[2]{};
    for(const auto &draw:opaque) {
        const auto &o=*draw.object; const auto &s=draw.asset->surfaces[draw.surface]; const auto &b=*draw.buffer;
        const auto world=XMLoadFloat4x4(&o.world); XMVECTOR determinant; const auto inverse=XMMatrixInverse(&determinant,world);
        const bool rigid=o.family==SceneFamily::Transport;
        // The transport drawer sets the opaque bias once for all its parts (discover_rigid_model).
        const auto bias=*reinterpret_cast<const DWORD *>(scene.scenery_layout.bias[!rigid && s.blend?1:0]) & 31;
        auto *pso=state(target.color,target.depth,s,o.reverse_cull,bias,rigid,o.alpha_mode!=1); if(!pso) {complete=false;continue;}
        D3D12_CPU_DESCRIPTOR_HANDLE textures[4]{r_->null_srv_2d,r_->null_srv_2d,r_->null_srv_2d,r_->null_srv_2d};
        bool ready=true; unsigned slot=0;
        for(auto *t:{s.texture.Get(),s.normal_map.Get()}) {
            if(t) {
                auto &image=static_cast<Texture8 *>(t)->img;
                if(!image.res || image.srv==UINT_MAX) {ready=false;break;}
                image.upload_dirty(device_); r_->transition(image.res,image.state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                textures[slot]=r_->srv_cpu.at(image.srv);
            }
            ++slot;
        }
        if(!ready) {complete=false;continue;}
        // (its maps as read above; none is read here, mid-pass)
        D3D12_CPU_DESCRIPTOR_HANDLE map_views[2];
        const bool mapped=maps && mappable(o,s) && materials_.prepare(*r_,static_cast<Texture8 *>(s.texture.Get())->img,map_views,false,s.texture_identity);
        if(mapped) { textures[2]=map_views[0]; textures[3]=map_views[1]; }
        Constants c{}; XMStoreFloat4x4(&c.clip,world*XMLoadFloat4x4(&vp)); XMStoreFloat4x4(&c.normal,XMMatrixTranspose(inverse));
        // (the check: 1 green, maps; 2 red, the pack has none for this texture; 0 not looked up)
        const float check=!material_check_ || !maps || !mappable(o,s) ? 0.f : mapped ? 1.f :
                          static_cast<Texture8 *>(s.texture.Get())->img.material_state==1 ? 2.f : 0.f;
        const bool labels=material_labels_ && mappable(o,s) && !s.blend && !s.water && !s.water_sheet;
        // In the class view 3 means unassigned, 4 and up select the class colour.
        // A contributing pack retains its roughness and its existing green check.
        const bool pack_finish=mapped && material_strength_>0;
        int tile=0;
        if(labels && !pack_finish && grids)
            tile=material_grid_tile(static_cast<Texture8 *>(s.texture.Get())->img);
        if(tile) textures[3]=r_->srv_cpu.at(material_grids_.srv);
        c.maps={mapped ? material_strength_ : 0.f,material_check_ && labels && !pack_finish ? 3.f+s.label.kind : check,
                labels && !pack_finish ? float(s.label.roughness) : 0.f,float(o.alpha_mode==2 ? -tile : tile)};
        if(!o.area_input || !o.area_input->ready) {complete=false;continue;}
        const auto &environment=*o.area_input;
        XMStoreFloat4x4(&c.view,world*XMLoadFloat4x4(&view));
        const auto &primary=s.bump?environment.shader_directional:environment.directional[0];
        c.direction={primary.Direction.x,primary.Direction.y,primary.Direction.z,0};
        c.diffuse={primary.Diffuse.r,primary.Diffuse.g,primary.Diffuse.b,0};
        if(s.bump) { XMStoreFloat4(&c.direction,XMVector3TransformNormal(-XMLoadFloat4(&c.direction),inverse)); c.ambient=environment.shader_ambient; }
        else {
            XMStoreFloat4x4(&c.normal,XMMatrixTranspose(XMMatrixInverse(nullptr,world*XMLoadFloat4x4(&view))));
            XMStoreFloat4(&c.direction,XMVector3Normalize(XMVector3TransformNormal(XMLoadFloat4(&c.direction),XMLoadFloat4x4(&view))));
            c.ambient=unpack_color(environment.ambient); if(environment.light_count>1) {
            const auto &second=environment.directional[1]; c.direction2={second.Direction.x,second.Direction.y,second.Direction.z,0};
            XMStoreFloat4(&c.direction2,XMVector3Normalize(XMVector3TransformNormal(XMLoadFloat4(&c.direction2),XMLoadFloat4x4(&view))));
            c.diffuse2={second.Diffuse.r,second.Diffuse.g,second.Diffuse.b,0};
        }}
        fog_colour_=environment.fog_color;
        // Path tracing's fog: this piece's fog colour among the frame's first three (0: fog off, or a fourth colour).
        if(fog_frame_!=r_->frame) { fog_frame_=r_->frame; fog_count_=0; }
        unsigned fog_index=0;
        if(fog_enabled_) {
            const DWORD rgb=environment.fog_color&0xFFFFFF;
            for(unsigned i=0;i<fog_count_ && !fog_index;++i) if(fog_table_[i]==rgb) fog_index=i+1;
            if(!fog_index && fog_count_<3) { fog_table_[fog_count_]=rgb; fog_index=++fog_count_; }
        }
        c.fog_color=unpack_color(environment.fog_color); fog_end_=environment.fog_end; fog_seen_ok_=fog_enabled_; c.fog_params={environment.fog_start,environment.fog_end,fog_enabled_?1.f:0.f,o.normalize_normals?1.f:0.f};
        const bool eye=target.view_id==1 || target.view_id==2 || independent_view_;
        const auto &lights=eye?o.eye_local_lights:o.local_lights;
        // (The game's own light off, or made ours: none of its lights. And lamps and torches as our own lights: none of
        // the game's on a piece that writes the lamp surface; the helper lights it.)
        // The frame's lamps only (sun_lamp_points): another light of the piece's (a lamp beyond the nearest sent, a
        // ship's or a piece of furniture's own lamp) stays the game's. A cut-out leaves them out with `sun_lamps_marked_`.
        const bool own_lamps=sun_lamps_ && !s.blend && (o.alpha_mode!=1 || sun_lamps_marked_);   // (an eye too, in VR's look)
        auto light_count=game_light_off_ ? 0u : eye?o.eye_local_light_count:o.local_light_count;
        std::array<D3DLIGHT8,4> kept;
        if(own_lamps && light_count) {
            unsigned n=0;
            for(unsigned i=0;i<light_count;++i) {
                const bool ours_now=lights[i].Type==D3DLIGHT_POINT && lamp_points_ &&
                    lamp_points_->contains(lights[i].Position.x,lights[i].Position.y,lights[i].Position.z);
                if(!ours_now) kept[n++]=lights[i];
            }
            if(o.alpha_mode==1 && n<light_count) {   // a tree or a fence in our own lamp light (take_cut_lamps)
                ++cut_lamp_draws_;
                const DirectX::XMFLOAT3 &nearest_lamp=lamp_points_->first();
                const float dx=o.origin.x-nearest_lamp.x,dy=o.origin.y-nearest_lamp.y,dz=o.origin.z-nearest_lamp.z,d=dx*dx+dy*dy+dz*dz;
                if(d<cut_lamp_nearest_) { cut_lamp_nearest_=d; cut_lamp_at_=o.origin; }
            }
            light_count=n;
        }
        c.material={s.bump?1.f:0.f,o.alpha_mode==1?1.f:0.f,s.texture?1.f:0.f,float(light_count)};
        XMVECTOR eye_position{};
        if(eye) eye_position=XMMatrixInverse(nullptr,XMLoadFloat4x4(&view)).r[3];
        for(unsigned i=0;i<light_count;++i) {
            D3DLIGHT8 light=own_lamps ? kept[i] : lights[i]; auto &point=c.points[i];
            // A lamp whose program fades it by camera distance: in an eye, the game's rule from this eye's own position.
            if(eye && o.eye_local_fade[i].y>0 && light.Type==D3DLIGHT_POINT) {
                const float d=XMVectorGetX(XMVector3Length(XMVectorSet(light.Position.x,light.Position.y,light.Position.z,0)-eye_position));
                const float f=LampRegistry::camera_fade(d,o.eye_local_fade[i].x,o.eye_local_fade[i].y);
                if(f<=0) { light.Diffuse={}; light.Theta=0; light.Attenuation2=1; }
                else if(f<1) { light.Theta*=f; light.Attenuation2/=f; }
            }
            if(!s.bump && light.Type==D3DLIGHT_DIRECTIONAL) {
                XMStoreFloat4(&point.position,XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(light.Direction.x,light.Direction.y,light.Direction.z,0),XMLoadFloat4x4(&view))));
                point.position.w=-1;
            } else {
                XMStoreFloat4(&point.position,XMVector3TransformCoord(XMVectorSet(light.Position.x,light.Position.y,light.Position.z,1),s.bump?inverse:XMLoadFloat4x4(&view)));
                point.position.w=light.Range*light.Range;
            }
            // The packed program uses the source +0x60 (Theta) as power.
            // Fixed function instead uses the reciprocal-power Attenuation2.
            point.diffuse={light.Diffuse.r,light.Diffuse.g,light.Diffuse.b,light.Theta};
            point.attenuation={light.Attenuation0,light.Attenuation1,light.Attenuation2,0};
            point.ambient={light.Ambient.r,light.Ambient.g,light.Ambient.b,0};
        }
        c.half_pixel={(1.f+2*target.jitter[0])/target.width,-(1.f+2*target.jitter[1])/target.height,0,0};   // + Stage 3's shift
        if(sun_) c.half_pixel.z=-float(bias)*(target.depth==DXGI_FORMAT_D16_UNORM ? 1.f/65535 : 1.f/16777216);   // its depth bias
        // A cut-out's own pixels: its sun depth negated (ps_sun), while trees and fences cast, and always with our own light
        // (whose ordinary pixels the helper traces from the surface picture, which a cut-out does not write).
        if((sun_cutouts_ || sun_own_) && o.alpha_mode==1) c.half_pixel.w=1;
        if(sun_ && light) {   // the ray-traced sun: which light this piece receives, split from the rest (the helper traces it)
            const auto zone=[&](const D3DLIGHT8 &l){return l.Direction.x==light->light.Direction.x && l.Direction.y==light->light.Direction.y && l.Direction.z==light->light.Direction.z;};
            c.shadow_flags={0, (!s.blend || !rigid) && (!s.bump || !o.area || sun_areas_) ? 1.f : 0.f, sun_areas_ || zone(environment.directional[0])?1.f:0.f,environment.light_count>1 && zone(environment.directional[1])?1.f:0.f};
            if(night_ambient_<1.f || night_moon_<1.f) {   // darker nights: the ambient and the zone's moon, not lamps
                c.ambient.x*=night_ambient_; c.ambient.y*=night_ambient_; c.ambient.z*=night_ambient_;
                if(c.shadow_flags.z>.5f) { c.diffuse.x*=night_moon_; c.diffuse.y*=night_moon_; c.diffuse.z*=night_moon_; }
                if(c.shadow_flags.w>.5f) { c.diffuse2.x*=night_moon_; c.diffuse2.y*=night_moon_; c.diffuse2.z*=night_moon_; }
            }
            if(sun_fixed_) {   // a cave's or indoor zone's fixed light, kept as the game draws it (sun_fixed_kept_)
                c.shadow_flags.y=0;
                if(sun_fixed_light_!=1.f) {   // ... at Cave Brightness: its ambient and its own light
                    const float k=sun_fixed_light_<0.f ? 0.f : sun_fixed_light_;
                    c.ambient.x*=k; c.ambient.y*=k; c.ambient.z*=k;
                    if(c.shadow_flags.z>.5f) { c.diffuse.x*=k; c.diffuse.y*=k; c.diffuse.z*=k; }
                    if(c.shadow_flags.w>.5f) { c.diffuse2.x*=k; c.diffuse2.y*=k; c.diffuse2.z*=k; }
                }
            }
            if(sun_own_) {   // the light, the frame's handedness (the piece's and the view's), the view and the rock mode
                const bool mirrored=(XMVectorGetX(determinant)<0)!=own_view_mirrored;
                c.own={own_light.x,own_light.y,own_light.z,mirrored?-1.f:1.f};
                c.own_view={sun_only_?1.f:0.f,sun_flat_?1.f:0.f,paint_out_,0};
                // The tuning tab's shadow darkness: light moved between the ambient and the zone's light this piece
                // receives (as ps_sun_own's `receives`), so its shade gets darker or lighter and a face toward the light
                // keeps its brightness.
                float *zone_light=c.shadow_flags.y<.5f ? nullptr : c.shadow_flags.z>.5f ? &c.diffuse.x : !s.bump && c.shadow_flags.w>.5f ? &c.diffuse2.x : nullptr;
                // The zone's light as we shade with it (sun_shape): faded at the horizon, and toward our ray where the
                // crawl's try-outs move it (the piece's own rounded light then follows the ray the helper traces).
                const XMVECTOR travels=sun_ray_set_ ? XMVectorSet(sun_ray_[0],sun_ray_[1],sun_ray_[2],0) : XMVectorSet(light->light.Direction.x,light->light.Direction.y,light->light.Direction.z,0);
                if(zone_light) {
                    zone_light[0]*=sun_fade_; zone_light[1]*=sun_fade_; zone_light[2]*=sun_fade_;
                    if(sun_ray_set_) {
                        XMFLOAT4 &direction=zone_light==&c.diffuse.x ? c.direction : c.direction2;
                        if(s.bump) XMStoreFloat4(&direction,XMVector3TransformNormal(-travels,inverse));
                        else XMStoreFloat4(&direction,XMVector3Normalize(XMVector3TransformNormal(travels,XMLoadFloat4x4(&view))));
                    }
                }
                if(sun_darkness_ && zone_light) look_move_light(&c.ambient.x,zone_light,sun_darkness_);
                // Our light on everything: a piece that does not receive the zone's light as its own (a named area's:
                // in the zones looked at, the covered and indoor-lit ones) keeps its light and adds our sun or moon, for
                // the ray to keep or remove. Not a transport's blended layers (they only thin the share below).
                const bool receives=c.shadow_flags.y>.5f && (c.shadow_flags.z>.5f || (!s.bump && c.shadow_flags.w>.5f));
                if(sun_all_ && !receives && !(s.blend && rigid)) {
                    c.own_view.w=1;
                    c.own_color={light->light.Diffuse.r*sun_fade_*night_moon_,light->light.Diffuse.g*sun_fade_*night_moon_,light->light.Diffuse.b*sun_fade_*night_moon_,0};
                    XMStoreFloat4(&c.own_local,XMVector3Normalize(XMVector3TransformNormal(-travels,inverse)));
                }
                c.own_color.w=sun_flat_ ? 0.f : rock_soft_;   // (after the block above, which sets the colour)
                // The game's own light off (the check, or made ours): only the zone light this piece receives stays (no
                // ambient, no other directional light; lamps went with light_count above).
                if(game_light_off_ && !(sun_areas_ && o.area)) {
                    c.ambient.x=c.ambient.y=c.ambient.z=0;
                    if(zone_light!=&c.diffuse.x) c.diffuse.x=c.diffuse.y=c.diffuse.z=0;
                    if(zone_light!=&c.diffuse2.x) c.diffuse2.x=c.diffuse2.y=c.diffuse2.z=0;
                }
            }
        }
#ifdef XI12_SCENE_DEBUG
        if(trace_) {
            fprintf(trace_,"owned placement %u asset %u surface %u kind %u bump %u blend %u bias %u fog %u normalize %u area %u tex %p normal %p lights %u\n",
                unsigned(o.producer),unsigned(draw.asset->source),draw.surface,draw.asset->kind,unsigned(s.bump),unsigned(s.blend),bias,unsigned(fog_enabled_),unsigned(o.normalize_normals),unsigned(o.area),s.texture.Get(),s.normal_map.Get(),o.local_light_count);
            const auto vector=[&](const char *name,const XMFLOAT4 &v){fprintf(trace_," %s(%.9g %.9g %.9g %.9g)",name,v.x,v.y,v.z,v.w);};
            vector("direction",c.direction); vector("diffuse",c.diffuse); vector("ambient",c.ambient); vector("direction2",c.direction2); vector("diffuse2",c.diffuse2);
            vector("fog_color",c.fog_color); vector("fog_params",c.fog_params); vector("material",c.material); vector("shadow_flags",c.shadow_flags); fputc('\n',trace_);
            fprintf(trace_," cull reverse=%u two_sided=%u\n",unsigned(o.reverse_cull),unsigned(s.two_sided));
            if(!s.vertices.empty()) {
                const auto &v=s.vertices.front();
                fprintf(trace_," vertex0 pos %.9g %.9g %.9g normal %.9g %.9g %.9g color %08x uv %.9g %.9g\n",
                    v.position.x,v.position.y,v.position.z,v.normal.x,v.normal.y,v.normal.z,v.color,v.uv.x,v.uv.y);
            }
            for(unsigned n=0;n<4;++n) { const auto &m=c.clip; fprintf(trace_," clip%u(%.9g %.9g %.9g %.9g)\n",n,m.m[0][n],m.m[1][n],m.m[2][n],m.m[3][n]); }
            for(unsigned n=0;n<o.local_light_count;++n) {vector("point_position",c.points[n].position); vector("point_diffuse",c.points[n].diffuse); vector("point_attenuation",c.points[n].attenuation); vector("point_ambient",c.points[n].ambient);fputc('\n',trace_);}
        }
#endif
        // (Under a fixed light with the game's sky, a named area's pieces keep the game's own fill: the sea floor's blue.)
        if(bounce && !(sun_areas_ && o.area)) {
            c.bounce={1,bounce_.strength,bounce_.floor,bounce_.alone?1.f:0.f}; c.view_to_world=view_to_world;
            c.least={bounce_.least[0],bounce_.least[1],bounce_.least[2],0};
            memcpy(c.bounce_grid,bounce_.grid,sizeof c.bounce_grid); c.bounce_middle=bounce_.middle;
            // Closed-in places, where our ray traces the zone's light (a cave's kept light has no piece receiving it).
            if(sun_own_ && !sun_fixed_ && bounce_.closed_edge>0) c.closed={bounce_.closed_edge,bounce_.closed_light,0,0};
            c.closed.w=bounce_.closed_view;
        }
        c.closed.z=float(fog_index+((scene.lamp_glass(o,*draw.asset)>>draw.surface)&1?4u:0u));
        const auto constants=r_->upload(sizeof c,256); if(!constants.cpu) {complete=false;continue;} memcpy(constants.cpu,&c,sizeof c);
        const int clamp=o.alpha_mode==2?1:0;
        if(!sampler_ready[clamp]) {
            D3D12_SAMPLER_DESC samplers[2]{samplers_[0],samplers_[1]};
            for(auto &sampler:samplers) {
                if(!sampler.MaxAnisotropy) { sampler.Filter=D3D12_FILTER_MIN_MAG_MIP_LINEAR; sampler.MaxLOD=FLT_MAX; sampler.MaxAnisotropy=1; sampler.ComparisonFunc=D3D12_COMPARISON_FUNC_NEVER; }
                add_mip_bias(sampler,target.mip_bias);   // world texture sharpness, main view only
                add_aniso(sampler,aniso_);
            }
            samplers[0].AddressU=samplers[0].AddressV=clamp?D3D12_TEXTURE_ADDRESS_MODE_CLAMP:D3D12_TEXTURE_ADDRESS_MODE_WRAP;
            sampler_tables[clamp]=r_->gpu_sampler_table(samplers,2); sampler_ready[clamp]=true;
        }
        if(pso!=bound_pso) {r_->list->SetPipelineState(pso); bound_pso=pso;}
        r_->list->SetGraphicsRootConstantBufferView(0,constants.gpu);
        if(textures[0].ptr!=bound_textures[0] || textures[1].ptr!=bound_textures[1] || textures[2].ptr!=bound_textures[2] || textures[3].ptr!=bound_textures[3]) {
            r_->list->SetGraphicsRootDescriptorTable(1,r_->gpu_srv_table(textures,4));
            for(unsigned i=0;i<4;++i) bound_textures[i]=textures[i].ptr;
        }
        if(clamp!=bound_sampler) {r_->list->SetGraphicsRootDescriptorTable(2,sampler_tables[clamp]); bound_sampler=clamp;}
        if(draw.pose>=b.positions.size()) {complete=false;continue;}
        const D3D12_VERTEX_BUFFER_VIEW streams[]{b.positions[draw.pose],b.attributes};
        r_->list->IASetVertexBuffers(0,2,streams); r_->list->IASetIndexBuffer(&b.indices); r_->list->DrawIndexedInstanced(b.count,1,0,0,0);
        // Surfaces that write depth; see-through ones (no depth) keep the motion of what is behind them.
        if(motion_ && (o.family==SceneFamily::Fixed || o.family==SceneFamily::Transport || o.moving || b.positions.size()>1) && (!s.blend || rigid))
            record_motion(o,draw,b,bias,textures[0]);
    }
    if(sun_) r_->list->OMSetRenderTargets(1,&target.rtv,FALSE,&target.dsv);   // the sun's two targets go with our scenery
    return complete;
}
// Where the piece was last frame: a moving-zone piece from the zone's matrix then (drawn last frame or not); any other
// from what the main view showed of it last frame. Its pose then only when it is the same level of detail (each level
// has its own poses): otherwise the pose now. A piece first shown, or a new level of a still piece: camera motion only.
void SceneryRenderer::record_motion(const SceneObject &o,const Draw &draw,const SurfaceBuffer &b,unsigned bias,D3D12_CPU_DESCRIPTOR_HANDLE texture) {
    const auto &shown=motion_->piece(o.key,o.generation,draw.asset,draw.pose,o.world);
    const bool same_level=shown.before && shown.before_asset==draw.asset && shown.before_pose<b.positions.size();
    XMFLOAT4X4 before_world; unsigned before_pose=same_level?shown.before_pose:draw.pose;
    if(o.moving && motion_->moving_still) before_world=o.world;
    else if(o.moving && motion_->moving_ready) XMStoreFloat4x4(&before_world,XMLoadFloat4x4(&o.world)*XMLoadFloat4x4(&motion_->moving_step));
    else if(same_level) before_world=shown.before_world;
    else return;
    const bool moved=memcmp(&before_world,&o.world,sizeof o.world)!=0;
    if(!moved && before_pose==draw.pose) return;
    // Leaves and grass: the draw's own cut-out (ps_main): the base map's alpha (the null view, alpha 0, for a bump surface
    // without one), or alpha 1 for a plain surface without a texture, times the vertex alpha.
    const auto &s=draw.asset->surfaces[draw.surface];
    const uint32_t cut=o.alpha_mode!=1 ? 0u : !s.bump && !s.texture ? 2u : 1u;
    motion_->draws.push_back({b.positions[draw.pose],b.positions[before_pose],b.indices,D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST,0,b.count,
        o.world,before_world,moved?MotionScenery:MotionWind,float(bias),&o,cut?b.attributes:D3D12_VERTEX_BUFFER_VIEW{},
        cut==1?texture:D3D12_CPU_DESCRIPTOR_HANDLE{},cut,o.alpha_mode==2?1u:0u});
}
}
