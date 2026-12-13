// The material pack on the GPU (material_maps.hpp).
#include "material_maps.hpp"
#include "native.hpp"
#include "xi.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace xi12::native {
namespace {
struct Grid {
    uint64_t content_key;
    char cells[1025];   // rows of material IDs, in native texture order
};
constexpr Grid grids[] = {
#include "material_grids.inc"
};
// Each kind's roughness on the pack's scale, which path tracing's shine reads for how sharp and how strong it is
// (look_bounce.hlsl: 0.42, the pack's typical texel, takes the dial whole): stone, the commonest kind, at 0.42; metal,
// ice and ceramic sharper; wood (bare planks) about a quarter of the dial, near what real wood mirrors (at three fifths
// the sky it showed outshone a dark deck's own colour in shade: lavender decks, Windurst Waters); snow about half;
// leaves and grass a waxy third; sand and soil, dry and crumbly, a fifth; fabric and paper a faint sheen. Scenery with
// no kind is matte (the shine's rule by surface). (look_bounce.hlsl's kCharacterRough is the same table.)
static constexpr uint8_t roughness[] = {0, 107, 215, 34, 224, 230, 179, 235, 235, 204, 48, 82, 18};
// The grids lie in columns of 512 (32 cells a side each; scenery_renderer.cpp's ps_sun_own finds grid t at column
// t / 512, row t % 512): Direct3D 12's 16384 a side holds 512 columns of them.
constexpr UINT kGridColumn = 512;
constexpr UINT kGridColumns = UINT((std::size(grids) + kGridColumn - 1) / kGridColumn);
static_assert(kGridColumns * 32 <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION);
constexpr uint64_t kBudget = 24ull << 20;   // map bytes sent to the GPU in one frame (a zone's first frames spread over a few)
constexpr uint64_t kUnused = 3600;          // frames: a map no draw needed for that long is let go
std::string narrow(const std::wstring &w) {
    std::string s;
    for (wchar_t c : w)
        s += c < 128 ? char(c) : '?';
    return s;
}
} // namespace

const std::wstring &material_pack_dir() {
    static const std::wstring dir = [] {
        const std::string set = cfg("native.material_pack");
        if (set.empty())
            return dll_dir() + L"\\materials";
        std::wstring w(size_t(MultiByteToWideChar(CP_ACP, 0, set.c_str(), -1, nullptr, 0)), L'\0');
        MultiByteToWideChar(CP_ACP, 0, set.c_str(), -1, w.data(), int(w.size()));
        w.resize(wcslen(w.c_str()));
        while (!w.empty() && (w.back() == L'\\' || w.back() == L'/'))
            w.pop_back();
        return w;
    }();
    return dir;
}

static const MaterialIndex &material_labels() {
    static const MaterialIndex labels = [] {
        MaterialIndex index;
        std::vector<uint8_t> bytes;
        // (the download's xiris folder; in a build, and an install whose xiris folder is from 1.0.14 or before: beside d3d8.dll)
        if (material_read_file(dll_dir() + L"\\xiris\\material-labels.bin", bytes) || material_read_file(dll_dir() + L"\\material-labels.bin", bytes))
            index.read(bytes, "XMLB");
        log("native: %zu surface material labels", index.content.size());
        return index;
    }();
    return labels;
}

MaterialLabel material_label(uint64_t identity, const char (&model)[17]) {
    if (!identity) return {};
    // Unknown, stone, wood, metal, sand, soil, snow, fabric, paper, vegetation.
    // Ice, ceramic and water imagery follow vegetation.
    uint64_t kind;
    if (!material_labels().find_surface(identity, model, kind) || kind >= sizeof roughness) return {};
    return {uint8_t(kind), roughness[kind]};
}

uint32_t material_character(Image &image) {
    if (image.material_picture >= 0) return uint32_t(image.material_picture);
    if (image.any_dirty || image.shadow.empty() || image.faces != 1) return 0;
    const auto &top = image.shadow.front();
    uint64_t key, kind = 0;
    image.material_picture = 0;
    if (material_key(uint32_t(image.format), top.data(), top.size(), image.width, image.height, key)) {
        if (!material_labels().find(key, kind) || kind >= sizeof roughness) kind = 0;
        image.material_picture = material_grid_tile(image) * 16 + int(kind);
    }
    return uint32_t(image.material_picture);
}

int material_grid_tile(Image &image) {
    if (image.material_grid >= 0) return image.material_grid;
    if (image.any_dirty || image.shadow.empty() || image.faces != 1) return 0;
    const auto &top = image.shadow.front();
    uint64_t key;
    image.material_grid = 0;
    if (material_key(uint32_t(image.format), top.data(), top.size(), image.width, image.height, key)) {
        const auto found = std::lower_bound(std::begin(grids), std::end(grids), key,
            [](const Grid &grid, uint64_t k) { return grid.content_key < k; });
        if (found != std::end(grids) && found->content_key == key)
            image.material_grid = int(found - std::begin(grids)) + 1;
    }
    return image.material_grid;
}

