#pragma once
#include "native.hpp"
#include "rt_service.hpp"
#include "scene_registry.hpp"
#include <map>
#include <set>
#include <tuple>
#include <utility>
#include <wrl/client.h>

namespace xi12::native {
// the sun: our scenery's shapes and this frame's casters for the look helper, over the look link's scene ring.
class RtAssets {
  public:
    RtAssets(Device &device, Renderer &renderer) : device_(&device),renderer_(renderer) {}
    ~RtAssets() { clear_assets(); }
    // Bounce light's surface colours in this zone so far: the textures averaged, those that came out black, and those mid
    // grey (a format not read, no pixels kept, or really grey).
    const unsigned *colour_stats() const { return colour_stats_; }
    // What publish_sun chose (the sun's log line and the options window): opaque casters and admitted cut-outs, the
    // cut-outs left out over the limit, the placements sent (of them cut-outs) and those still without their shape,
    // the cut-out models waiting for their textures, and the models whose shape could not be sent this zone (they cast
    // nothing, so take no room).
    struct SunStats { unsigned opaque, cutouts, overflow, sent, sent_cutouts, missing, waiting, refused; };
    // Path tracing's mirror ray reads a surface's own texture: every shape then sends its textures, not cut-outs alone
    // (set before publish_sun; a change sends each shape anew, since its key carries its textures).
    void ray_textures(bool on) { ray_textures_ = on; }
    // the ray-traced sun: this frame's casters for the
    // look helper at the LOD the camera at `eye` draws: our opaque scenery, and with `cutouts` the cut-outs the game
    // would draw from `eye` by its own distance rule (fading out toward it), nearest first in what the opaque ones leave
    // of rt::max_placements; the shapes they still lack, nearest first, opaque before cut-outs, as many as the ring has
    // free slots; and `sampler` (the main view's, for the texture level's bias).
    SunStats publish_sun(const SceneRegistry &scene, RtService &service, const DirectX::XMFLOAT3 &eye, bool cutouts,
                         const D3D12_SAMPLER_DESC &sampler);

  private:
    // source, revision, textures (texture_version), pose (the sun's: every pose in one shape), alpha
    using Key = std::tuple<uint64_t, uint64_t, uint64_t, uint32_t, uint32_t>;
    struct Shared {
        Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
        Microsoft::WRL::ComPtr<ID3D12Fence> ready;
        HANDLE buffer_handle = nullptr, ready_handle = nullptr;
        uint32_t serial = 0;
        uint64_t used = 0;   // the sun: the scene frame it was sent or last named in a frame of placements (as the helper
                             // stamps its copy; unused for a while: released)
        std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> textures;
        std::vector<HANDLE> texture_handles;
    };
    // The model as one shape (pack_rt_shape) with its first pose_count poses, uploaded and handed to
    // `slot`. False: not sent (the slot is the caller's to free).
    bool send(const std::shared_ptr<SceneryAsset> &asset, uint32_t pose_count, bool alpha,
              uint64_t epoch, const Key &key, rt::AssetSlot &slot);
    void release(Shared &shared);
    void clear_assets();
    uint64_t texture_version(const SceneryAsset &asset,bool alpha);
    // The sun's: a model at one alpha mode as this frame's casters use it, resolved once however many placements share
    // it. cast: it has something to cast, its textures (a cut-out's) are bound and its shape was not refused; then its
    // shape (in assets_, which keeps its entries in place until publish_sun prunes), or its entry in missing_.
    struct Model {
        uint64_t pass = 0;   // the publish_sun call it was resolved in (an older one: a free entry)
        const SceneryAsset *asset = nullptr;
        bool alpha = false, cast = false;
        Shared *shared = nullptr;
        uint32_t missing = 0;
    };
    struct Missing {
        Key key;
        std::shared_ptr<SceneryAsset> asset;
        bool alpha;
        float distance;    // squared, its nearest kept caster's (FLT_MAX: none kept)
        Shared *shared;    // sent this frame
    };
    struct Caster {
        float distance;    // squared, from the eye to its origin
        bool cutout;
        uint32_t pose;
        Shared *shared;            // its model's, as Model has them
        uint32_t missing;
        uint64_t identity;
        const SceneObject *object;
    };
    Model &model(const std::shared_ptr<SceneryAsset> &asset, bool alpha, SunStats &stats);
    Device *device_;
    Renderer &renderer_;
    bool ray_textures_=false;   // ... an opaque shape's go too (ray_textures)
    std::map<Key, Shared> assets_;
    std::set<Key> unsendable_;   // the sun's: assets send() refused this epoch (not tried every frame)
    bool send_refused_ = false;  // the last failed send(): the model itself cannot go (true), or there was no room for it
    uint64_t send_wait_ = 0;     // the scene frame sending starts again at, after a send that found no room
    // Each texture's average colour for bounce light (rt_texture_colour; by its alpha for a cut-out's shape), found once
    // per zone (cleared with the assets).
    std::map<std::pair<const Image *, bool>, uint32_t> colours_;
    unsigned colour_stats_[3]{};   // this zone's: textures averaged, of them black, of them mid grey (unknown, or really so)
    // The sun's, kept between frames for their memory: the models (open addressing on the model's address, a power of
    // two), the casters, the shapes missing and their order, the selection's distances.
    std::vector<Model> models_;
    size_t models_used_ = 0;
    uint64_t sun_pass_ = 0;
    std::vector<Caster> casters_;
    std::vector<Missing> missing_;
    std::vector<uint32_t> missing_order_;
    std::vector<float> select_scratch_;
    // The zone's stand-ins (find_stand_ins): by placement, the pieces left out of the rays for the camera's list; which
    // lists hold each placement (list_words_ words a placement, once a zone); what they were found for.
    void find_stand_ins(const SceneRegistry &scene, uint32_t list, size_t pieces);
    std::vector<uint8_t> stand_in_;
    std::vector<uint64_t> lists_of_;
    size_t list_words_ = 0, stand_in_pieces_ = 0;
    uint64_t lists_epoch_ = UINT64_MAX, stand_in_epoch_ = UINT64_MAX;
    uint32_t stand_in_list_ = 0;
    uint64_t epoch_ = UINT64_MAX;
    DWORD worker_ = 0;
};
} // namespace xi12::native
