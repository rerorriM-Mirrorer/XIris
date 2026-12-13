#pragma once
#include "scene_registry.hpp"
#include "lamp_points.hpp"
#include "material_maps.hpp"
#include <cstdio>
#include <functional>

namespace xi12::native {
struct MotionSink;
struct SceneryTarget {
    unsigned width=0,height=0;
    DXGI_FORMAT color=DXGI_FORMAT_UNKNOWN,depth=DXGI_FORMAT_UNKNOWN;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{},dsv{};
    unsigned view_id=0; // main, left, right
    // the main view's camera shift (pixels of this target, x right, y down) and world texture bias.
    // Zero for every other target (eyes, the names layer, debug views).
    float jitter[2]{};
    float mip_bias=0;
};
// The frame's camera shift and texture bias for a main-view draw into the world picture.
struct LookShift { float x=0,y=0,bias=0; };
// A world sampler's mip bias, added to the game's own and clamped to D3D12's range.
inline void add_mip_bias(D3D12_SAMPLER_DESC &s,float bias) {
    if(bias) s.MipLODBias=s.MipLODBias+bias<-16.f?-16.f:s.MipLODBias+bias>15.99f?15.99f:s.MipLODBias+bias;
}
// A world sampler made 16x anisotropic (look_settings.hpp's aniso) where the game samples through its mips; one without
// mips keeps the game's filter. The game's scenery shrinks its textures by the nearest texel (MINFILTER point, MIPFILTER
// linear: the log's "scenery sampler" line, Lower Jeuno and Rolanberry), which is what shimmers and blurs at a
// slant; anisotropic filtering replaces that too.
inline void add_aniso(D3D12_SAMPLER_DESC &s,bool on) {
    if(on && s.MaxLOD>s.MinLOD) s.Filter=D3D12_FILTER_ANISOTROPIC, s.MaxAnisotropy=16;
}
// Common color consumer. Cameras/overlays/observation are not part of this class.
class SceneryRenderer {
public:
    void init(Device &device, Renderer &renderer) { device_ = &device; r_ = &renderer; }
    void shutdown();
    bool render(const SceneRegistry &scene, Image &color, Image &depth, const DirectX::XMFLOAT4X4 &view_projection,
        const DirectX::XMFLOAT3 &eye, const ZoneLight *light, const DirectX::XMFLOAT4X4 &view, const LookShift &shift = {});
    bool render(const SceneRegistry &scene, const SceneryTarget &target, const DirectX::XMFLOAT4X4 &view_projection,
        const DirectX::XMFLOAT3 &eye, const ZoneLight *light, const DirectX::XMFLOAT4X4 &view);
    void material_state(const D3D12_SAMPLER_DESC (&samplers)[2]) { memcpy(samplers_,samplers,sizeof samplers_); }
    void fog_state(bool enabled) { fog_enabled_=enabled; }
    void fill_state(bool wireframe) { wireframe_=wireframe; }
    // A flat view that is not the game camera (detached inspection camera) takes the independent-view lamp inputs.
    void independent_view(bool enabled) { independent_view_=enabled; }
    unsigned last_surfaces() const { return last_surfaces_; }
    // set only around the main view's draw into the world picture. Pieces that can move (doors, levers, lifts,
    // ride-zone and rigid pieces, posed plants) keep what was shown; what moved since last frame is recorded.
    void motion(MotionSink *sink) { motion_=sink; }
    // the ray-traced sun: the next render also writes the sun term and our depth into these targets (the world
    // picture's size, already cleared); null for none. `cutouts`: trees and fences cast, so a cut-out's own pixels
    // are marked for the helper. Our own sun and moon light when
    // `targets[2]` (the surface picture) is given: our scenery that is not a cut-out is lit from its true face, and
    // cut-outs are marked; `sun_only`: its term is our light alone (the "sun only" view); `flat`: the rounded-rock mode;
    // `darkness`: the tuning tab's shadow darkness (look_move_light on each draw's light constants, -1 to 1).
    // `game_light` off: no light of the game's own on our scenery (our sun or moon, the light meters and our lamps light
    // it; a check, with our own light); `paint_out`: how much of the shade in its painted vertex colours is taken out
    // (0 none, 1 all; look_settings.hpp's paint_shade). `all`: our light on everything: a piece whose
    // own light is not the zone's keeps it and adds our sun or moon, traced like the rest.
    // Round rock's cut softened, 0 to 1 (look_settings.hpp's rock_soft; set before sun_targets each frame).
    void rock_soft(float soft) { rock_soft_=soft; }
    // Darker nights: the factors on the zone's ambient and on its sun or moon (1: the game's), set with rock_soft.
    void night(float ambient,float moon) { night_ambient_=ambient; night_moon_=moon; }
    // Material maps (material_maps.hpp) on our own light's pieces, their tilt at `strength` (0: none; 1 as the pack made
    // it), from the pack in `dir` (opened at the first use), set with rock_soft. A bump piece takes them in place of the
    // game's own bump map where its texture has them. `check`: the check view, green where a texture has maps, red where
    // the pack has none for it (at any strength, 0 too).
    void material_maps(float strength,const std::wstring &dir,bool check,bool labels) {
        material_strength_=strength; material_check_=check; material_labels_=labels;
        if((strength>0 || check) && r_) materials_.open(*r_,dir);
    }
    std::string material_state() const { return material_strength_>0 || material_check_ ? materials_.state() : "off"; }
    // The finish grids (material_maps.cpp) for a character's draw, made ready now: nullptr without the labels (path
    // tracing's Reflections by Surface) or while they are not on the GPU.
    Image *material_grids();
    // The water's surfaces in reach of the main view's last selection (path tracing's water mirrors): each piece at its
    // height in the world with its box on the ground (min x, min z, max x, max z); pieces at one height that touch are
    // one.
    struct Water { float height, box[4]; };
    const std::vector<Water> &water() const { return water_; }
    // The game's water, a trial (look_settings.hpp's `water`), with our own light: the zone's water map on our scenery
    // (the game's paint kept under the water's level, each pixel's depth under it for path tracing's mirror).
    void water_on(bool on) { water_on_=on; }
    // Where the game's fog ends for the piece our scenery last drew (its area's; units from the eye), for the air's
    // thickness; false before any piece, or when the game's fog was off for it.
    bool fog_range(float &end) const { end=fog_end_; return fog_seen_ok_; }
    // The game's fog colour of the last piece drawn (D3DCOLOR): the helper's true picture fogs toward it.
    DWORD fog_colour() const { return fog_colour_; }
    // ... and the first three fog colours this frame's pieces drew with (0x00RRGGBB; unused: 0): a piece's own is told
    // to the helper by its place among them (the lamp surface, fog_marked), since each area has its own.
    void fog_table(uint32_t out[3]) const { for(unsigned i=0;i<3;++i) out[i]=i<fog_count_ ? fog_table_[i] : 0; }
    // 16x anisotropic filtering of the pieces' textures in the colour passes (look_settings.hpp's aniso; set with
    // material_state each frame).
    void aniso(bool on) { aniso_=on; }
    // `fixed`: the zone's light is not the sun or moon and is kept as the game draws it (sun_fixed_kept_): no piece takes it
    // as our sun (none receives it: nothing to trace), while the pieces still write the lamp surface.
    // `areas`: the zone's light is a fixed one under the game's own sky (Al'Taieu): every piece's own directional light is
    // that sun's share, so an area's own light (the sea floor's) keeps its colour and takes the zone's shadows.
    void sun_targets(const D3D12_CPU_DESCRIPTOR_HANDLE *targets,bool cutouts=false,bool sun_only=false,bool flat=false,float darkness=0,
                     bool game_light=true,float paint_out=0.f,bool all=false,bool fixed=false,float fixed_light=1.f,bool areas=false) {
        sun_fixed_=targets!=nullptr && fixed; sun_fixed_light_=sun_fixed_ ? fixed_light : 1.f; sun_areas_=targets!=nullptr && areas;
        sun_=targets!=nullptr; sun_cutouts_=sun_ && cutouts; sun_own_=sun_ && targets[2].ptr && own_vs_ && own_ps_;
        sun_only_=sun_own_ && sun_only; sun_flat_=sun_own_ && flat; sun_darkness_=sun_own_ ? darkness : 0.f;
        game_light_off_=sun_own_ && !game_light; paint_out_=sun_own_ && paint_out>0.f ? (paint_out<1.f ? paint_out : 1.f) : 0.f; sun_all_=sun_own_ && all;
        if(targets) { sun_rtv_[0]=targets[0]; sun_rtv_[1]=targets[1]; sun_rtv_[2]=targets[2]; sun_rtv_[3]=targets[3]; }
        // Lamps and torches as our own lights (targets[3], the lamp surface, with our own light): the pieces that write it
        // leave the game's lamp light out; the helper lights them by itself.
        sun_lamps_=sun_own_ && targets[3].ptr;
        if(!sun_lamps_) { lamp_points_=nullptr; sun_lamps_marked_=false; }
        sun_paint_=false;
    }
    // ... each pixel's own colour as layered (LookSunTargets::paint, after sun_targets): a sixth target with the lamp
    // surface; our own light's solid pieces write their own colour, its ground layers blend theirs over it by their alpha.
    void sun_paint(D3D12_CPU_DESCRIPTOR_HANDLE target) { sun_paint_=sun_lamps_ && target.ptr; if(sun_paint_) sun_paint_rtv_=target; }
    // ... the lamps the helper lights by this frame (their points, kept by the caller until render() returns): a piece
    // leaves only these out of the game's lamp light. `marked`: trees and fences (cut-outs) leave them out too.
    void sun_lamp_points(const LampPoints *points,bool marked) {
        lamp_points_=sun_lamps_ && points && !points->empty() ? points : nullptr; sun_lamps_marked_=sun_lamps_ && marked;
    }
    // With our own light, the zone's sun or moon as the next render shades with it: its colour times `fade`
    // (the horizon fade) and toward `ray` (world space, the direction the light travels; null: the game's own).
    void sun_shape(float fade,const float *ray) {
        sun_fade_=fade; sun_ray_set_=ray!=nullptr;
        if(ray) { sun_ray_[0]=ray[0]; sun_ray_[1]=ray[1]; sun_ray_[2]=ray[2]; }
    }
    // Bounce light: the next render lights our scenery from the helper's
    // light meters in place of the game's flat ambient, wherever they know the place; null for none. `pictures`: the
    // meters' light and reach (views; the caller keeps them readable by pixel shaders for the draw); `grid`: each grid's first cell and its meter spacing; `strength`: the meters' light
    // scaled; `floor`: the least light, as a share of the game's ambient; `alone`: the check view, the meters' light alone.
    struct Bounce {
        D3D12_CPU_DESCRIPTOR_HANDLE pictures[2]{};
        DirectX::XMFLOAT4 grid[3]{};
        DirectX::XMFLOAT4 middle{};   // the point the grids are centred on; w: cells up or down to each grid's middle
        float strength=1,floor=0;
        float least[3]{};   // the least light anywhere, a colour (min_light of the zone's ambient; 0: none)
        bool alone=false;
        // Closed-in places (lamps_enclosed): the open sky's edge (bounce_closed; 0: off), how much of the game's light is
        // kept there (the indoor dial), the check view.
        float closed_edge=0,closed_light=1;
        float closed_view=0;
        // Path tracing reads the relief's share of the meters' light from the lamp surface (scenery_renderer.cpp's
        // relief_marked).
        bool relief=false;
    };
    void bounce(const Bounce *b) { bounce_on_=b!=nullptr; if(b) bounce_=*b; }
    // What bounce() last set (VR: the frame's meters, kept for both eyes' draws).
    const Bounce *bounce_now() const { return bounce_on_ ? &bounce_ : nullptr; }
    // Our own sun light's shaders are ready (made with the rest at the first draw; false before it, or when they failed).
    bool own_ready() { return pipeline() && own_vs_ && own_ps_; }
    // ... and a cut-out can write the lamp surface (marked pixels may then take our own lamp light).
    bool cut_ready() const { return cut_ps_!=nullptr; }
    // The cut-out draws (trees, fences) that left lamps of ours out since the last call, and where the one nearest the
    // first lamp point (the lamp nearest the eye) stands.
    unsigned take_cut_lamps(DirectX::XMFLOAT3 &at) {
        const unsigned n=cut_lamp_draws_; at=cut_lamp_at_; cut_lamp_draws_=0; cut_lamp_nearest_=FLT_MAX; return n;
    }
    // The base map's sampler as a main-view draw of alpha mode 2 (clamp) or any other (wrap) samples it, with `mip_bias`.
    D3D12_SAMPLER_DESC base_sampler(bool clamp,float mip_bias,bool filtered=true) const;   // filtered: with aniso
    bool covers(const SceneRegistry &scene, const SceneObject &object) const;
    bool covers_eye(const SceneRegistry &scene, const SceneObject &object) const;
#ifdef XI12_SCENE_DEBUG
    void inspection_filter(unsigned filter) { inspection_filter_=filter; }
    // Game-only comparison view: the main view still chooses its pieces (so the game's covered draws stay suppressed),
    // but none is drawn.
    void select_main(const SceneRegistry &scene,const DirectX::XMFLOAT4X4 &view_projection,const DirectX::XMFLOAT3 &eye) {
        bool complete=true; last_surfaces_=unsigned(select(scene,view_projection,eye,0,complete).size());
    }
    void dump_views(FILE *file) const;
    const D3D12_SAMPLER_DESC &material_sampler(unsigned i) const {return samplers_[i];}
    void trace_draws(FILE *file) {trace_=file;}
#endif
private:
    struct SurfaceBuffer;
    // One surface to draw. The registry's piece keeps the asset alive for the frame; the buffer is resolved once
    // in select (no map lookup per draw).
    struct Draw { const SceneObject *object; const SceneryAsset *asset; const SurfaceBuffer *buffer; unsigned surface,pose; float distance; };
    // Valid until the next select: the scratch lists are kept between calls so a view costs no allocation.
    const std::vector<Draw> &select(const SceneRegistry &scene,const DirectX::XMFLOAT4X4 &view_projection,const DirectX::XMFLOAT3 &eye,unsigned view_id,bool &complete);
#ifdef XI12_SCENE_DEBUG
    unsigned inspection_filter_=0;
    struct ViewSample {uint64_t frame=UINT64_MAX,epoch=0; unsigned lods[3]{},surfaces=0; DirectX::XMFLOAT3 eye{}; DirectX::XMFLOAT4X4 clip{}; std::vector<uintptr_t> inherited,selected,outside;};
    std::array<ViewSample,3> views_{};
    FILE *trace_=nullptr;
#endif
    struct SurfaceBuffer {
        D3D12_VERTEX_BUFFER_VIEW attributes{};
        std::vector<D3D12_VERTEX_BUFFER_VIEW> positions;
        D3D12_INDEX_BUFFER_VIEW indices{};
        unsigned count = 0;
    };
    // A model's copy in graphics memory: one range of the renderer's buffer memory, per surface its vertices, the
    // positions of each pose and its indices.
    struct AssetBuffers {
        std::weak_ptr<SceneryAsset> owner;
        GpuRange memory;
        std::vector<SurfaceBuffer> surfaces;
    };
    Device *device_ = nullptr;
    Renderer *r_ = nullptr;
    MotionSink *motion_ = nullptr;
    void record_motion(const SceneObject &o, const Draw &draw, const SurfaceBuffer &b, unsigned bias, D3D12_CPU_DESCRIPTOR_HANDLE texture);
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3DBlob> vs_, ps_,sun_ps_;
    Microsoft::WRL::ComPtr<ID3DBlob> own_vs_,own_ps_,layer_ps_;   // our own sun light's shaders (null: unavailable)
    Microsoft::WRL::ComPtr<ID3DBlob> cut_ps_;           // ... and a cut-out's, writing the lamp surface (null: cut-outs write none)
    bool sun_=false,sun_cutouts_=false;           // the next render writes the sun term and its depth (sun_targets)
    bool sun_own_=false,sun_only_=false,sun_flat_=false;   // ... lit by our own sun light (sun_targets)
    float rock_soft_=0;                                     // ... round rock's cut softened (rock_soft)
    MaterialMaps materials_; float material_strength_=0; bool material_check_=false, material_labels_=false;
    Image material_grids_;
    bool aniso_=false;                                      // 16x filtering in the colour passes (aniso)
    float night_ambient_=1,night_moon_=1;                   // darker nights (night)
    float fog_end_=0.f; bool fog_seen_ok_=false;             // where the last piece's fog ends (fog_range)
    std::vector<Water> water_;
    // The zone's water map as a texture (SceneRegistry::water_map, by its generation), with our own light and water_on.
    // A map of the zone's as a texture (our own water's, the game's sea sheets'), made anew when its generation changes.
    struct MapTexture { Microsoft::WRL::ComPtr<ID3D12Resource> res; UINT srv=UINT_MAX; uint64_t generation=UINT64_MAX; };
    bool water_on_=false; MapTexture water_tex_,sheets_tex_,inside_tex_;
    bool map_upload(MapTexture &t,uint64_t generation,int width,int height,DXGI_FORMAT format,const std::function<void(uint32_t *row,UINT y)> &fill);
    void map_release(MapTexture &t);
    void note_water(const DirectX::XMFLOAT4X4 &world,const ScenerySurface &surface);
    DWORD fog_colour_=0;                                    // the last piece's fog colour (fog_colour)
    DWORD fog_table_[3]{}; unsigned fog_count_=0; uint64_t fog_frame_=UINT64_MAX;   // the frame's fog colours (fog_table)
    float sun_darkness_=0;                                  // ... with the tuning tab's shadow darkness
    float sun_fade_=1,sun_ray_[3]{}; bool sun_ray_set_=false;   // ... its colour's fade and its direction (sun_shape)
    bool game_light_off_=false;                             // ... and its check
    float paint_out_=0.f;                                   // ... the painted colours' shade taken out (0 none to 1 all)
    bool sun_all_=false;                                    // ... on everything: pieces lit by another light add ours
    bool bounce_on_=false;                                  // the next render reads the light meters (bounce)
    Bounce bounce_;
    unsigned bounce_parameter_=0;                           // their table's place in the root signature
    D3D12_CPU_DESCRIPTOR_HANDLE sun_rtv_[4]{};
    bool sun_lamps_=false;                                  // ... and the lamp surface as a fifth target (sun_targets)
    bool sun_paint_=false; D3D12_CPU_DESCRIPTOR_HANDLE sun_paint_rtv_{};   // ... and the layered own colour as a sixth (sun_paint)
    const LampPoints *lamp_points_=nullptr; bool sun_lamps_marked_=false;   // (sun_lamp_points)
    bool sun_fixed_=false;                                  // (sun_targets' `fixed`)
    float sun_fixed_light_=1.f;                             // ... and how much of that fixed light is kept (Cave Brightness)
    bool sun_areas_=false;                                  // (sun_targets' `areas`)
    unsigned cut_lamp_draws_=0; float cut_lamp_nearest_=FLT_MAX; DirectX::XMFLOAT3 cut_lamp_at_{};             // (take_cut_lamps)
    std::unordered_map<uint64_t, Microsoft::WRL::ComPtr<ID3D12PipelineState>> pipelines_;
    std::unordered_map<const SceneryAsset *, AssetBuffers> assets_;
    uint64_t uploaded_epoch_ = UINT64_MAX;
    uint64_t uploaded_surface_version_ = UINT64_MAX;
    bool pipeline_attempted_ = false;
    D3D12_SAMPLER_DESC samplers_[2]{};
    bool fog_enabled_=false, independent_view_=false, wireframe_=false;
    unsigned last_surfaces_=0;
    bool pipeline();
    // ours: a draw lit by our own sun light (with it on: not a cut-out).
    ID3D12PipelineState *state(DXGI_FORMAT color, DXGI_FORMAT depth, const ScenerySurface &surface, bool reverse_cull, unsigned bias, bool rigid=false,bool ours=false,bool layer=false);
    const AssetBuffers *upload(const std::shared_ptr<SceneryAsset> &asset);
    std::vector<Draw> draws_, blend_;
};
}
