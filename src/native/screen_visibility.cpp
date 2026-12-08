#include "screen_visibility.hpp"
#include "client_discovery.hpp"
#ifdef XI12_SCENE_DEBUG
#include "character_eye_visibility.hpp"
#endif
#include "native.hpp"
#include "game.hpp"
#include "xi.hpp"
#include <intrin.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace xi12::native {
const D3DMATRIX &view_of(Device *device);

namespace {
using Query = uint32_t(__thiscall *)(void *, const float *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
    uint32_t, uint32_t);

enum Kind : uint8_t { Character, Door, Glow, Other, Kinds };
constexpr const char *kind_names[Kinds] = {"character", "door", "glow", "other"};
constexpr unsigned slot_count = 8;          // frames whose copies may be in flight
constexpr unsigned slot_capacity = 512;     // tests per frame copied for later; beyond it the game's own waited test answers
constexpr unsigned texel_bytes = 16 * 16 * 4;   // the game's 16 x 16 result picture (four bytes a pixel)
constexpr UINT64 copy_stride = 4096;        // one test's copy: 16 rows at the 256-byte row pitch of buffer copies
constexpr uint64_t max_age = 3;             // frames; an older result is not used
// A jump: the camera turned or moved more than this between two consecutive tested frames. Set from the audit's joint
// table (step2-v5): the slowest change at which a door went missing for a frame was 5-10 degrees with 1-3 units, so by
// the design's rule each limit is half that bin's lower edge.
constexpr float jump_cos = 0.9990482f;      // 2.5 degrees
constexpr float jump_move_sq = 0.25f;       // 0.5 units

using Texels = std::array<uint8_t, texel_bytes>;
struct Pending {
    uint64_t key;
    uint32_t waited;    // audit: the game's waited answer in the same test, to check the copy against
    bool has_waited;
};
struct Slot {
    uint64_t frame = UINT64_MAX, fence = 0;
    std::vector<Pending> tests;
    bool resolved = false, consumed = true;
};
struct Copy {
    uint64_t frame = UINT64_MAX;
    bool usable = false;   // an empty test (no readback) is usable only when the game answered hidden
    // Audit: the test this copy came from: 0 empty (nothing left after the game's clamp), 1 drawn, 2 drawn thin glow.
    uint8_t made = 1;
    Texels texels{};
};
struct Entry {
    uint64_t asked = UINT64_MAX;
    // The frame from which this asker has been answered without a result of its own (native.visibility_waits = 0),
    // and with what (0 its last known result, 1 visible, 2 hidden): that answer stands, frame after frame, until a
    // result made since arrives.
    uint64_t given = UINT64_MAX;
    uint8_t gave = 0;
    bool gave_visible = false;   // (whether that answer said visible, to set against the asker's own result when it comes)
    // Characters: the latest frame in which the unchanged game tests this one (its frame of four, or every frame while
    // forced, flagged by its entity or in the global mode), and the frame whose start found its forced byte set.
    uint64_t original = UINT64_MAX, forced = UINT64_MAX;
    std::array<Copy, 4> copies;   // the results of the last four frames, index frame % 4
    // Audit: the game's waited count of the last four frames (index frame % 4), to compare answers 1, 2 and 3 frames
    // old with this frame's: the unchanged game tests a character every 4th frame and uses that answer in between.
    std::array<uint64_t, 4> past_frame{UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX};
    std::array<uint32_t, 4> past{};
    // Audit: consecutive frames in which the one-frame-old answer is wrong (hidden against visible either way).
    uint64_t late_last = UINT64_MAX;
    uint32_t late_run = 0;
    // The same for thin glow tests, counted apart: rule 3's exception.
    uint64_t thin_last = UINT64_MAX;
    uint32_t thin_run = 0;
    int8_t watched = -1;   // audit watch: unknown, no, yes (the name is read once)
    // Audit window (audit-window.txt): how often each answer changed from one frame to the next in this window: the
    // game's own waited answer of every frame, the unchanged game's (its own cadence) and ours.
    uint32_t window = 0, window_frames = 0, changes[3]{};
    int8_t last[3]{-1, -1, -1};
};
struct KindStats {
    uint64_t tests, visible, served, waited, empty, copies, late, late_reveal, late_hide, late_value;
    // phase: answered from the original's own test frame (characters); latest: from the latest result (the others,
    // and characters whose phase result was missing); against this frame: ours against this frame's waited answer,
    // for information (the rule compares with the original's answer); no_reference: the original's answer unknown.
    uint64_t phase, latest, fresh_reveal, fresh_hide, no_reference;
    // ahead: ours differs from the original's answer because the original still keeps a result from before the last
    // camera jump while ours is from after it (the original catches up at its next test frame, within 3 frames).
    uint64_t ahead;
    // thin: a test whose guard rectangle is one pixel wide or tall. The game's shrink then samples column gx1 (or row
    // gy1), a scratch texel this test did not paint, so its answer is whatever an earlier draw left there (seen
    // with far lamp glows). thin_late: late answers (reveal or hide) among them.
    uint64_t thin, thin_late;
    // thin_steady: thin tests answered from a copy made with the camera exactly where it is now (still since then);
    // thin_steady_late: late answers among them (the exception's condition 1: none).
    uint64_t thin_steady, thin_steady_late;
    uint64_t age[4];   // served tests by the age of the result used: 1, 2, 3 frames (index 0 unused)
    // Why a test waited for the game's own readback: 0 its asker was never asked before, 1 asked 2 to 4 frames ago,
    // 2 asked 5 to 64 frames ago, 3 the camera jumped this frame, 4 asked last frame but no result of it is back or
    // recent, 5 a glow that waits by rule (native.visibility_glow_waits). And tests with no earlier result the rule
    // allows that were answered without a wait (native.visibility_waits = 0), by the same reasons 0, 1, 2 and 4, and
    // by the answer given: 0 the asker's last known result, 1 visible, 2 hidden.
    uint64_t why[6], unwaited[6], given[3];
    // Those answers against the asker's own result of the same frame, once it came: 0 the same (visible or hidden),
    // 1 given visible and it was hidden (drawn depth-tested for the frames between: nothing shows), 2 given hidden and
    // it was visible (it shows that many frames late).
    uint64_t proved[3];
    uint64_t aged[4], aged_reveal[4], aged_hide[4];   // audit: an answer 1, 2 or 3 frames old against this frame's
};
struct OtherCaller {   // callers outside the three known ones (the lens flare, the yes/no effect test), by address
    uintptr_t caller;
    uint64_t tests, visible, served;
};
struct Camera {
    float position[3], forward[3];
};
// The test in progress: the game's own test runs inside our hook, and its readback of the 16 x 16 result reaches us
// through Image::readback (visibility_readback_begin / _end).
struct Active {
    uint64_t key;
    Entry *entry;
    const Texels *earlier;   // the result the answering gives (when usable)
    bool usable, readback, copied, served, have_now;
    Texels now;
};

Device *owner;
Device *visual_owner;
VisualVisibilityReadback visual_read;
void *visual_context;
ScreenVisibilityHooks hooks;
game::Detour detour;
Query stock;
unsigned mode;
bool gate_patched;
// native.visibility_true_box (default 1; 0 keeps the game's values): the
// character box starts empty (+- the largest float) instead of at the game's (1000, 1000) .. (-1000, -1000), so its
// rectangle is the character's own at any background resolution. With the game's start values, a character lying
// wholly right of x = 1000 (or below y = 1000) gets a rectangle stretched to x = 1000 (y = 1000): its 64 samples
// spread over the stretch and can all miss the character and land on nearer walls, and the character is hidden (no
// body, name, Tab or talking) though in plain view. Below 1000 pixels nothing changes. The depth start values stay
// (depths lie within 0..1). Audit mode: true-box.flag beside the DLL also turns it on while it exists.
bool true_box_wanted, true_box_on;
ComPtr<ID3D12Resource> readback;
const uint8_t *copies;
std::array<Slot, slot_count> slots;
Slot *current;
Active *active;
std::unordered_map<uint64_t, Entry> entries;
uint64_t frame = UINT64_MAX, jump_frame = 0, logged = 0, pruned = 0;
Camera last_camera{};
bool have_camera;
KindStats stats[Kinds]{};
std::array<OtherCaller, 8> others{};
uintptr_t module_base;
uint64_t jumps, busy_frames, full_frames, copy_checked, copy_mismatch, count_mismatch;

// Audit detail per place: a place starts at the first frame and wherever the camera moves more than 10 units between
// two frames (a zone change or a teleport). Each place logs its own counts when it ends and has its own budget of named
// lines (late answers that flip hidden and visible, copy or count mismatches), so a later stop can always report.
constexpr float place_move_sq = 100.f;
constexpr unsigned place_line_budget = 60;
unsigned place_lines, places;
uint64_t place_frame;
KindStats place_start[Kinds];
uint64_t place_copy_mismatch, place_count_mismatch;
// The longest run of consecutive late frames of one asker, in this place and in the whole run (rule 3 of the
// answering's rules: no asker stays wrong for longer than the original's cadence, 3 frames).
struct LongestRun {
    uint32_t frames;
    uint64_t frame;
    uintptr_t self;
    Kind kind;
    char name[32];
};
// Rule 3's fault line counts every test except thin glow tests; their runs are reported apart (place_thin, thin_longest).
LongestRun place_longest, longest, place_thin, thin_longest;
// The earliest frame whose camera is the current one (unchanged to 0.0001 units and about 0.001 degrees since then).
uint64_t same_view_from;
bool frame_still;
// Thin glow tests per frame answered visible by the game's own test and by ours (ours: the copy where it answers, else
// the game's), and per audit window: frames, still frames, frames with any thin glow answered visible and the visible
// count summed (game and ours), late answers, those from a still camera, and the longest late run.
uint32_t frame_thin_game, frame_thin_ours;
struct ThinWindow {
    uint32_t frames, still_frames, game_frames, ours_frames, longest;
    uint64_t tests, game_visible, ours_visible, late, steady, steady_late;
    // Late reveals and hides by the test the copy came from (Copy::made: empty, drawn, drawn thin). Ours minus the
    // game's visible count is hides minus reveals.
    uint64_t reveal_from[3], hide_from[3];
} thin_window;
// Per frame: glow tests that drew (read back) and thin ones among them, and tests the game waited for (the most in one
// frame, in this place and in the whole run).
uint32_t frame_glows, frame_thin, frame_waits;
struct FrameMax { uint32_t glows, thin, waits; };
FrameMax place_max, run_max;
// native.visibility_glow_waits: 0 glows answered like the rest; 1 thin glow tests take the game's own waited test;
// 2 every glow test does.
unsigned glow_waits;
// native.visibility_waits: 0 (default) a test with no earlier result the rule allows is answered without the game's
// own waited test, outside a camera jump (test(), below); 1 it takes the game's own waited test, as before.
bool first_waits;
// The answers given then where the asker has no result of its own: every sample passed, and none.
const Texels all_visible = [] { Texels t; t.fill(0xFF); return t; }();
const Texels all_hidden{};

// Diagnostic, audit mode only: while answer-ours.flag exists beside the DLL, every test the answering would answer
// (asked in the previous frame, no camera jump since, a result at most 3 frames old) gets that earlier result, as in
// answer mode, after the game's own waited test has run and been recorded. So the game's readers (Tab, talking) can be
// compared with the game's answers and with ours at the same spot in one launch. Each switch logs the tests given our
// answer since the last switch and how many of them the game's waited test answered the other way (visible against
// hidden).
bool answer_ours;
uint64_t ours_given, ours_given_differs;

// Diagnostic, audit mode only.
// - native.visibility_watch = name[,name...]: every test of a character or door whose name contains one of them logs a
//   line: frame, time since the previous frame, rectangle, depth, the game's waited count, the count the game used,
//   the earlier result's count, the camera position and the actor entity's first eight floats (position, rotation).
// - every-4th.flag beside the DLL: while it exists, the character test keeps the game's own cadence (each character
//   every 4th frame), as in the unchanged game; without it, the launch setting (native.visibility_every_frame).
std::vector<std::string> watch_names;
bool every_frame_wanted, every_4th;
uint64_t forced_seen, counter_one, counter_other;
// Audit windows: while audit-window.txt beside the DLL holds a label, each asker's answer changes are counted per
// window; a new label (or an empty file) ends the window with a table (askers whose answers changed).
uint32_t window_id;
char window_label[48];
uint64_t window_start;
FILETIME window_written{};
int32_t last_counter;
bool have_counter;
LARGE_INTEGER last_frame_qpc{};
double frame_us;
void set_gate_logged(bool every_frame);
void set_true_box_logged(bool on);
Kind kind_of(uintptr_t caller);
void asker_name(uintptr_t self, Kind kind, char (&name)[32]);

void poll_every_4th() {
    static const std::wstring flag = dll_dir() + L"\\every-4th.flag";
    const bool on = GetFileAttributesW(flag.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (on == every_4th)
        return;
    every_4th = on;
    set_gate_logged(every_frame_wanted && !on);
}

void end_window() {
    if (!window_id)
        return;
    struct Row { const Entry *e; uintptr_t self; Kind kind; };
    std::vector<Row> rows;
    unsigned askers = 0, game_flicker = 0, ours_beyond = 0;
    for (const auto &[key, e] : entries) {
        if (e.window != window_id || !e.window_frames)
            continue;
        ++askers;
        game_flicker += e.changes[0] > 2;
        ours_beyond += e.changes[2] > e.changes[1] + 2;
        if (e.changes[0] || e.changes[1] || e.changes[2])
            rows.push_back({&e, uintptr_t(uint32_t(key)), kind_of(uintptr_t(key >> 32))});
    }
    log("native: visibility window %s ended frames=%llu askers=%u game_flickering=%u ours_beyond_original=%u", window_label,
        static_cast<unsigned long long>(frame - window_start), askers, game_flicker, ours_beyond);
    const auto &t = thin_window;
    if (t.tests)
        log("native: visibility window %s thin frames=%u still_frames=%u tests=%llu game_visible_frames=%u"
            " ours_visible_frames=%u game_visible=%llu ours_visible=%llu late=%llu steady_tests=%llu steady_late=%llu"
            " longest_run=%u late_reveal_from_empty/drawn/thin=%llu/%llu/%llu late_hide_from_empty/drawn/thin=%llu/%llu/%llu",
            window_label, t.frames, t.still_frames, t.tests, t.game_frames, t.ours_frames, t.game_visible, t.ours_visible,
            t.late, t.steady, t.steady_late, t.longest, t.reveal_from[0], t.reveal_from[1], t.reveal_from[2],
            t.hide_from[0], t.hide_from[1], t.hide_from[2]);
    std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.e->changes[0] > b.e->changes[0]; });
    for (size_t i = 0; i < rows.size() && i < 40; ++i) {
        char name[32];
        asker_name(rows[i].self, rows[i].kind, name);
        const auto &e = *rows[i].e;
        log("native: visibility window %s asker caller=%s self=%08X name=%s frames=%u game_changes=%u original_changes=%u"
            " ours_changes=%u", window_label, kind_names[rows[i].kind], unsigned(rows[i].self), name, e.window_frames,
            e.changes[0], e.changes[1], e.changes[2]);
    }
    window_id = 0;
}
void poll_window() {
    static const std::wstring path = dll_dir() + L"\\audit-window.txt";
    WIN32_FILE_ATTRIBUTE_DATA a{};
    const bool exists = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a);
    if (!exists && !window_id)
        return;
    if (exists && CompareFileTime(&a.ftLastWriteTime, &window_written) == 0)
        return;
    window_written = exists ? a.ftLastWriteTime : FILETIME{};
    char label[48]{};
    if (exists)
        if (FILE *f = _wfopen(path.c_str(), L"rb")) {
            fread(label, 1, sizeof label - 1, f);
            fclose(f);
        }
    for (char &c : label)
        if (c && !std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_')
            c = 0;
    end_window();
    if (!label[0])
        return;
    static uint32_t next_id;
    window_id = ++next_id;
    thin_window = {};
    std::memcpy(window_label, label, sizeof label);
    window_start = frame;
    log("native: visibility window %s starts frame=%llu", window_label, static_cast<unsigned long long>(frame));
}
// One frame's three answers of an asker (each counted only when known).
void window_note(Entry &e, int game, int original, int ours) {
    if (!window_id)
        return;
    if (e.window != window_id) {
        e.window = window_id;
        e.window_frames = 0;
        for (int i = 0; i < 3; ++i) { e.changes[i] = 0; e.last[i] = -1; }
    }
    ++e.window_frames;
    const int now[3] = {game, original, ours};
    for (int i = 0; i < 3; ++i) {
        if (now[i] < 0)
            continue;
        e.changes[i] += e.last[i] >= 0 && e.last[i] != now[i];
        e.last[i] = int8_t(now[i]);
    }
}

