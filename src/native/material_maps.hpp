#pragma once
// Material maps (the path tracing tab's "Material maps"): a normal map and a roughness / metal map for the game's own world
// and gear textures, from a material pack the player provides (none ships with XIris). The reader is adapted from
// Vana Client (https://github.com/lenonk/vana-client, MIT; see THIRD_PARTY_NOTICES.md for source references).
// The game has none. The pack finds a texture by its content (a key over its top level as the
// game's files store it), so every copy of a texture, in whatever DAT, draws with the maps made for it. It is read from
// `native.material_pack` (default: a `materials` folder beside the renderer).
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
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
// pack.ini beside index.bin (optional): `key = value` lines; lines starting with `;` or `#`, and unknown keys, ignored.
// `roughness = none`: the pack's roughness channel is only filler (Texture Foundry writes a flat 0.42 there for XIris
// 1.0.14 and older), so its textures keep our own finish, as at Material Maps 0 % (the finish grid, the label, the
// Surface Roughness dial), and take the pack's normals alone. False for that line; true without one, or with any other
// value: the pack's roughness wins, as before.
bool material_pack_roughness(const std::vector<uint8_t> &ini);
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
// A whole file (64 MB at most); false if it is missing or the 32-bit game has no room for it.
bool material_read_file(const std::wstring &path, std::vector<uint8_t> &out);
// Map files read and checked on a thread of their own, so no frame waits on them: a file's first open costs 5 to 10 ms
// (the drive, and Windows Defender's scan of each file), and a zone entry needs up to 30.
class MaterialReader {
  public:
    struct Read {
        uint64_t key = 0;
        std::vector<uint8_t> file;
        bool ok = false;   // read, and a map file by its header (MaterialFile::read)
    };
    ~MaterialReader() { stop(); }
    void ask(uint64_t key, std::wstring path);   // (the thread starts at the first ask)
    bool take(Read &out);                        // a read file, oldest first; false: none yet
    void stop();                                 // ends the thread; files asked and read are dropped

  private:
    struct Ask {
        uint64_t key;
        std::wstring path;
    };
    void run();
    static Read read(const Ask &a);
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Ask> asked_;
    std::deque<Read> read_;
    bool stop_ = false;
};
// The pack's folder: `native.material_pack` in xiris.ini, or `materials` beside the renderer (resolved once).
const std::wstring &material_pack_dir();

struct Image;
class Device;
int material_grid_tile(Image &image);
// Whether finish grid `tile` (one-based, as material_grid_tile gives it) has a metal cell: a cut-out reads its grid only
// then (scenery_renderer.cpp's ps_sun_cut marks its metal alone).
bool material_grid_has_metal(int tile);
// A character's picture (gear, a face, an NPC, a monster: a body draw's texture): its material by its content, from
// the same label tables (their entries keyed by a picture's content key, besides scenery's by model and identity) and
// the finish grids, once per picture. 0: none known; else the grid's one-based tile (0: none) times 16, plus the kind.
uint32_t material_character(Image &image);
void prepare_material_grids(Image &atlas, Device *device);
class Renderer;
// The open pack and the maps on the GPU (each once, however many textures share it), for our scenery's colour pass.
class MaterialMaps {
  public:
    // Opens the pack in `dir` (its index read now; each map when a texture first needs it). Once per folder: a folder
    // without a pack is not looked at again.
    void open(Renderer &r, const std::wstring &dir);
    bool ready() const { return !index_.content.empty(); }
    bool roughness() const { return roughness_; }   // false: its pack.ini says it has none (material_pack_roughness)
    // What the panel shows: the pack's state, and the textures drawn with maps so far.
    std::string state() const;
    // At the start of a colour pass, where a submission is safe: the maps the reader has read are put on the GPU, as far
    // as the frame's budget goes; maps no frame has needed for about a minute are let go.
    void begin(Renderer &r);
    // `image`'s maps: its two views (normal, roughness / metal). Found by the picture's bytes, else by `identity` (the
    // texture's name as the game holds it; 0: unknown) in the names file. With `may_read` (before the pass's draws), a map
    // not on the GPU yet is asked of the reader at its first use, and is there a frame or two later. False: none (no pack,
    // a texture the pack does not know, its picture still being written, or not read yet).
    bool prepare(Renderer &r, Image &image, D3D12_CPU_DESCRIPTOR_HANDLE (&views)[2], bool may_read, uint64_t identity);
    uint64_t spent() const { return spent_; }   // the bytes put on the GPU this frame
    // The frame's draws of our own light (for the log): all, the game's bump pieces, cut-outs, those without a texture.
    void census(unsigned draws, unsigned bump, unsigned cut, unsigned plain) { census_[0] = draws, census_[1] = bump, census_[2] = cut, census_[3] = plain; }
    void close(Renderer &r);

  private:
    struct Map {
        ID3D12Resource *res[2]{};
        unsigned srv[2]{~0u, ~0u};
        uint64_t used = 0;
    };
    bool upload(Renderer &r, const MaterialFile &mat, Map &out);
    void drop(Renderer &r, Map &m);
    MaterialIndex index_, names_;
    std::wstring dir_;
    bool tried_ = false, roughness_ = true;
    std::unordered_map<uint64_t, Map> maps_;
    MaterialReader reader_;
    std::unordered_set<uint64_t> asked_, bad_;   // maps asked of the reader and not back yet; maps that could not be had
    uint64_t spent_ = 0, frame_ = 0, swept_ = 0;
    unsigned known_ = 0, by_name_ = 0, unknown_ = 0, failed_ = 0, logged_ = 0, census_[4]{}, waiting_ = 0;
};
} // namespace xi12::native
