#pragma once
// Material maps (the path tracing tab's "Material maps"): a normal map and a roughness / metal map for the game's own world
// and gear textures, from a material pack the player provides (none ships with XIris). The reader is adapted from
// Vana Client (https://github.com/lenonk/vana-client, MIT; see THIRD_PARTY_NOTICES.md for source references).
// The game has none. The pack finds a texture by its content (a key over its top level as the
// game's files store it), so every copy of a texture, in whatever DAT, draws with the maps made for it. It is read from
// `native.material_pack` (default: a `materials` folder beside the renderer).
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>
#include <d3d12.h>

namespace xi12::native {
// The pack's key of a texture's top level follows Vana Client's Texture::content_key (dat/zone.rs): FNV-1a over the size (width << 32 | height), then the kind (DXT1 1, DXT3 2),
// then the blocks as little-endian 64-bit words, and splitmix64's finish; DXT3's alpha with each 4-bit value doubled first
// (the game's PS2 alpha, whose whole is 8). `fourcc`: the D3D format. False: a texture the pack cannot know (another
// format, or fewer bytes than its blocks).
// shortcut: the game's 32-bit textures are left out (a pack keys them by their decoded colours: a few dozen of about 17 000
// retail textures); upgrade if those ever matter.
bool material_key(uint32_t fourcc, const uint8_t *blocks, size_t bytes, uint32_t width, uint32_t height, uint64_t &key);
// index.bin: "VMIX", a count, then that many (content key, map key) pairs, sorted by content key. Our names file,
// xiris-names.bin (scripts/material-names.py): "XMNM" and the same pairs by a texture's identity as the game names it
// (scenery_texture_identity), for textures an HD pack replaced.
struct MaterialIndex {
    std::vector<uint64_t> content, map;
    bool read(const std::vector<uint8_t> &file, const char *magic = "VMIX");
    bool find(uint64_t content_key, uint64_t &map_key) const;
    bool find_surface(uint64_t identity, const char (&model)[17], uint64_t &kind) const;
};
// Built-in scenery finish, resolved once when the texture is identified. Zero uses the renderer's surface guess.
struct MaterialLabel { uint8_t kind = 0, roughness = 0; };
MaterialLabel material_label(uint64_t identity, const char (&model)[17]);

// maps/<first two hex digits>/<16 hex digits>.vmat: "VMAT", version 1, width, height, levels, then the normal map's BC5
// levels (x, y; DirectX: green toward +v), then the roughness / metal map's. Both sides a multiple of 4, the last level
// at least 4 texels a side.
struct MaterialFile {
    uint32_t width = 0, height = 0, levels = 0;
    const uint8_t *normal = nullptr, *rough_metal = nullptr;   // into the file's bytes
    size_t chain = 0;                                          // the bytes of each map's levels
    bool read(const std::vector<uint8_t> &file);
    static size_t level_bytes(uint32_t w, uint32_t h) { return size_t((w + 3) / 4) * ((h + 3) / 4) * 16; }
};
std::wstring material_path(const std::wstring &dir, uint64_t map_key);
// The pack's folder: `native.material_pack` in xiris.ini, or `materials` beside the renderer (resolved once).
const std::wstring &material_pack_dir();

struct Image;
class Device;
int material_grid_tile(Image &image);
void prepare_material_grids(Image &atlas, Device *device);
class Renderer;
// The open pack and the maps on the GPU (each once, however many textures share it), for our scenery's colour pass.
class MaterialMaps {
  public:
    // Opens the pack in `dir` (its index read now; each map when a texture first needs it). Once per folder: a folder
    // without a pack is not looked at again.
    void open(Renderer &r, const std::wstring &dir);
    bool ready() const { return !index_.content.empty(); }
    // What the panel shows: the pack's state, and the textures drawn with maps so far.
    std::string state() const;
    // At the start of a colour pass, where a submission is safe: a new frame's reading budget; maps no frame has
    // needed for about a minute are let go.
    void begin(Renderer &r);
    // `image`'s maps: its two views (normal, roughness / metal). Found by the picture's bytes, else by `identity` (the
    // texture's name as the game holds it; 0: unknown) in the names file. With `may_read` (before the pass's draws, where a
    // submission is safe), read and put on the GPU at its first use while the frame's budget lasts. False: none (no pack,
    // a texture the pack does not know, its picture still being written, or not read yet).
    bool prepare(Renderer &r, Image &image, D3D12_CPU_DESCRIPTOR_HANDLE (&views)[2], bool may_read, uint64_t identity);
    uint64_t spent() const { return spent_; }   // the bytes read this frame
    // The frame's draws of our own light (for the log): all, the game's bump pieces, cut-outs, those without a texture.
    void census(unsigned draws, unsigned bump, unsigned cut, unsigned plain) { census_[0] = draws, census_[1] = bump, census_[2] = cut, census_[3] = plain; }
    void close(Renderer &r);

  private:
    struct Map {
        ID3D12Resource *res[2]{};
        unsigned srv[2]{~0u, ~0u};
        uint64_t used = 0;
    };
    bool load(Renderer &r, uint64_t key, Map &out);
    void drop(Renderer &r, Map &m);
    MaterialIndex index_, names_;
    std::wstring dir_;
    bool tried_ = false;
    std::unordered_map<uint64_t, Map> maps_;
    uint64_t spent_ = 0, frame_ = 0, swept_ = 0;
    unsigned known_ = 0, by_name_ = 0, unknown_ = 0, failed_ = 0, logged_ = 0, census_[4]{}, waiting_ = 0;
};
} // namespace xi12::native