void poll_answer_ours() {
    static const std::wstring flag = dll_dir() + L"\\answer-ours.flag";
    const bool on = GetFileAttributesW(flag.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (on == answer_ours)
        return;
    answer_ours = on;
    log("native: visibility answer-ours %s frame=%llu since the last switch: tests given our answer=%llu, the game's answer"
        " the other way=%llu", on ? "on" : "off", static_cast<unsigned long long>(frame),
        static_cast<unsigned long long>(ours_given), static_cast<unsigned long long>(ours_given_differs));
    ours_given = ours_given_differs = 0;
}

void poll_true_box() {
    static const std::wstring flag = dll_dir() + L"\\true-box.flag";
    const bool on = true_box_wanted || GetFileAttributesW(flag.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (on != true_box_on && hooks.box_start[0])
        set_true_box_logged(on);
}

template<typename T>
T read(uintptr_t address) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void *>(address), sizeof v);
    return v;
}

// The game's count (its readback, checked by discovery): bit 7 of the first byte of every second pixel of every second
// row, 4 for each, 0 to 256.
uint32_t count(const uint8_t *texels, size_t pitch) {
    uint32_t n = 0;
    for (unsigned row = 0; row < 16; row += 2)
        for (unsigned column = 0; column < 16; column += 2)
            n += (texels[row * pitch + column * 4] & 0x80) ? 4 : 0;
    return n;
}
uint32_t count(const Texels &t) { return count(t.data(), 64); }

