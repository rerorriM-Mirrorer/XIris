#include "rt_assets.hpp"
#include "rt_pack.hpp"
#include "../rtworker/mirror.hpp"
#include "sun_casters.hpp"
#include "xi.hpp"
#include <algorithm>
#include <chrono>
#include <cfloat>
#include <climits>
#include <cmath>
#include <unordered_map>

namespace xi12::native {
using Microsoft::WRL::ComPtr;
namespace {
constexpr uint32_t kAllPoses = UINT32_MAX;   // the sun's key: one shape holds every pose of a model
uint32_t model_poses(const SceneryAsset &asset) { return (std::max)(1u, uint32_t(asset.surfaces.front().poses.size())); }
// The game's own light on a piece (Placement::fill and fill_light): what the game gives it where it invents light (a
// closed room, a cave), for the light meters to carry instead of the game drawing it: its area's
// flat fill, and its directional lights as one light (their colours summed, the way toward them weighted by brightness).
void game_fill(const SceneObject &o, uint32_t &fill, uint32_t &fill_light) {
    fill = fill_light = 0u;
    if (!o.area_input || !o.area_input->ready) return;
    const SceneryInputs &e = *o.area_input;
    const float a[3]{float((e.ambient >> 16) & 255) / 255, float((e.ambient >> 8) & 255) / 255, float(e.ambient & 255) / 255};
    for (unsigned k = 0; k < 3; ++k) fill |= uint32_t((std::min)((std::max)(a[k] * 127.5f + 0.5f, 0.f), 255.f)) << (8 * k);
    float c[3]{}, way[3]{};
    for (unsigned i = 0; i < e.light_count && i < 2; ++i) {
        const D3DLIGHT8 &l = e.directional[i];
        const float len = std::sqrt(l.Direction.x * l.Direction.x + l.Direction.y * l.Direction.y + l.Direction.z * l.Direction.z);
        if (!(len > 0)) continue;
        const float bright = 0.299f * l.Diffuse.r + 0.587f * l.Diffuse.g + 0.114f * l.Diffuse.b;
        if (!(bright > 0)) continue;
        c[0] += l.Diffuse.r; c[1] += l.Diffuse.g; c[2] += l.Diffuse.b;
        way[0] -= bright * l.Direction.x / len; way[1] -= bright * l.Direction.y / len; way[2] -= bright * l.Direction.z / len;
    }
    const float sum = std::fabs(way[0]) + std::fabs(way[1]) + std::fabs(way[2]);
    if (!(sum > 0)) return;
    float ox = way[0] / sum, oy = way[1] / sum;   // octahedral, as look_bounce_read.hlsli's bounce_oct
    if (way[2] < 0) {
        const float x = ox, y = oy;
        ox = (1 - std::fabs(y)) * (x >= 0 ? 1.f : -1.f);
        oy = (1 - std::fabs(x)) * (y >= 0 ? 1.f : -1.f);
    }
    const auto unit = [](float v, float most) { return uint32_t((std::min)((std::max)(v + 0.5f, 0.f), most)); };
    fill_light = unit((ox * 0.5f + 0.5f) * 255, 255) | unit((oy * 0.5f + 0.5f) * 255, 255) << 8 |
                 unit(c[0] * 0.5f * 31, 31) << 16 | unit(c[1] * 0.5f * 63, 63) << 21 | unit(c[2] * 0.5f * 31, 31) << 27;
}
}
void RtAssets::release(Shared &s) {
    if (s.buffer_handle)
        CloseHandle(s.buffer_handle);
    if (s.ready_handle)
        CloseHandle(s.ready_handle);
    for (auto h : s.texture_handles)
        if (h)
            CloseHandle(h);
    for (auto &texture : s.textures)
        renderer_.release_later(texture.Detach());
    renderer_.release_later(s.buffer.Detach());
    renderer_.release_later(s.ready.Detach());
    s.buffer_handle = s.ready_handle = nullptr;
    s.texture_handles.clear();
    s.textures.clear();
}
void RtAssets::clear_assets() {
    for (auto &[key, asset] : assets_)
        release(asset);
    assets_.clear();
    colour_stats_[0] = colour_stats_[1] = colour_stats_[2] = 0;
    epoch_ = UINT64_MAX;
    worker_ = 0;
}
uint64_t RtAssets::texture_version(const SceneryAsset &asset,bool alpha) {
    if(!alpha && !ray_textures_)return 0;
    uint64_t h=1469598103934665603ull;
    for(const auto &surface:asset.surfaces) if(!surface.blend && surface.texture) {
        auto &image=static_cast<Texture8 *>(surface.texture.Get())->img;
#ifdef XI12_SCENE_DEBUG
        image.m4_track_texture=true;const auto version=image.m4_texture_revision;
#else
        const uint64_t version=0;
#endif
        h^=uint64_t(reinterpret_cast<uintptr_t>(image.res));h*=1099511628211ull;h^=version;h*=1099511628211ull;
    }
    return h;
}
bool RtAssets::send(const std::shared_ptr<SceneryAsset> &asset, uint32_t pose_count, bool alpha,
                    uint64_t epoch, const Key &key, rt::AssetSlot &slot) {
    send_refused_ = true;
    // Each surface's texture; an alpha shape's go too, so they must be plain copyable textures.
    const auto &surfaces = asset->surfaces;
    std::vector<RtTexture> textures(surfaces.size());
    std::vector<Image *> surface_images(surfaces.size());
    for (size_t i = 0; i < surfaces.size(); ++i) {
        const auto &s = surfaces[i];
        if (s.blend || s.water_sheet || s.vertices.empty() || s.indices.empty() || !s.texture)
            continue;
        Image &image = static_cast<Texture8 *>(s.texture.Get())->img;
        textures[i].image = surface_images[i] = &image;
        // Its average colour for bounce light (a cut-out's by its alpha), from the game's own copy of its pixels.
        textures[i].colour = texture_colour(image, alpha, 0x808080);
        ++colour_stats_[0];
        colour_stats_[1] += textures[i].colour == 0;
        colour_stats_[2] += textures[i].colour == 0x808080;
        if (!alpha && !ray_textures_)
            continue;
        // (a cut-out cannot go without its texture; an opaque part then keeps its average colour for every ray)
        if (!image.res || image.rt || image.ds) {
            if (alpha)
                return false;
            continue;
        }
        const auto desc = image.res->GetDesc();
        const auto &format = format_info(image.format);
        if (desc.SampleDesc.Count != 1 || format.srv == DXGI_FORMAT_UNKNOWN) {
            if (alpha)
                return false;
            continue;
        }
        // The view the raster uses: a 4444 texture expanded to 8888 (no B4G4R4A4 on this card) keeps its 8888 view.
        const DXGI_FORMAT view = desc.Format == format.dxgi ? format.srv : desc.Format;
        textures[i] = {&image, uint32_t(desc.Width), desc.Height, uint32_t(view), format.mapping, textures[i].colour};
    }
    RtShape shape;
    if (pack_rt_shape(surfaces, textures.data(), 0, pose_count, alpha, shape))
        return false;
    send_refused_ = false;   // (the model itself can go: a failure from here on is for want of room)
    std::vector<Image *> images;   // per shape texture
    for (const uint32_t surface : shape.texture_surface)
        images.push_back(surface_images[surface]);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = shape.bytes.size();
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    Shared shared;
    // Under Wine no fence is shared (look_relay.hpp): the helper goes by our own fence's value instead (ready_after).
    // Nor a buffer: the bytes go as a texture, which the helper copies into a buffer of its own (mirror.hpp).
    const bool cpu_fences = renderer_.look_link.cpu_fences();
    uint32_t mirror_width = 0, mirror_height = 0;
    if (cpu_fences)
        mirror::size(shape.bytes.size(), mirror_width, mirror_height);
    HRESULT hr = cpu_fences ? mirror::make(renderer_.dev, mirror_width, mirror_height, D3D12_RESOURCE_STATE_COPY_DEST, IID_PPV_ARGS(&shared.buffer))
                            : renderer_.dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                                     nullptr, IID_PPV_ARGS(&shared.buffer));
    if (SUCCEEDED(hr) && !cpu_fences)
        hr = renderer_.dev->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&shared.ready));
    static LONG next_serial = 0;
    const uint32_t serial = uint32_t(InterlockedIncrement(&next_serial));
    wchar_t name[128];
    rt::asset_name(name, GetCurrentProcessId(), serial, L'b');
    if (SUCCEEDED(hr))
        hr = renderer_.dev->CreateSharedHandle(shared.buffer.Get(), nullptr, GENERIC_ALL, name, &shared.buffer_handle);
    rt::asset_name(name, GetCurrentProcessId(), serial, L'f');
    if (SUCCEEDED(hr) && !cpu_fences)
        hr = renderer_.dev->CreateSharedHandle(shared.ready.Get(), nullptr, GENERIC_ALL, name, &shared.ready_handle);
    shared.textures.resize(images.size());shared.texture_handles.resize(images.size());
    for(size_t i=0;i<images.size() && SUCCEEDED(hr);++i) {
        auto texdesc=images[i]->res->GetDesc();texdesc.Flags=D3D12_RESOURCE_FLAG_NONE;
        hr=renderer_.dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_SHARED,&texdesc,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&shared.textures[i]));
        rt::asset_texture_name(name,GetCurrentProcessId(),serial,uint32_t(i));
        if(SUCCEEDED(hr))hr=renderer_.dev->CreateSharedHandle(shared.textures[i].Get(),nullptr,GENERIC_ALL,name,&shared.texture_handles[i]);
    }
    if (FAILED(hr)) {
        release(shared);
        return false;
    }
    renderer_.ensure_open();
    for(auto *image:images)image->upload_dirty(device_);
    const UINT64 upload_bytes = cpu_fences ? UINT64(mirror_width) * 4 * mirror_height : shape.bytes.size();
    const auto allocation = renderer_.upload(upload_bytes, cpu_fences ? D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT : 16);
    if (!allocation.cpu) {
        release(shared);
        return false;
    }
    renderer_.ensure_open();   // short of upload room, upload_dirty or upload submitted (closed) the list: the copies go in a new one
    for(size_t i=0;i<images.size();++i) {
        auto &image=*images[i];const auto before=image.state;
        renderer_.transition(image.res,image.state,D3D12_RESOURCE_STATE_COPY_SOURCE);
        renderer_.list->CopyResource(shared.textures[i].Get(),image.res);
        renderer_.transition(image.res,image.state,before);
        D3D12_RESOURCE_STATES texture_state=D3D12_RESOURCE_STATE_COPY_DEST;
        renderer_.transition(shared.textures[i].Get(),texture_state,D3D12_RESOURCE_STATE_COMMON);
    }
    memcpy(allocation.cpu, shape.bytes.data(), shape.bytes.size());
    if (cpu_fences) {   // (the last row's rest zeroed: the helper's copy is the whole texture)
        memset(allocation.cpu + shape.bytes.size(), 0, size_t(upload_bytes - shape.bytes.size()));
        mirror::copy(renderer_.list, shared.buffer.Get(), allocation.res, allocation.offset, 0, mirror_height, true);
    } else
        renderer_.list->CopyBufferRegion(shared.buffer.Get(), 0, allocation.res, allocation.offset, shape.bytes.size());
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_DEST;
    renderer_.transition(shared.buffer.Get(), state, D3D12_RESOURCE_STATE_COMMON);
    // Ready with the frame's own submission (the helper builds it once the fence reads 1): a submission of its own made
    // the render thread wait for the graphics card's command allocators.
    if (shared.ready)
        renderer_.signal_after_submit(shared.ready.Get());
    slot.ready_after = cpu_fences ? renderer_.pending_value() : 0;   // (the frame's own submission, as the fence's signal)
    shared.serial = serial;
    slot.serial = serial;
    slot.geometry_count = uint32_t(shape.geometry.size());
    slot.pose = 0;
    slot.pose_count = uint16_t(pose_count);
    slot.texture_count = uint16_t(images.size());
    slot.alpha_test = alpha ? 1u : 0u;
    slot.epoch = epoch;
    slot.source = asset->source;
    slot.revision = asset->revision;
    memcpy(slot.bounds, shape.bounds, sizeof slot.bounds);
    memcpy(slot.geometry, shape.geometry.data(), shape.geometry.size() * sizeof(rt::Geometry));
    assets_.emplace(key, std::move(shared));
    InterlockedExchange(&slot.state, rt::SlotReady);
    return true;
}
RtAssets::Model &RtAssets::model(const std::shared_ptr<SceneryAsset> &asset, bool alpha, SunStats &stats) {
    const auto at = [](const SceneryAsset *a, bool alpha) {
        const uint32_t h = uint32_t(uintptr_t(a) >> 3) * 2654435761u;
        return size_t(h ^ (h >> 15) ^ uint32_t(alpha));
    };
    if (2 * (models_used_ + 1) > models_.size()) {   // at most half full: this frame's entries into a table twice the size
        std::vector<Model> old((std::max)(size_t(1024), 2 * models_.size()));
        old.swap(models_);
        for (const Model &m : old)
            if (m.pass == sun_pass_) {
                size_t i = at(m.asset, m.alpha) & (models_.size() - 1);
                while (models_[i].pass == sun_pass_)
                    i = (i + 1) & (models_.size() - 1);
                models_[i] = m;
            }
    }
    size_t i = at(asset.get(), alpha) & (models_.size() - 1);
    for (; models_[i].pass == sun_pass_; i = (i + 1) & (models_.size() - 1))
        if (models_[i].asset == asset.get() && models_[i].alpha == alpha)
            return models_[i];
    ++models_used_;
    Model &m = models_[i];
    m = {sun_pass_, asset.get(), alpha};
    if (std::none_of(asset->surfaces.begin(), asset->surfaces.end(), [](const auto &surface) {
            return !surface.blend && !surface.water_sheet && !surface.vertices.empty() && !surface.indices.empty();
        }))
        return m;   // nothing it would cast
    if (alpha && !asset->pending_texture_slots.empty()) {   // it waits, rather than cast as solid cards
        ++stats.waiting;
        return m;
    }
    const Key key{asset->source, asset->revision, texture_version(*asset, alpha), kAllPoses, alpha ? 1u : 0u};
    if (const auto found = assets_.find(key); found != assets_.end())
        m.shared = &found->second;
    else if (unsendable_.count(key)) {   // never sent this zone: it casts nothing, so it takes no room under the cap
        ++stats.refused;
        return m;
    } else {
        m.missing = uint32_t(missing_.size());
        missing_.push_back({key, asset, alpha, FLT_MAX, nullptr});
    }
    m.cast = true;
    return m;
}
namespace {
// A solid piece of the camera lists' pool with its bounds known: one the stand-in rule looks at.
bool listed_solid(const SceneObject &o, size_t places) {
    return owned_scenery_geometry(o) && o.alpha_mode != 1 && o.view_pool == 0 && o.view_index < places && o.world_bounds_any;
}
// The share of the smaller box that the two boxes have in common (each padded by 0.025 a side, so a flat piece has a volume).
float shared_share(const CasterBounds &a, const CasterBounds &b) {
    constexpr float pad = 0.025f;
    float common = 1, va = 1, vb = 1;
    const float amin[3] = {a.min.x, a.min.y, a.min.z}, amax[3] = {a.max.x, a.max.y, a.max.z};
    const float bmin[3] = {b.min.x, b.min.y, b.min.z}, bmax[3] = {b.max.x, b.max.y, b.max.z};
    for (int k = 0; k < 3; ++k) {
        const float c = (std::min)(amax[k], bmax[k]) - (std::max)(amin[k], bmin[k]) + 2 * pad;
        if (c <= 0) return 0;
        common *= c, va *= amax[k] - amin[k] + 2 * pad, vb *= bmax[k] - bmin[k] + 2 * pad;
    }
    return common / (std::min)(va, vb);
}
}
// A zone keeps plainer stand-ins of some pieces (Eastern Adoulin's lowhouse03, lowalt01 for its winged statue, lowduct01),
// which the game draws only from far parts of the zone, by its camera lists, and never together with the detailed pieces
// they stand for. The rays met both: the stand-ins lie a hair over the detailed walls and statue, so those took no sun,
// moon or ambient light and contact shading made them black. A piece the camera's list leaves out is a stand-in here when
// it shares half the smaller box with a listed piece and no list holds the two together; it is left out of every ray.
// Every other piece the list leaves out (interiors, the far sides of buildings) still casts: one hidden from here can
// still shade what is seen.
void RtAssets::find_stand_ins(const SceneRegistry &scene, uint32_t list, size_t pieces) {
    LARGE_INTEGER started;
    QueryPerformanceCounter(&started);
    const uint32_t list_before = stand_in_list_;
    const size_t found_before = size_t(std::count(stand_in_.begin(), stand_in_.end(), uint8_t(1)));
    const auto &lists = scene.view_grid.lists;
    const size_t places = lists.empty() ? 0 : lists[0].members.size();
    // Which lists hold each placement: once a zone, and again should the lists be copied anew at another size.
    if (lists_epoch_ != scene.epoch || list_words_ != (lists.size() + 63) / 64 || lists_of_.size() != places * list_words_) {
        lists_epoch_ = scene.epoch;
        list_words_ = (lists.size() + 63) / 64;
        lists_of_.assign(places * list_words_, 0);
        for (size_t k = 0; k < lists.size(); ++k)
            for (size_t p = 0; p < places && p < lists[k].members.size(); ++p)
                if (lists[k].members[p]) lists_of_[p * list_words_ + k / 64] |= 1ull << (k % 64);
    }
    stand_in_epoch_ = scene.epoch, stand_in_list_ = list, stand_in_pieces_ = pieces;
    stand_in_.assign(places, 0);
    if (!list || list > lists.size() || lists[list - 1].members.size() != places) return;
    const auto &here = lists[list - 1].members;
    const auto together = [&](uint32_t a, uint32_t b) {
        for (size_t w = 0; w < list_words_; ++w)
            if (lists_of_[a * list_words_ + w] & lists_of_[b * list_words_ + w]) return true;
        return false;
    };
    // The listed pieces by 16-unit squares across x and z, each in every square its box touches.
    constexpr float cell = 16;
    const auto key = [](int x, int z) { return (int64_t(x) << 32) ^ uint32_t(z); };
    std::unordered_map<int64_t, std::vector<const SceneObject *>> shown;
    std::vector<const SceneObject *> hidden;
    for (const auto &[identity, o] : scene.objects) {
        if (!listed_solid(o, places)) continue;
        if (!here[o.view_index]) { hidden.push_back(&o); continue; }
        const auto &b = o.world_bounds;
        for (int x = int(std::floor(b.min.x / cell)); x <= int(std::floor(b.max.x / cell)); ++x)
            for (int z = int(std::floor(b.min.z / cell)); z <= int(std::floor(b.max.z / cell)); ++z) shown[key(x, z)].push_back(&o);
    }
    size_t found = 0;
    for (const SceneObject *h : hidden) {
        const auto &b = h->world_bounds;
        bool stand_in = false;
        for (int x = int(std::floor(b.min.x / cell)); x <= int(std::floor(b.max.x / cell)) && !stand_in; ++x)
            for (int z = int(std::floor(b.min.z / cell)); z <= int(std::floor(b.max.z / cell)) && !stand_in; ++z) {
                const auto at = shown.find(key(x, z));
                if (at == shown.end()) continue;
                for (const SceneObject *s : at->second)
                    if (shared_share(b, s->world_bounds) >= 0.5f && !together(h->view_index, s->view_index)) { stand_in = true; break; }
            }
        if (stand_in) stand_in_[h->view_index] = 1, ++found;
    }
    if (list != list_before || found != found_before) {   // (not each time more of the zone has loaded with the same answer)
        LARGE_INTEGER now, frequency;
        QueryPerformanceCounter(&now), QueryPerformanceFrequency(&frequency);
        log("native: ray scene: %zu stand-ins left out (of %zu pieces the game does not list here, list %u; %.2f ms)", found,
            hidden.size(), list, 1000.0 * double(now.QuadPart - started.QuadPart) / double(frequency.QuadPart));
    }
}
RtAssets::SunStats RtAssets::publish_sun(const SceneRegistry &scene, RtService &service, const DirectX::XMFLOAT3 &eye,
                                         const D3D12_SAMPLER_DESC &sampler) {
    SunStats stats{};
    auto *control = service.control();
    if (!control)
        return stats;
    // Publish the new epoch before closing old named handles, so the helper can discard stale slots.
    InterlockedExchange64(&control->scene_epoch, static_cast<LONG64>(scene.epoch));
    if (epoch_ != scene.epoch || worker_ != service.pid()) {
        unsendable_.clear();
        send_wait_ = 0;
        clear_assets();
        epoch_ = scene.epoch;
        worker_ = service.pid();
    }
    ++sun_pass_;
    models_used_ = 0;
    casters_.clear();
    missing_.clear();
    // The stand-ins for the camera's list, found again when the list changes or more pieces have their bounds (they load
    // as the zone streams in). Without the game's lists (none copied, or a zone without them) nothing is left out.
    const bool lists = scene.view_requested && scene.view_ready && scene.view_has_lists && !scene.view_grid.lists.empty();
    const uint32_t list = lists ? scene.camera_list(eye) : 0;
    size_t pieces = 0;
    if (lists)
        for (const auto &[identity, o] : scene.objects) pieces += listed_solid(o, scene.view_grid.lists[0].members.size());
    if (!lists) stand_in_.clear(), stand_in_epoch_ = UINT64_MAX;
    else if (stand_in_epoch_ != scene.epoch || stand_in_list_ != list || stand_in_pieces_ != pieces) find_stand_ins(scene, list, pieces);
    for (const auto &[identity, o] : scene.objects) {
        if (!owned_scenery_geometry(o))
            continue;
        if (o.view_pool == 0 && o.view_index < stand_in_.size() && stand_in_[o.view_index])
            continue;
        // A cut-out casts, whole, where the game would draw it from here by its own distance rule (not the camera's list),
        // behind the camera too. (A fade over the last 15 % of that distance, by a pattern that changed every frame in
        // the picture and at half in path tracing, made trees there flicker as the camera moved.)
        const bool cutout = o.alpha_mode == 1;
        float limit = 0;
        if (cutout && !scene.view_admits_distance(o, eye, limit))
            continue;
        const auto lod = scene.lod(o, eye);
        if (lod >= 3)
            continue;
        const auto &asset = o.lods[lod];
        if (!asset || !asset->covered || asset->empty || asset->surfaces.empty())
            continue;
        const auto poses = asset->surfaces.front().poses.size();
        const auto pose = poses ? scenery_pose(unsigned(poses), scene.wind_phase(o)) : 0;
        if (pose == UINT_MAX)
            continue;
        const Model &m = model(asset, cutout, stats);
        if (!m.cast)
            continue;
        const float dx = o.origin.x - eye.x, dy = o.origin.y - eye.y, dz = o.origin.z - eye.z;
        casters_.push_back({dx * dx + dy * dy + dz * dz, cutout, pose, m.shared, m.missing, identity, &o});
        ++(cutout ? stats.cutouts : stats.opaque);
    }
    stats.overflow = unsigned(keep_sun_casters(casters_, rt::max_placements, select_scratch_));
    // The shapes still missing, nearest first and opaque before cut-outs (so L1's fill after zoning is unchanged), one
    // per free slot, for about 2 ms of the render thread a frame (one at least: a shape's shared buffer, handles and
    // copies are made here).
    if (!missing_.empty() && scene.frame >= send_wait_) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
        for (const Caster &c : casters_)
            if (!c.shared)
                missing_[c.missing].distance = (std::min)(missing_[c.missing].distance, c.distance);
        missing_order_.clear();
        for (uint32_t n = 0; n < missing_.size(); ++n)
            if (missing_[n].distance < FLT_MAX)
                missing_order_.push_back(n);
        const auto first = missing_order_.begin() + ptrdiff_t((std::min)(missing_order_.size(), size_t(rt::asset_slots)));
        std::partial_sort(missing_order_.begin(), first, missing_order_.end(), [&](uint32_t a, uint32_t b) {
            const Missing &x = missing_[a], &y = missing_[b];
            return x.alpha != y.alpha ? !x.alpha : x.distance < y.distance;
        });
        for (auto n = missing_order_.begin(); n != first; ++n) {
            Missing &m = missing_[*n];
            if (const auto found = assets_.find(m.key); found != assets_.end()) {   // another copy of the model sent it
                m.shared = &found->second;
                continue;
            }
            if (unsendable_.count(m.key))
                continue;
            rt::AssetSlot *slot = nullptr;
            for (auto &candidate : control->assets)
                if (InterlockedCompareExchange(&candidate.state, rt::SlotWriting, rt::SlotFree) == rt::SlotFree) {
                    slot = &candidate;
                    break;
                }
            if (!slot)
                break;
            if (send(m.asset, model_poses(*m.asset), m.alpha, scene.epoch, m.key, *slot)) {
                m.shared = &assets_.find(m.key)->second;
                m.shared->used = scene.frame;   // kept a while even if no frame names it
            } else {
                InterlockedExchange(&slot->state, rt::SlotFree);
                if (send_refused_)
                    unsendable_.insert(m.key);
                else {   // no room just now (the upload ring full at a zone's start, no memory for its buffer): later, not never
                    send_wait_ = scene.frame + 30;
                    break;
                }
            }
            if (std::chrono::steady_clock::now() > until)
                break;
        }
    }
    rt::FrameSlot *frame = nullptr;
    for (auto &candidate : control->frames)
        if (InterlockedCompareExchange(&candidate.state, rt::SlotWriting, rt::SlotFree) == rt::SlotFree) {
            frame = &candidate;
            break;
        }
    if (!frame)
        return stats;
    frame->count = 0;
    frame->epoch = scene.epoch;
    frame->frame = scene.frame;
    static_assert(sizeof sampler == sizeof frame->sampler);
    memcpy(frame->sampler, &sampler, sizeof sampler);
    // In the walk's order (the registry's, the same every frame while it holds the same pieces), so a camera move alone
    // changes nothing the helper builds from.
    for (const Caster &c : casters_) {
        Shared *const shared = c.shared ? c.shared : missing_[c.missing].shared;
        if (!shared) {
            ++stats.missing;
            continue;
        }
        shared->used = scene.frame;   // the helper stamps its copy when it reads this frame
        const SceneObject &o = *c.object;
        auto &record = frame->placements[frame->count++];
        record = {};
        record.identity = c.identity;
        record.generation = o.generation;
        record.asset_generation = o.asset_generation;
        record.pose_generation = o.pose_version;
        record.material_generation = o.material_version;
        record.flags = o.reverse_cull ? 1u : 0u;
        record.asset_serial = shared->serial;
        record.pose = c.pose;
        record.fade = 255;   // a cut-out's shadow strength: full
        game_fill(o, record.fill, record.fill_light);
        memcpy(record.world, &o.world, sizeof record.world);
        stats.sent_cutouts += c.cutout;
    }
    stats.sent = frame->count;
    InterlockedExchange(&frame->state, rt::SlotReady);
    // What no frame has named for about half a minute goes, on the helper's own rule for its copy (a model left out over
    // the cap that long is sent again when it comes back): a town's parts swap in and out within one zone, each time
    // with new copies of their pieces. After the frame, so nothing it names goes; the casters' pointers are not read
    // again.
    constexpr uint64_t kUnused = 1800;
    for (auto it = assets_.begin(); it != assets_.end();) {
        Shared &s = it->second;
        if (s.used + kUnused >= scene.frame) {
            ++it;
            continue;
        }
        release(s);
        it = assets_.erase(it);
    }
    return stats;
}
} // namespace xi12::native