bool material_grid_has_metal(int tile) {
    static const auto metal = [] {   // (once for all grids)
        std::vector<bool> v;
        for (const Grid &grid : grids) v.push_back(std::memchr(grid.cells, '0' + 3, 1024) != nullptr);
        return v;
    }();
    return tile > 0 && size_t(tile) <= metal.size() && metal[size_t(tile) - 1];
}

void prepare_material_grids(Image &atlas, Device *device) {
    if (!atlas.res) {
        const UINT rows = UINT(std::min<size_t>(std::size(grids), kGridColumn));
        if (!atlas.create(device, kGridColumns * 32, rows * 32, 1, 1, 0, D3DFMT_A8L8, D3DPOOL_MANAGED, false))
            return;
        auto *pixels = atlas.shadow.front().data();
        for (size_t t = 0; t < std::size(grids); ++t)
            for (size_t i = 0; i < 1024; ++i) {
                const unsigned kind = grids[t].cells[i] - '0';
                const size_t x = t / kGridColumn * 32 + i % 32, y = t % kGridColumn * 32 + i / 32;
                uint8_t *pixel = pixels + (y * kGridColumns * 32 + x) * 2;
                pixel[0] = roughness[kind];
                pixel[1] = uint8_t(kind);
            }
    }
    atlas.upload_dirty(device);
    renderer_of(device).transition(atlas.res, atlas.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void MaterialMaps::open(Renderer &r, const std::wstring &dir) {
    if (dir == dir_ && tried_)
        return;
    close(r);
    dir_ = dir;
    tried_ = true;
    std::vector<uint8_t> file;
    if (!material_read_file(dir + L"\\index.bin", file) || !index_.read(file)) {
        log("native: material maps: no pack in %s (index.bin missing or unreadable)", narrow(dir.substr(dir.find_last_of(L"\\/") + 1)).c_str());
        return;
    }
    log("native: material maps: %zu textures indexed in %s", index_.content.size(), narrow(dir.substr(dir.find_last_of(L"\\/") + 1)).c_str());
    roughness_ = !material_read_file(dir + L"\\pack.ini", file) || material_pack_roughness(file);
    if (!roughness_)
        log("native: material maps: pack.ini says roughness = none: the pack's normals alone, our own roughness kept");
    if (material_read_file(dir + L"\\xiris-names.bin", file) && names_.read(file, "XMNM"))
        log("native: material maps: %zu texture names (for HD packs' textures)", names_.content.size());
    else
        log("native: material maps: no names file (xiris-names.bin): textures an HD pack replaced find no maps");
}

std::string MaterialMaps::state() const {
    if (!tried_)
        return "off";
    if (!ready())
        return "no pack found in " + narrow(dir_);
    char s[256];
    snprintf(s, sizeof s, "on, %u of our textures with maps (%u by their names), %u without%s%s%s", known_, by_name_, unknown_,
             names_.content.empty() ? " (no names file for HD packs)" : "", failed_ ? " (some maps could not be read)" : "",
             roughness_ ? "" : "; roughness from XIris (the pack has none)");
    return s;
}

void MaterialMaps::begin(Renderer &r) {
    spent_ = 0;
    frame_ = r.frame;
    MaterialReader::Read got;
    while (spent_ < kBudget && reader_.take(got)) {
        asked_.erase(got.key);
        MaterialFile mat;
        Map m;
        if (!got.ok || !mat.read(got.file)) {
            bad_.insert(got.key);   // (the pack's file is missing or broken: textures that need it draw without)
            if (!failed_++)
                log("native: material maps: %s missing or unreadable (textures that need it draw without)", narrow(material_path(dir_, got.key)).c_str());
        } else if (!maps_.count(got.key)) {
            if (!upload(r, mat, m)) {
                bad_.insert(got.key);
                continue;
            }
            m.used = frame_;
            maps_.emplace(got.key, m);
            spent_ += got.file.size();
        }
    }
    if (frame_ < swept_ + 600)
        return;
    swept_ = frame_;
    if (known_ + unknown_ != logged_) {   // (a few times a minute at most, when something changed)
        logged_ = known_ + unknown_;
        log("native: material maps: %u of our textures with maps (%u by their names), %u without, %zu maps on the GPU, %u unreadable; "
            "the last frame's %u draws: %u the game's bump pieces, %u cut-outs, %u without a texture; %u looks waited on a picture being written",
            known_, by_name_, unknown_, maps_.size(), failed_, census_[0], census_[1], census_[2], census_[3], waiting_);
    }
    waiting_ = 0;
    for (auto it = maps_.begin(); it != maps_.end();)
        if (it->second.used + kUnused < frame_) {
            drop(r, it->second);
            it = maps_.erase(it);
        } else
            ++it;
}

bool MaterialMaps::prepare(Renderer &r, Image &image, D3D12_CPU_DESCRIPTOR_HANDLE (&views)[2], bool may_read, uint64_t identity) {
    if (!ready() || image.material_state == 1)
        return false;
    if (image.material_state == 0) {
        // Keyed once its top level is on the GPU as written (a new texture's first frame goes without; Image::upload_dirty
        // asks again when the game writes that level anew).
        if (image.any_dirty || image.faces != 1 || image.shadow.empty()) {
            ++waiting_;
            return false;
        }
        uint64_t key = 0, map = 0;
        const auto &top = image.shadow[0];
        const bool by_picture = material_key(uint32_t(image.format), top.data(), top.size(), image.width, image.height, key) &&
                                index_.find(key, map);
        // (an HD pack's picture: the map of the game's own texture of that name)
        const bool by_name = !by_picture && identity && names_.find(identity, map);
        if (!by_picture && !by_name) {
            image.material_state = 1;
            ++unknown_;
            return false;
        }
        image.material_map = map;
        image.material_state = 2;
        ++known_;
        by_name_ += by_name;
    }
    auto found = maps_.find(image.material_map);
    if (found == maps_.end()) {
        if (bad_.count(image.material_map))
            image.material_state = 1;   // (the pack's file is broken, or the GPU had no room: drawn without)
        else if (may_read && asked_.insert(image.material_map).second)
            reader_.ask(image.material_map, material_path(dir_, image.material_map));
        return false;
    }
    found->second.used = frame_;
    views[0] = r.srv_cpu.at(found->second.srv[0]);
    views[1] = r.srv_cpu.at(found->second.srv[1]);
    return true;
}

bool MaterialMaps::upload(Renderer &r, const MaterialFile &mat, Map &out) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = mat.width;
    desc.Height = mat.height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = UINT16(mat.levels);
    desc.Format = DXGI_FORMAT_BC5_UNORM;
    desc.SampleDesc.Count = 1;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT foot[16];
    UINT rows[16];
    UINT64 row_bytes[16], total = 0;
    r.dev->GetCopyableFootprints(&desc, 0, mat.levels, 0, foot, rows, row_bytes, &total);
    for (unsigned i = 0; i < 2; ++i) {
        if (FAILED(r.dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                  IID_PPV_ARGS(&out.res[i])))) {
            drop(r, out);
            return false;
        }
        const UploadAlloc up = r.upload(total, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
        if (!up.cpu) {
            drop(r, out);
            return false;
        }
        r.ensure_open();   // (a large piece from a full ring ended the list: the copies go in a new one)
        const uint8_t *src = i ? mat.rough_metal : mat.normal;
        for (uint32_t l = 0; l < mat.levels; ++l) {
            const size_t line = size_t(((mat.width >> l) + 3) / 4) * 16;
            for (UINT y = 0; y < rows[l]; ++y)
                memcpy(up.cpu + foot[l].Offset + UINT64(foot[l].Footprint.RowPitch) * y, src + line * y, line);
            src += MaterialFile::level_bytes(mat.width >> l, mat.height >> l);
            D3D12_TEXTURE_COPY_LOCATION to{}, from{};
            to.pResource = out.res[i];
            to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            to.SubresourceIndex = l;
            from.pResource = up.res;
            from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            from.PlacedFootprint = foot[l];
            from.PlacedFootprint.Offset += up.offset;
            r.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        }
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_DEST;
        r.transition(out.res[i], state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        out.srv[i] = r.srv_cpu.alloc();
        if (out.srv[i] == ~0u) {
            drop(r, out);
            return false;
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_BC5_UNORM;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MipLevels = mat.levels;
        r.dev->CreateShaderResourceView(out.res[i], &view, r.srv_cpu.at(out.srv[i]));
    }
    return true;
}

void MaterialMaps::drop(Renderer &r, Map &m) {
    for (unsigned i = 0; i < 2; ++i) {
        if (m.srv[i] != ~0u)
            r.srv_cpu.release(m.srv[i]);
        r.release_later(m.res[i]);
        m.res[i] = nullptr;
        m.srv[i] = ~0u;
    }
}

void MaterialMaps::close(Renderer &r) {
    reader_.stop();
    asked_.clear();
    bad_.clear();
    for (auto &[key, m] : maps_)
        drop(r, m);
    maps_.clear();
    index_ = {};
    names_ = {};
    tried_ = false, roughness_ = true;
    known_ = by_name_ = unknown_ = failed_ = logged_ = 0;
}
} // namespace xi12::native