Camera camera_of(const D3DMATRIX &v) {
    Camera c;
    c.forward[0] = v._13; c.forward[1] = v._23; c.forward[2] = v._33;
    c.position[0] = -(v._41 * v._11 + v._42 * v._12 + v._43 * v._13);
    c.position[1] = -(v._41 * v._21 + v._42 * v._22 + v._43 * v._23);
    c.position[2] = -(v._41 * v._31 + v._42 * v._32 + v._43 * v._33);
    return c;
}
// Audit: the camera's change between two consecutive tested frames, in bins, and per bin how often the previous
// frame's answer differed from this frame's (the jump threshold is set from these).
constexpr float angle_bins[] = {0.25f, 0.5f, 1, 2, 5, 10, 20};   // degrees; the last bin is everything above
constexpr float move_bins[] = {0.02f, 0.05f, 0.1f, 0.2f, 0.5f, 1, 3};   // units (yalms)
constexpr unsigned bin_count = 8;
struct SpeedBins {
    uint64_t tests[bin_count], reveal[bin_count], hide[bin_count];
};
SpeedBins angle_stats[Kinds], move_stats[Kinds];
struct JointCell { uint64_t tests, reveal, hide; };
JointCell joint_stats[Kinds][bin_count][bin_count];   // [angle bin][move bin]: a threshold on both is read off this
unsigned angle_bin, move_bin;   // this frame's
template<size_t N>
unsigned bin_of(const float (&edges)[N], float value) {
    unsigned i = 0;
    while (i < N && value > edges[i]) ++i;
    return i;
}
void camera_change(const Camera &a, const Camera &b) {
    float dot = 0, move = 0;
    for (int i = 0; i < 3; ++i) {
        dot += a.forward[i] * b.forward[i];
        const float d = a.position[i] - b.position[i];
        move += d * d;
    }
    angle_bin = bin_of(angle_bins, std::acos(std::clamp(dot, -1.f, 1.f)) * 57.29578f);
    move_bin = bin_of(move_bins, std::sqrt(move));
}

bool same_view(const Camera &a, const Camera &b) {
    float dot = 0, move = 0;
    for (int i = 0; i < 3; ++i) {
        dot += a.forward[i] * b.forward[i];
        const float d = a.position[i] - b.position[i];
        move += d * d;
    }
    return dot >= jump_cos && move <= jump_move_sq;
}

// The unchanged game's character cadence (discovered with hooks.character_gate; offsets fixed by the matched code).
// From the character's query object (actor + 0x8F0): its frame of four at actor + 0x9F0, its forced byte at
// actor + 0x9F8, its entity pointer at actor + 0x70 (event bits 7 and 8 of the entity's + 0x120 word).
constexpr uintptr_t frame_slot_offset = 0x100, forced_offset = 0x108, entity_offset = 0x880, event_offset = 0x120;
constexpr uint32_t event_bits = 0x180;
int32_t game_value(uintptr_t object, uint8_t offset) {
    const auto o = read<uintptr_t>(object);
    return o ? read<int32_t>(o + offset) : 0;
}
int32_t game_counter() { return game_value(hooks.counter_object, hooks.counter_offset); }
// Whether the unchanged game tests this character in this frame (its gate, in the same order of checks).
bool original_tests(const Entry &entry, uintptr_t self) {
    if (entry.forced == frame || game_value(hooks.mode_object, hooks.mode_offset))
        return true;
    if (const auto entity = read<uintptr_t>(self - entity_offset); entity && (read<uint32_t>(entity + event_offset) & event_bits))
        return true;
    return game_counter() % 4 == read<int32_t>(self + frame_slot_offset);   // signed remainder, as the game's
}
const Copy *copy_at(const Entry &e, uint64_t f) {
    const Copy &c = e.copies[f % 4];
    return f != UINT64_MAX && c.frame == f && c.usable ? &c : nullptr;
}
const Copy *latest_copy(const Entry &e) {
    const Copy *best = nullptr;
    for (const auto &c : e.copies)
        if (c.usable && c.frame != UINT64_MAX && (!best || c.frame > best->frame))
            best = &c;
    return best;
}
// A result the answering may give in this frame: from an earlier frame, not before the last camera jump, at most
// max_age frames old.
bool recent(const Copy *c) {
    return c && c->frame < frame && c->frame >= jump_frame && c->frame + max_age >= frame;
}

Kind kind_of(uintptr_t caller) {
    if (hooks.character_call && caller == hooks.character_call + 5) return Character;
    if (hooks.door_call && caller == hooks.door_call + 5) return Door;
    if (hooks.glow_call && caller == hooks.glow_call + 5) return Glow;
    return Other;
}

bool create_gpu(Renderer &r) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = UINT64(slot_count) * slot_capacity * copy_stride;
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(r.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
            IID_PPV_ARGS(&readback))))
        return false;
    void *mapped = nullptr;
    if (FAILED(readback->Map(0, nullptr, &mapped)))
        return false;
    copies = static_cast<const uint8_t *>(mapped);
    return true;
}

// A finished frame's copies become each asker's latest result (unless a newer one, a waited test, is already there).
void consume(Slot &s) {
    if (s.consumed)
        return;
    s.consumed = true;
    const uint64_t base = uint64_t(&s - slots.data()) * slot_capacity;
    for (size_t i = 0; i < s.tests.size(); ++i) {
        const auto &p = s.tests[i];
        const uint8_t *copy = copies + (base + i) * copy_stride;
        if (p.has_waited) {
            ++copy_checked;
            const uint32_t copied = count(copy, 256);
            if (copied != p.waited) {
                ++copy_mismatch;
                if (place_lines < place_line_budget) {
                    ++place_lines;
                    log("native: visibility audit copy mismatch frame=%llu key=%016llX copied=%u waited=%u", s.frame,
                        static_cast<unsigned long long>(p.key), copied, p.waited);
                }
            }
        }
        if (const auto e = entries.find(p.key); e != entries.end()) {
            Copy &c = e->second.copies[s.frame % 4];
            if (c.frame == UINT64_MAX || c.frame <= s.frame) {
                for (unsigned row = 0; row < 16; ++row)
                    std::memcpy(c.texels.data() + row * 64, copy + row * 256, 64);
                if (c.frame != s.frame)
                    c.made = 1;   // (the audit set it at the test, in the same frame)
                c.frame = s.frame;
                c.usable = true;
            }
            if (Entry &asker = e->second; asker.given == s.frame) {   // its first result of its own since it was answered without one
                const bool visible = count(copy, 256) > 0;
                ++stats[kind_of(uintptr_t(p.key >> 32))].proved[asker.gave_visible == visible ? 0 : asker.gave_visible ? 1 : 2];
            }
        }
    }
}

void poll(Renderer &r) {
    const uint64_t done = r.completed();
    for (auto &s : slots)
        if (!s.consumed && s.resolved && s.fence <= done)
            consume(s);
}

void log_stats(const char *when);

void end_place() {
    if (!places)
        return;
    for (unsigned k = 0; k < Kinds; ++k) {
        const auto &s = stats[k], &b = place_start[k];
        if (s.tests == b.tests)
            continue;
        log("native: visibility audit place %u ended frame=%llu frames=%llu caller=%s tests=%llu visible=%llu late=%llu"
            " late_reveal=%llu late_hide=%llu late_value=%llu ages_1/2/3_reveal=%llu/%llu/%llu ages_1/2/3_hide=%llu/%llu/%llu"
            " copy_mismatch=%llu count_mismatch=%llu phase=%llu latest=%llu against_this_frame_reveal=%llu"
            " against_this_frame_hide=%llu no_reference=%llu after_jump_ahead=%llu thin=%llu thin_late=%llu thin_steady=%llu"
            " thin_steady_late=%llu", places, frame, frame - place_frame, kind_names[k],
            s.tests - b.tests, s.visible - b.visible, s.late - b.late, s.late_reveal - b.late_reveal,
            s.late_hide - b.late_hide, s.late_value - b.late_value, s.aged_reveal[1] - b.aged_reveal[1],
            s.aged_reveal[2] - b.aged_reveal[2], s.aged_reveal[3] - b.aged_reveal[3], s.aged_hide[1] - b.aged_hide[1],
            s.aged_hide[2] - b.aged_hide[2], s.aged_hide[3] - b.aged_hide[3], copy_mismatch - place_copy_mismatch,
            count_mismatch - place_count_mismatch, s.phase - b.phase, s.latest - b.latest, s.fresh_reveal - b.fresh_reveal,
            s.fresh_hide - b.fresh_hide, s.no_reference - b.no_reference, s.ahead - b.ahead, s.thin - b.thin,
            s.thin_late - b.thin_late, s.thin_steady - b.thin_steady, s.thin_steady_late - b.thin_steady_late);
    }
    log("native: visibility audit place %u per-frame most glows=%u thin=%u waits=%u", places, place_max.glows,
        place_max.thin, place_max.waits);
}
void log_longest(const char *what, unsigned place, const LongestRun &r) {
    if (r.frames)
        log("native: visibility audit %s place=%u longest_late_run=%u frames, ending frame=%llu caller=%s self=%08X name=%s", what,
            place, r.frames, r.frame, kind_names[r.kind], unsigned(r.self), r.name);
    else
        log("native: visibility audit %s place=%u longest_late_run=0", what, place);
}
void new_place(const Camera &at) {
    end_place();
    if (places) {
        log_longest("place-run", places, place_longest);
        log_longest("place-run-thin", places, place_thin);
    }
    place_longest = place_thin = {};
    place_max = {};
    ++places;
    place_frame = frame;
    place_lines = 0;
    std::memcpy(place_start, stats, sizeof stats);
    place_copy_mismatch = copy_mismatch;
    place_count_mismatch = count_mismatch;
    log("native: visibility audit place %u starts frame=%llu camera=[%.2f %.2f %.2f]", places, frame, at.position[0],
        at.position[1], at.position[2]);
}

// Debug labels only: the asker's name (characters keep the query object at actor + 0x8F0, doors and lamps at + 0x88C;
// the actor's entity at + 0x70 holds its name at + 0x7C).
bool copy_guarded(void *to, uintptr_t from, size_t n) {
    __try { std::memcpy(to, reinterpret_cast<const void *>(from), n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void asker_name(uintptr_t self, Kind kind, char (&name)[32]) {
    std::memset(name, 0, sizeof name);
#ifdef XI12_SCENE_DEBUG
    uint32_t entity = 0;
    const uintptr_t offset = kind == Character ? 0x8F0 : 0x88C;
    if (kind > Door || !copy_guarded(&entity, self - offset + 0x70, 4) || !entity || !copy_guarded(name, entity + 0x7C, 28))
        std::memset(name, 0, sizeof name);
    name[28] = 0;
    for (char &c : name)
        if (c && (c < 33 || c > 126))
            c = '_';
#else
    (void)self; (void)kind;   // (the player build never reads or logs a character's name: audit lines carry the address)
#endif
    if (!name[0])
        std::strcpy(name, "-");
}
// The 64 sampled pixels (every second pixel of every second row) that differ in the bit the game counts.
unsigned samples_apart(const Texels &a, const Texels &b) {
    unsigned n = 0;
    for (unsigned row = 0; row < 16; row += 2)
        for (unsigned column = 0; column < 16; column += 2)
            n += ((a[row * 64 + column * 4] ^ b[row * 64 + column * 4]) & 0x80) != 0;
    return n;
}
void asker_line(const char *what, Kind kind, uintptr_t self, const float *rect, uint32_t z, uint64_t age, uint32_t earlier,
    uint32_t now, unsigned apart) {
    if (place_lines >= place_line_budget)
        return;
    ++place_lines;
    char name[32];
    asker_name(self, kind, name);
    float depth;
    std::memcpy(&depth, &z, 4);
    float r[4]{};
    copy_guarded(r, reinterpret_cast<uintptr_t>(rect), sizeof r);
    log("native: visibility audit asker %s place=%u frame=%llu caller=%s self=%08X name=%s rect=[%.1f %.1f %.1f %.1f]"
        " depth=%.6f age=%llu earlier=%u now=%u samples_apart=%u", what, places, frame, kind_names[kind], unsigned(self), name,
        r[0], r[1], r[2], r[3], depth, age, earlier, now, apart);
}

void begin_frame(Renderer &r) {
    if (current && !current->resolved) {
        // A frame that ended without Present: its copies are dropped; the slot is reused once its work is done.
        current->tests.clear();
        current->fence = r.pending_value();
        current->resolved = true;
    }
    if (frame != UINT64_MAX)
        for (auto *m : {&place_max, &run_max}) {
            m->glows = (std::max)(m->glows, frame_glows);
            m->thin = (std::max)(m->thin, frame_thin);
            m->waits = (std::max)(m->waits, frame_waits);
        }
    if (window_id && frame != UINT64_MAX) {
        ++thin_window.frames;
        thin_window.still_frames += frame_still;
        thin_window.game_frames += frame_thin_game > 0;
        thin_window.ours_frames += frame_thin_ours > 0;
        thin_window.game_visible += frame_thin_game;
        thin_window.ours_visible += frame_thin_ours;
    }
    frame_glows = frame_thin = frame_waits = frame_thin_game = frame_thin_ours = 0;
    frame = r.frame;
    if (mode == 2 && !watch_names.empty()) {
        LARGE_INTEGER now, f;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&f);
        frame_us = last_frame_qpc.QuadPart ? 1e6 * double(now.QuadPart - last_frame_qpc.QuadPart) / double(f.QuadPart) : 0;
        last_frame_qpc = now;
    }
    if (mode == 2) {
        static uint64_t polled;
        if (frame >= polled + 15) {
            polled = frame;
            poll_answer_ours();
            poll_every_4th();
            poll_window();
            poll_true_box();
        }
    }
    poll(r);
    const Camera now = camera_of(view_of(owner));
    if (mode == 2) {
        float move = 0;
        for (int i = 0; i < 3; ++i)
            move += (now.position[i] - last_camera.position[i]) * (now.position[i] - last_camera.position[i]);
        if (!have_camera || move > place_move_sq)
            new_place(now);
    }
    if (mode == 2 && !watch_names.empty())   // the watch: the game camera of every frame (where the tests look from)
        log("native: visibility camera frame=%llu dt_us=%.0f camera=[%.4f %.4f %.4f] forward=[%.4f %.4f %.4f]", frame, frame_us,
            now.position[0], now.position[1], now.position[2], now.forward[0], now.forward[1], now.forward[2]);
    {
        double dot = 0, move = 0;
        for (int i = 0; i < 3; ++i) {
            dot += double(last_camera.forward[i]) * now.forward[i];
            const double d = double(last_camera.position[i]) - now.position[i];
            move += d * d;
        }
        frame_still = have_camera && dot > 1 - 1e-10 && move < 1e-8;
        if (!frame_still)
            same_view_from = frame;
    }
    if (have_camera)
        camera_change(last_camera, now);
    else
        angle_bin = move_bin = bin_count - 1;
    if (!have_camera || !same_view(last_camera, now)) {
        jump_frame = frame;
        jumps += have_camera;
    }
    last_camera = now;
    have_camera = true;
    if (gate_patched) {
        // The game's forced byte is cleared by its own gate just before the test, so it is read here, at the start of
        // the frame, for the characters asked in the previous one.
        for (auto &[key, e] : entries) {
            uint8_t forced = 0;
            if (uint32_t(key >> 32) == hooks.character_call + 5 && e.asked + 1 == frame &&
                copy_guarded(&forced, uintptr_t(uint32_t(key)) + forced_offset, 1) && forced) {
                e.forced = frame;
                ++forced_seen;
            }
        }
        const int32_t c = game_counter();
        if (have_counter)
            ++(c == last_counter + 1 ? counter_one : counter_other);
        last_counter = c;
        have_counter = true;
    }
    Slot &s = slots[frame % slot_count];
    current = nullptr;
    if (!s.consumed) {
        if (!s.resolved || s.fence > r.completed()) {
            ++busy_frames;   // that frame's copies have not come back yet: the game's own waited test this frame
            return;
        }
        consume(s);
    }
    s.frame = frame;
    s.fence = 0;
    s.tests.clear();
    s.resolved = false;
    s.consumed = false;
    current = &s;
    if (frame >= pruned + 256) {
        pruned = frame;
        for (auto i = entries.begin(); i != entries.end();)
            i = i->second.asked + 64 < frame ? entries.erase(i) : std::next(i);
    }
}

void log_stats(const char *when) {
    for (unsigned k = 0; k < Kinds; ++k) {
        const auto &s = stats[k];
        if (!s.tests)
            continue;
        log("native: visibility answering %s frame=%llu mode=%u caller=%s tests=%llu visible=%llu served=%llu waited=%llu"
            " empty=%llu copies=%llu answer_age_1/2/3=%llu/%llu/%llu audit: late=%llu late_reveal=%llu late_hide=%llu"
            " late_value=%llu phase=%llu latest=%llu against_this_frame_reveal=%llu against_this_frame_hide=%llu"
            " no_reference=%llu after_jump_ahead=%llu thin=%llu thin_late=%llu thin_steady=%llu thin_steady_late=%llu", when,
            frame, mode, kind_names[k], s.tests,
            s.visible, s.served, s.waited, s.empty, s.copies, s.age[1], s.age[2], s.age[3], s.late, s.late_reveal, s.late_hide,
            s.late_value, s.phase, s.latest, s.fresh_reveal, s.fresh_hide, s.no_reference, s.ahead, s.thin, s.thin_late,
            s.thin_steady, s.thin_steady_late);
    }
    for (unsigned k = 0; k < Kinds; ++k)
        if (const auto &s = stats[k]; s.waited || s.given[0] + s.given[1] + s.given[2])
            log("native: visibility answering %s caller=%s: waited for the game's own test %llu (never asked before %llu, asked 2 to 4 frames"
                " ago %llu, 5 to 64 frames ago %llu, the camera jumped %llu, asked last frame with no result back %llu, glows that wait by"
                " rule %llu); answered without a wait %llu (never asked before %llu, asked 2 to 4 frames ago %llu, 5 to 64 frames ago %llu,"
                " asked last frame with no result back %llu), of them given their last known result %llu, visible %llu, hidden %llu; the"
                " first such answer of each against the asker's own result when it came: the same %llu, given visible and it was hidden"
                " %llu, given hidden and it was visible %llu",
                when, kind_names[k], s.waited, s.why[0], s.why[1], s.why[2], s.why[3], s.why[4], s.why[5],
                s.given[0] + s.given[1] + s.given[2], s.unwaited[0], s.unwaited[1], s.unwaited[2], s.unwaited[4], s.given[0], s.given[1], s.given[2],
                s.proved[0], s.proved[1], s.proved[2]);
    for (unsigned k = 0; k < Kinds; ++k)
        if (const auto &s = stats[k]; s.aged[1])
            log("native: visibility answering %s ages caller=%s answer 1/2/3 frames old against this frame's:"
                " tests=%llu/%llu/%llu reveal=%llu/%llu/%llu hide=%llu/%llu/%llu", when, kind_names[k], s.aged[1], s.aged[2],
                s.aged[3], s.aged_reveal[1], s.aged_reveal[2], s.aged_reveal[3], s.aged_hide[1], s.aged_hide[2], s.aged_hide[3]);
    log("native: visibility answering %s jumps=%llu busy_frames=%llu full_frames=%llu askers=%zu character_every_frame=%u"
        " copies_checked=%llu copy_mismatch=%llu count_mismatch=%llu forced_seen=%llu counter_steps_one/other=%llu/%llu",
        when, jumps, busy_frames, full_frames, entries.size(), unsigned(gate_patched), copy_checked, copy_mismatch,
        count_mismatch, forced_seen, counter_one, counter_other);
    for (unsigned k = 0; k < Kinds; ++k)
        for (const auto *bins : {&angle_stats[k], &move_stats[k]}) {
            uint64_t total = 0;
            for (unsigned b = 0; b < bin_count; ++b) total += bins->tests[b];
            if (!total)
                continue;
            char line[512];
            int n = 0;
            for (unsigned b = 0; b < bin_count; ++b)
                n += snprintf(line + n, sizeof line - n, " %llu/%llu/%llu", bins->tests[b], bins->reveal[b], bins->hide[b]);
            log("native: visibility answering %s speed caller=%s by=%s tests/reveal/hide:%s", when, kind_names[k],
                bins == &angle_stats[k] ? "degrees(0.25,0.5,1,2,5,10,20,more)" : "units(0.02,0.05,0.1,0.2,0.5,1,3,more)", line);
        }
    for (unsigned k = 0; k < Kinds; ++k) {
        std::string cells;
        char cell[64];
        for (unsigned a = 0; a < bin_count; ++a)
            for (unsigned m = 0; m < bin_count; ++m)
                if (const auto &c = joint_stats[k][a][m]; c.tests) {
                    snprintf(cell, sizeof cell, " %u.%u:%llu/%llu/%llu", a, m, c.tests, c.reveal, c.hide);
                    cells += cell;
                }
        if (!cells.empty())
            log("native: visibility answering %s joint caller=%s angle_bin.move_bin:tests/reveal/hide%s", when, kind_names[k],
                cells.c_str());
    }
    for (const auto &o : others)
        if (o.tests)
            log("native: visibility answering %s other caller=+0x%X tests=%llu visible=%llu served=%llu", when,
                unsigned(o.caller - module_base), o.tests, o.visible, o.served);
}

OtherCaller *other_caller(uintptr_t caller) {
    for (auto &o : others)
        if (o.caller == caller || !o.caller) {
            o.caller = caller;
            return &o;
        }
    return nullptr;
}

bool result_picture(const Image &image, UINT s) {
    return image.width == 16 && image.height == 16 && s == 0 && image.shadow.size() > s && image.shadow[s].size() == texel_bytes;
}

void serve(Image &image, UINT s, const Texels &texels) {
    std::memcpy(image.shadow[s].data(), texels.data(), texel_bytes);
}

// The game's clamp (Impl: guard rectangle within 256 pixels of the viewport, nothing drawn when its on-screen part is
// empty) and its shrink's sample columns gx0 + 1 + i (gx1 - gx0 - 1) / sx, clamped to the scratch picture (W', H'):
// one pixel wide puts every column on gx1, outside the painted [gx0, gx1); a wider rectangle keeps every column inside.
bool thin_test(const float *rect, uint32_t scratch_w, uint32_t scratch_h) {
    D3DVIEWPORT8 vp{};
    iface_of(owner)->GetViewport(&vp);
    int x0 = int(rect[0]), y0 = int(rect[1]), x1 = int(rect[2]), y1 = int(rect[3]);
    if (x1 < x0) std::swap(x0, x1);
    if (y1 < y0) std::swap(y0, y1);
    const int w = int(vp.Width), h = int(vp.Height);
    const int gx0 = (std::max)(x0, -256), gy0 = (std::max)(y0, -256);
    const int gx1 = x1 >= w + 256 ? w + 256 : x1, gy1 = y1 >= h + 256 ? h + 256 : y1;
    const int cx0 = (std::max)(x0, 0), cy0 = (std::max)(y0, 0);
    const int cx1 = x1 >= w ? w : x1, cy1 = y1 >= h ? h : y1;
    if (cx1 - cx0 < 1 || cy1 - cy0 < 1)
        return false;   // the game answers 0 without drawing
    float fw, fh;
    std::memcpy(&fw, &scratch_w, 4);
    std::memcpy(&fh, &scratch_h, 4);
    const int max_x = int(fw) - 1, max_y = int(fh) - 1;
    return (gx1 - gx0 == 1 && gx1 <= max_x) || (gy1 - gy0 == 1 && gy1 <= max_y);
}

uint32_t __fastcall test(void *self, void *, const float *rect, uint32_t z, uint32_t w, uint32_t h, uint32_t a,
    uint32_t b, uint32_t c, uint32_t d, uint32_t e) {
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const auto game = [&] { return stock(self, rect, z, w, h, a, b, c, d, e); };
    if (!mode || !owner || active || visual_read)
        return game();
    Renderer &r = renderer_of(owner);
    if (r.frame != frame)
        begin_frame(r);
    const Kind kind = kind_of(caller);
    auto &ks = stats[kind];
    ++ks.tests;
    OtherCaller *oc = kind == Other ? other_caller(caller) : nullptr;
    if (oc)
        ++oc->tests;
    if (mode == 2 && frame >= logged + 1800) {   // (the audit's: in play these lines pushed useful ones out of the log)
        logged = frame;
        log_stats("running");
    }

    const uint64_t key = uint64_t(caller) << 32 | reinterpret_cast<uintptr_t>(self);
    Entry &entry = entries[key];
    const bool continuing = entry.asked != UINT64_MAX && entry.asked + 1 == frame;
    // Characters (while tested every frame by us): the answer the unchanged game would show. In a frame where it tests
    // the character, the result of two frames before (the same phase of a camera that alternates between two places
    // every frame, as the game's own does at some spots); in the frames between, the result of its latest test frame.
    // Everything else, and a character whose phase result is missing: the latest result, as before.
    const bool phased = kind == Character && gate_patched;
    const bool original_now = !phased || original_tests(entry, reinterpret_cast<uintptr_t>(self));
    const Copy *earlier = nullptr;
    if (phased)
        earlier = original_now ? (frame >= 2 ? copy_at(entry, frame - 2) : nullptr) : copy_at(entry, entry.original);
    const bool phase = recent(earlier);
    if (!phase)
        earlier = latest_copy(entry);
    const bool thin = kind == Glow && thin_test(rect, w, h);
    const bool waits = kind == Glow && (glow_waits >= 2 || (glow_waits == 1 && thin));
    const bool usable = !waits && continuing && frame != jump_frame && recent(earlier);
    const unsigned why = waits ? 5 : frame == jump_frame ? 3 : continuing ? 4 : entry.asked == UINT64_MAX ? 0 : frame - entry.asked <= 4 ? 1 : 2;
    // No earlier result the rule allows. The game's own test would now wait for the graphics card, and in D3D12 that
    // is a wait for the whole of the previous frame's work: about 8 ms at 5 120 x 2 160 with the light on, a hitch
    // each time, and walking through a town it came many times a minute. Outside a camera
    // jump (where every asker takes the game's own test, so that nothing goes missing for a frame in a fast turn) the
    // test is answered at once, and its own result follows from its copy one to three frames later:
    //   an asker tested the frame before whose result is late: its last known result;
    //   a character: its last known result, else visible (the game's own start value for a character, which the
    //     unchanged game keeps for up to three frames before its first test, as it keeps a result between tests);
    //   a door: visible (on two walks through Lower Jeuno every door test that came back after a pause answered
    //     visible, 405 of 405; a door is drawn depth-tested, so one that is hidden after all shows nothing);
    //   a glow, the lens flare, an effect's test: its last known result, else hidden (they are not depth-tested, and
    //     must not flash).
    // A last known result from before the last camera jump is not one. The answer given stands until a result made
    // since arrives, so that nothing blinks between the two (a door given visible whose last known result was hidden).
    const Texels *given = nullptr;
    unsigned gave = 0;
    if (mode == 1 && !usable && !waits && frame != jump_frame && !first_waits) {
        const Copy *const known = latest_copy(entry);
        const bool have = known && known->frame >= jump_frame;
        if (continuing && entry.given != UINT64_MAX && entry.given >= jump_frame && (!known || known->frame < entry.given))
            gave = entry.gave == 0 && !have ? (kind == Character || kind == Door ? 1 : 2) : entry.gave;
        else {
            gave = kind == Door && !continuing ? 1 : have ? 0 : kind == Character || kind == Door ? 1 : 2;
            entry.given = frame;
        }
        entry.gave = uint8_t(gave);
        given = gave == 1 ? &all_visible : gave == 2 ? &all_hidden : &known->texels;
        if (entry.given == frame) entry.gave_visible = count(*given) > 0;
    }
    const uint64_t age = usable ? frame - earlier->frame : 0;
    const uint32_t before = usable ? count(earlier->texels) : 0;   // the answer an earlier result gives
    const uint64_t original_was = entry.original;
    if (original_now)
        entry.original = frame;
    entry.asked = frame;
    if (usable)
        ++(phase ? ks.phase : ks.latest);

    Active ctx{key, &entry, usable ? &earlier->texels : given, usable || given};
    active = &ctx;
    const uint32_t answer = game();
    active = nullptr;
#ifdef XI12_SCENE_DEBUG
    if(mode==2 && (kind==Character || kind==Door || kind==Glow)){
        float depth;memcpy(&depth,&z,4);
        static uint32_t logged_w=0,logged_h=0;
        if(w!=logged_w || h!=logged_h){float width,height;memcpy(&width,&w,4);memcpy(&height,&h,4);
            D3DSURFACE_DESC8 desc{};reinterpret_cast<IDirect3DTexture8 *>(a)->GetLevelDesc(b,&desc);
            log("native: eye oracle native scratch input %.0fx%.0f texture %ux%u",width,height,desc.Width,desc.Height);logged_w=w;logged_h=h;}
        character_eye_reference(owner,reinterpret_cast<uintptr_t>(self)-(kind==Door?0x88c:kind==Glow?0x17f:0x8f0),rect,depth,answer);
    }
#endif

    if (ctx.readback && kind == Glow) {
        ++frame_glows;
        frame_thin += thin;
    }
    if (ctx.readback && !(ctx.served && !ctx.have_now))
        ++frame_waits;   // the game read back its own result this frame (in the audit: every test that drew)
    ks.thin += thin && ctx.readback;
    if (!ctx.readback) {
        // Nothing left after the game's clamp: it answered without drawing or reading back. Next frame's earlier
        // result is this one.
        ++ks.empty;
        Copy &c = entry.copies[frame % 4];
        c.frame = frame;
        c.usable = answer == 0;
        c.made = 0;
        c.texels = {};
    } else if (ctx.served && !ctx.have_now) {
        ++ks.served;
        if (usable) ++ks.age[(std::min)(age, max_age)];
        else { ++ks.unwaited[why]; ++ks.given[gave]; }
        if (oc) ++oc->served;
    } else {
        ++ks.waited;
        ++ks.why[why];
    }
    if (ctx.copied) ++ks.copies;
    if (ctx.have_now) {   // the game's waited result this frame (audit, or a test the answering could not answer)
        const uint32_t now = count(ctx.now);
        if (!ctx.served && now != answer) {
            ++count_mismatch;
            if (mode == 2)
                asker_line("count-mismatch", kind, reinterpret_cast<uintptr_t>(self), rect, z, 0, now, answer, 0);
        }
        if (mode == 2) {
            // Answers 1, 2 and 3 frames old (no camera jump since) against this frame's.
            for (uint64_t k = 1; k <= 3; ++k) {
                const unsigned i = unsigned((frame - k) % 4);
                if (frame < k || entry.past_frame[i] != frame - k || frame - k < jump_frame)
                    continue;
                const uint32_t old = entry.past[i];
                ++ks.aged[k];
                ks.aged_reveal[k] += !old && now;
                ks.aged_hide[k] += old && !now;
            }
            entry.past_frame[frame % 4] = frame;
            entry.past[frame % 4] = now;
        }
        // The original's answer in this frame: its own test now, or what it keeps from its latest test frame.
        bool have_reference = original_now;
        uint32_t reference = now;
        if (!original_now) {
            const unsigned i = unsigned(original_was % 4);
            have_reference = original_was != UINT64_MAX && entry.past_frame[i] == original_was;
            reference = have_reference ? entry.past[i] : 0;
        }
        if (mode == 2 && kind <= Door)
            window_note(entry, now > 0, have_reference ? reference > 0 : -1, usable ? before > 0 : now > 0);
        if (mode == 2 && thin) {
            frame_thin_game += now > 0;
            frame_thin_ours += (usable ? before : now) > 0;
            thin_window.tests += window_id != 0;
        }
        if (usable && kind < Kinds && mode == 2) {
            ks.fresh_reveal += !before && now;
            ks.fresh_hide += before && !now;
            ks.no_reference += !have_reference;
        }
        const bool original_stale = !original_now && original_was < jump_frame;
        if (usable && kind < Kinds && have_reference && original_stale)
            ks.ahead += !before != !reference;
        if (usable && kind < Kinds && have_reference && !original_stale) {
            const bool reveal = !before && reference, hide = before && !reference;
            if (thin && mode == 2) {
                const bool steady = earlier->frame >= same_view_from;
                ks.thin_steady += steady;
                ks.thin_steady_late += steady && (reveal || hide);
                if (window_id) {
                    thin_window.reveal_from[earlier->made] += reveal;
                    thin_window.hide_from[earlier->made] += hide;
                    thin_window.late += reveal || hide;
                    thin_window.steady += steady;
                    thin_window.steady_late += steady && (reveal || hide);
                }
            }
            if ((reveal || hide) && mode == 2) {
                uint64_t &last = thin ? entry.thin_last : entry.late_last;
                uint32_t &run = thin ? entry.thin_run : entry.late_run;
                run = last + 1 == frame ? run + 1 : 1;
                last = frame;
                if (thin && window_id)
                    thin_window.longest = (std::max)(thin_window.longest, run);
                const auto note_run = [&](LongestRun &r, uint32_t run) {
                    if (run > r.frames) {
                        r.frames = run;
                        r.frame = frame;
                        r.self = reinterpret_cast<uintptr_t>(self);
                        r.kind = kind;
                        asker_name(r.self, kind, r.name);
                    }
                };
                note_run(thin ? place_thin : place_longest, run);
                note_run(thin ? thin_longest : longest, run);
                ks.thin_late += thin;
            }
            if ((reveal || hide) && mode == 2 && !thin)   // thin glow tests are counted, not named
                asker_line(reveal ? "late-reveal" : "late-hide", kind, reinterpret_cast<uintptr_t>(self), rect, z, age, before,
                    reference, samples_apart(*ctx.earlier, ctx.now));
            ++ks.late;
            ks.late_reveal += reveal;
            ks.late_hide += hide;
            ks.late_value += before && reference && before != reference;
            auto &cell = joint_stats[kind][angle_bin][move_bin];
            ++cell.tests;
            cell.reveal += reveal;
            cell.hide += hide;
            for (auto *bins : {&angle_stats[kind], &move_stats[kind]}) {
                const unsigned bin = bins == &angle_stats[kind] ? angle_bin : move_bin;
                ++bins->tests[bin];
                bins->reveal[bin] += reveal;
                bins->hide[bin] += hide;
            }
        }
        if (ctx.served) {   // audit with answer-ours: the game counted the earlier result
            ++ks.served;
            ++ks.age[(std::min)(age, max_age)];
            if (oc) ++oc->served;
            ++ours_given;
            ours_given_differs += !before != !now;
        }
        Copy &c = entry.copies[frame % 4];
        c.frame = frame;
        c.usable = true;
        c.made = thin ? 2 : 1;
        c.texels = ctx.now;
    }
    if (mode == 2 && !watch_names.empty() && kind <= Door) {
        char name[32];
        if (entry.watched < 0) {
            asker_name(reinterpret_cast<uintptr_t>(self), kind, name);
            entry.watched = 0;
            for (const auto &w : watch_names)
                if (std::strstr(name, w.c_str()))
                    entry.watched = 1;
        }
        if (entry.watched > 0) {
            asker_name(reinterpret_cast<uintptr_t>(self), kind, name);
            float r4[4]{}, e8[8]{}, depth;
            copy_guarded(r4, reinterpret_cast<uintptr_t>(rect), sizeof r4);
            std::memcpy(&depth, &z, 4);
            uint32_t entity = 0;
            const uintptr_t actor = reinterpret_cast<uintptr_t>(self) - (kind == Character ? 0x8F0 : 0x88C);
            if (copy_guarded(&entity, actor + 0x70, 4) && entity)
                copy_guarded(e8, entity + 4, sizeof e8);
            log("native: visibility watch frame=%llu dt_us=%.0f caller=%s name=%s rect=[%.2f %.2f %.2f %.2f] depth=%.6f now=%d"
                " used=%u earlier=%d usable=%u served=%u gate=%u ours=%u original_tests=%u phase=%u age=%llu counter=%d"
                " slot=%d camera=[%.4f %.4f %.4f] entity=[%.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f]", frame, frame_us,
                kind_names[kind], name, r4[0], r4[1], r4[2], r4[3], depth, ctx.have_now ? int(count(ctx.now)) : -1, answer,
                usable ? int(before) : -1, unsigned(usable), unsigned(ctx.served), unsigned(gate_patched),
                unsigned(answer_ours), unsigned(original_now), unsigned(phase && usable), age,
                hooks.counter_object ? game_counter() : -1,
                kind == Character ? read<int32_t>(reinterpret_cast<uintptr_t>(self) + frame_slot_offset) : -1,
                last_camera.position[0],
                last_camera.position[1], last_camera.position[2], e8[0], e8[1], e8[2], e8[3], e8[4], e8[5], e8[6], e8[7]);
        }
    }
    if (answer) {
        ++ks.visible;
        if (oc) ++oc->visible;
    }
    return answer;
}

// Every frame: a short jump from the `cmp` after the frame-of-four `jz` to the test block (client_discovery.hpp); the
// game's two bytes there (39 AE, matched by the discovery) are put back when it ends.
bool set_gate(bool every_frame) {
    if (!hooks.character_gate || gate_patched == every_frame)
        return gate_patched == every_frame;
    const uint8_t jump[2] = {0xeb, uint8_t(hooks.character_test - (hooks.character_gate + 2))}, game_bytes[2] = {0x39, 0xae};
    const uint8_t *want = every_frame ? jump : game_bytes, *have = every_frame ? game_bytes : jump;
    if (memcmp(reinterpret_cast<const void *>(hooks.character_gate), have, 2) || !game::write_code(hooks.character_gate, want, 2))
        return false;
    gate_patched = every_frame;
    if (mode == 2)
        log("native: visibility cadence frame=%llu characters tested %s", static_cast<unsigned long long>(frame),
            every_frame ? "every frame" : "every 4th frame (the game's own)");
    return true;
}

void release_gpu() {
    if (readback && copies)
        readback->Unmap(0, nullptr);
    copies = nullptr;
    if (readback) {
        if (owner) renderer_of(owner).release_later(readback.Detach());
        else readback.Reset();
    }
}
void set_gate_logged(bool every_frame) {
    if (!set_gate(every_frame))
        log("native: visibility cadence switch to %s failed", every_frame ? "every frame" : "every 4th frame");
}

// The four start values (minimum x, y; maximum x, y) as the game has them and as an empty box. Runs on the game's
// thread (device creation, a frame's first test), never while the box producer runs.
bool set_true_box(bool on) {
    constexpr uint32_t values[2][4] = {{0x447A0000, 0x447A0000, 0xC47A0000, 0xC47A0000},
                                       {0x7F7FFFFF, 0x7F7FFFFF, 0xFF7FFFFF, 0xFF7FFFFF}};
    if (!hooks.box_start[0])
        return false;
    if (on == true_box_on)
        return true;
    for (unsigned k = 0; k < 4; ++k)
        if (read<uint32_t>(hooks.box_start[k]) != values[!on][k])
            return false;
    for (unsigned k = 0; k < 4; ++k)
        if (!game::write_code(hooks.box_start[k], &values[on][k], 4))
            return false;
    true_box_on = on;
    log("native: visibility character box frame=%lld starts %s", static_cast<long long>(frame),
        on ? "empty (native.visibility_true_box)" : "at the game's 1000 / -1000");
    return true;
}
void set_true_box_logged(bool on) {
    if (!set_true_box(on))
        log("native: visibility character box switch to %s failed", on ? "empty" : "the game's start values");
}
}

// The game's readback of its 16 x 16 result during a test (Image::readback, before its wait). The result is copied for
// a later frame; when the asker has a usable earlier result (answer mode), that is put into the picture's CPU copy and
// the wait is skipped: the game then counts the earlier result.
bool visibility_readback_begin(Device *device, Image &image, unsigned s) {
    if (visual_read && device == visual_owner)
        return visual_read(visual_context, image, s);
    if (!active || device != owner || !result_picture(image, s))
        return false;
    active->readback = true;
    if (current && current->tests.size() < slot_capacity) {
        Renderer &r = renderer_of(device);
        r.ensure_open();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        const D3D12_RESOURCE_DESC desc = image.res->GetDesc();
        r.dev->GetCopyableFootprints(&desc, s, 1, 0, &fp, nullptr, nullptr, nullptr);
        fp.Offset = (UINT64(current - slots.data()) * slot_capacity + current->tests.size()) * copy_stride;
        if (fp.Footprint.RowPitch == 256 && fp.Footprint.Width == 16 && fp.Footprint.Height == 16) {
            r.transition(image.res, image.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_TEXTURE_COPY_LOCATION from{}, to{};
            from.pResource = image.res;
            from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            from.SubresourceIndex = s;
            to.pResource = readback.Get();
            to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            to.PlacedFootprint = fp;
            r.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            current->tests.push_back({active->key, 0, false});
            active->copied = true;
        }
    } else if (current) {
        full_frames += current->tests.size() == slot_capacity;
    }
    if (mode == 1 && active->usable && active->copied) {
        serve(image, s, *active->earlier);
        active->served = true;
        return true;
    }
    return false;
}

// After the game's waited readback: its result this frame (the audit's reference), and in audit mode with
// answer-ours.flag the earlier result put in its place.
void visibility_readback_end(Device *device, Image &image, unsigned s) {
    if (!active || device != owner || !result_picture(image, s))
        return;
    std::memcpy(active->now.data(), image.shadow[s].data(), texel_bytes);
    active->have_now = true;
    if (active->copied && current && !current->tests.empty()) {
        current->tests.back().waited = count(active->now);
        current->tests.back().has_waited = true;
    }
    if (mode == 2 && answer_ours && active->usable) {
        serve(image, s, *active->earlier);
        active->served = true;
    }
}

bool install_screen_visibility(Device *device, unsigned next, bool every_frame) {
    if (owner || (next != 1 && next != 2) || sizeof(void *) != 4)
        return false;
    const auto text = ClientText::loaded(reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll")));
    if (!text.start)
        return false;
    module_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"));
    if (const auto *reason = discover_screen_visibility(text, hooks)) {
        log("native: visibility answering discovery: %s unresolved", reason);
        return false;
    }
    owner = device;
    if (!create_gpu(renderer_of(device))) {
        release_gpu();
        owner = nullptr;
        return false;
    }
    if (!game::install(detour, hooks.query, reinterpret_cast<void *>(&test))) {
        release_gpu();
        owner = nullptr;
        return false;
    }
    stock = reinterpret_cast<Query>(detour.trampoline);
    mode = next;
    for (auto &s : slots)
        s = Slot{};
    entries.clear();
    current = nullptr;
    active = nullptr;
    frame = UINT64_MAX;
    others = {};
    for (unsigned k = 0; k < Kinds; ++k) {
        stats[k] = {};
        angle_stats[k] = move_stats[k] = {};
        for (auto &row : joint_stats[k])
            for (auto &c : row)
                c = {};
    }
    have_camera = false;
    have_counter = false;
    forced_seen = counter_one = counter_other = 0;
    window_id = 0;
    window_written = {};
    place_longest = longest = place_thin = thin_longest = {};
    same_view_from = 0;
    frame_still = false;
    frame_thin_game = frame_thin_ours = 0;
    thin_window = {};
    place_max = run_max = {};
    frame_glows = frame_thin = frame_waits = 0;
    glow_waits = unsigned((std::clamp)(cfg_int("native.visibility_glow_waits", 0), 0, 2));
    first_waits = cfg_int("native.visibility_waits", 0) != 0;
    every_frame_wanted = every_frame;
    every_4th = false;
    watch_names.clear();
#ifdef XI12_SCENE_DEBUG   // (the watch by characters' names: the inspection build only)
    if (next == 2)
        for (std::string list = cfg("native.visibility_watch", ""), item; !list.empty() || !item.empty();) {
            const auto comma = list.find(',');
            item = list.substr(0, comma);
            list = comma == std::string::npos ? std::string() : list.substr(comma + 1);
            if (!item.empty())
                watch_names.push_back(item);
            item.clear();
        }
#endif
    if (!watch_names.empty())
        log("native: visibility watch on %zu name(s), first '%s'", watch_names.size(), watch_names[0].c_str());
    if (every_frame && !set_gate(true))
        log("native: visibility answering: the character test cadence was not matched; characters keep their frame of four");
    true_box_wanted = cfg_int("native.visibility_true_box", 1) != 0;
    if (true_box_wanted && !hooks.box_start[0])
        log("native: visibility character box start values not matched; the game's 1000 / -1000 stay");
    else if (true_box_wanted)
        set_true_box_logged(true);
    log("native: visibility answering hooks query=%p character=%p door=%p glow=%p cadence=%p counter=%p+0x%X mode=%p+0x%X"
        " box=%p", reinterpret_cast<void *>(hooks.query), reinterpret_cast<void *>(hooks.character_call),
        reinterpret_cast<void *>(hooks.door_call), reinterpret_cast<void *>(hooks.glow_call),
        reinterpret_cast<void *>(hooks.character_gate), reinterpret_cast<void *>(hooks.counter_object),
        unsigned(hooks.counter_offset), reinterpret_cast<void *>(hooks.mode_object), unsigned(hooks.mode_offset),
        reinterpret_cast<void *>(hooks.box_start[0]));
    return true;
}

void remove_screen_visibility(Device *device) {
    if (!owner || owner != device)
        return;
    if (mode == 2) {
        end_window();
        end_place();
        log_longest("place-run", places, place_longest);
        log_longest("place-run-thin", places, place_thin);
        log_longest("run-longest", 0, longest);
        log_longest("run-longest-thin", 0, thin_longest);
    }
    log("native: visibility answering per-frame most glows=%u thin=%u waits=%u (glow_waits=%u)", run_max.glows,
        run_max.thin, run_max.waits, glow_waits);
    log_stats("final");
    set_gate(false);
    set_true_box(false);
    mode = 0;
    game::remove(detour);   // if another hook sits on top, ours stays as a pass-through (mode 0)
    release_gpu();
    for (auto &s : slots)
        s = Slot{};
    entries.clear();
    current = nullptr;
    owner = nullptr;
}

void screen_visibility_jump(uint64_t from_frame) {
    if (from_frame > jump_frame) jump_frame = from_frame;
}
void screen_visibility_log(const char *when) {
    if (owner) log_stats(when);
}
void screen_visibility_frame_end(Device *device) {
    if (owner != device || !current)
        return;
    if (!current->tests.empty())
        current->fence = renderer_of(device).pending_value();
    current->resolved = true;
    current = nullptr;
}

void visual_visibility_readback(Device *device, VisualVisibilityReadback read, void *context) {
    visual_owner = device; visual_read = read; visual_context = context;
}
}
