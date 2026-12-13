#pragma once
// the renderer's side of the 64-bit look
// helper. It starts the helper (once, lazily), owns every shared object (the link's two fences, the wake event, each
// generation's textures), gates each frame's hand-off, queues the hand-off on the renderer's queue, and runs the
// renderer's one CPU wait so that a helper that dies or stalls with a wait queued can never hang the game: the helper is
// ended, the done fence is signalled from the CPU, and the link stays off until it is switched on again.
// It needs only a D3D12 device, queue and fence, so the offline test (tests/look-helper-test.cpp) runs the same code.
#include "../rtworker/look_protocol.hpp"
#include "../rtworker/look_relay.hpp"
#include "../rtworker/protocol.hpp"
#include <d3d12.h>
#include <wrl/client.h>
#include <memory>
#include <string>

namespace xi12::native {
class LookLink {
  public:
    enum State { Off, Starting, Ready, Dead };
    struct Textures {   // one generation's shared textures, all made in COMMON
        Microsoft::WRL::ComPtr<ID3D12Resource> colour, motion, depth, result;
        // The sun pass's inputs, when the generation asks: the term, our scenery's depth, its surface and its lamp surface,
        // render targets our scenery draws in place, a slice per view (the right eye's set holds the same textures).
        Microsoft::WRL::ComPtr<ID3D12Resource> sun_term, sun_depth, sun_surface, sun_lamps;
        // DLSS's effects mask (version 32), flat only: R8 at the picture's size, a render target; where the game's effects
        // changed the world picture this frame (Device::effects_mask_pass), handed to DLSS as its bias-current-colour mask.
        Microsoft::WRL::ComPtr<ID3D12Resource> effects;
        // Path tracing (version 34): the world picture as it was before the frame's first effect draw (the colour's format
        // and size). The effects mask is made against it, and the helper lays the effects over its own light. VR (version
        // 39): each eye's in its own set, only while path tracing is asked for.
        Microsoft::WRL::ComPtr<ID3D12Resource> before;
        // Path tracing, with the sun pass's inputs: each pixel's own colour as the picture layers it (RGBA8): our scenery
        // writes its own, and its ground layers and the game's sun-lit layers (papers on walls, dirt on stone) blend theirs
        // over it by their alpha, as their colours blend. The lamp surface cannot blend. A slice per view, as the sun
        // pictures (the right eye's set holds the same texture).
        Microsoft::WRL::ComPtr<ID3D12Resource> paint;
        // Path tracing, with the paint (version 51): the game's sky round the eye, six faces of look::sky_face pixels (a
        // cube's, D3D's order) in the colour's format, render targets: the sky draws the game makes each frame drawn again
        // into each (Device::sky_cube_draws). One for both views (the right eye's set holds the same texture).
        Microsoft::WRL::ComPtr<ID3D12Resource> sky;
        // Frame generation (version 40), flat, when the generation asks (Generation::before's bit 8): the helper's made
        // frame, the result's size and format, unordered access (null: none).
        Microsoft::WRL::ComPtr<ID3D12Resource> between;
        // ... at 3x and 4x the others (version 41: "between2", "between3"), as many as the generation asks and memory allows.
        Microsoft::WRL::ComPtr<ID3D12Resource> between_more[look::max_between - 1];
        unsigned between_count() const { return !between ? 0 : !between_more[0] ? 1 : !between_more[1] ? 2 : 3; }
        ID3D12Resource *made(unsigned i) const { return i ? between_more[i - 1].Get() : between.Get(); }
        uint64_t generation = 0;
        // VR (Generation::views 2): the right eye's set ("r-" names), the same sizes; null for one view.
        std::shared_ptr<Textures> right;
    };
    LookLink() = default;
    LookLink(const LookLink &) = delete;
    LookLink &operator=(const LookLink &) = delete;
    ~LookLink() { stop(); }

    // Starts the helper: the control block, the wake event, the link's fences, the process in a kill-on-close job.
    // `own`: the renderer's fence. False (one log line, the link latched off) when it cannot.
    // `nvidia_folder`: where NVIDIA's nvngx_dlss.dll is for DLSS (empty: beside the helper).
    // test_version: offline tests only (a wrong version on purpose).
    bool start(ID3D12Device *dev, ID3D12Fence *own, const std::wstring &exe, unsigned debug, const std::wstring &nvidia_folder = {},
               uint32_t test_version = 0);
    // The recorder (native.frame_times, once at the renderer's start): each helper starts with XI12_LOOK_TIMES=1, its
    // per-pass timestamps on (look-times.flag beside it writes look-times.csv, a row a hand-off by n).
    void times(bool on) { times_ = on; }
    // native.fsr_framegen (once at the renderer's start): each helper starts with XI12_FSR_FG set to it, the AMD frame
    // generation version to take (look_fsr.cpp); empty: AMD's loader picks.
    void fsr_framegen(const std::wstring &version) { fsr_framegen_ = version; }
    // The next helper starts NVIDIA's own part (NGX, about 2 s) as soon as it is ready, not when the first pictures ask
    // for DLSS (XI12_NGX_EARLY=1): for a helper started with the game, ahead of the look that will use it.
    void nvidia_early(bool on) { nvidia_early_ = on; }
    // The light's parts the next helper opens at its start (look::EarlySun, EarlyBounce, EarlyTraced; XI12_LIGHT_EARLY);
    // the rest at their first use. With EarlyBounce bounce light's two pictures are made with the link; else by
    // make_bounce, when it is first wanted.
    void light_early(uint32_t parts) { light_early_ = parts; }
    void poll();   // once a frame: Ready, Failed, an exit, startup timeout, the rescue checks
    // Teardown, after the renderer's wait_idle (nothing is queued behind the helper then). `wait_ms`: how long its own
    // goodbye is waited for before its job ends it (0: a helper nothing was ever handed to, let go without a wait).
    void stop(DWORD wait_ms = 1000);
    // After a failure: forget the old link (only once no queued wait refers to it), so start can try again. False
    // while the dead link's waits may still be queued.
    bool rearm();
    State state() const { return state_; }
    const char *why() const { return why_; }
    // Dead because the helper is another XIris version's (look::exit_other_version): every new try would be refused too.
    bool other_version() const { return other_version_; }
    // Dead because the helper's file is not where it was looked for (a new try works once it is copied there).
    bool missing() const { return missing_; }
    DWORD pid() const { return pid_; }
    HANDLE process() const { return process_; }

    // A new generation of shared textures (sizes and formats from `g`; its number is assigned here). The caller keeps
    // the old textures until its own GPU is done with them.
    bool publish(const look::Generation &g, Textures &out);
    // The gate, at the cut, with no CPU wait: alive, Ready, `generation` acknowledged, done not past the last hand-off.
    bool usable(uint64_t generation, const char *&why);
    // On the renderer's queue, right after the inputs' submission: writes the slot (its n is set here), then
    // Signal(inputs, n), Wait(done, n), and wakes the helper. `after`: the renderer's fence value of its next
    // submission, the first one behind the Wait. False (nothing queued) when the link died since the gate.
    bool hand_off(ID3D12CommandQueue *queue, look::Slot &slot, uint64_t after);
    // Frame generation's answer: Wait(between, n) on the renderer's queue, for what reads `between` or writes the next
    // inputs (the helper's evaluate reads motion, depth and `result` after done). `after` as hand_off's (the link's
    // rescue keeps both answers raised until the queue is past it).
    void wait_between(ID3D12CommandQueue *queue, uint64_t n, uint64_t after);
    // NVIDIA's "do not show the made frame" for each evaluate (look::fg_skip_bytes, a byte per evaluate of the job behind
    // wait_between; COMMON; null: not made). The renderer copies it once its queue waited for that answer.
    ID3D12Resource *fg_skip() const { return fg_skip_.Get(); }
    uint64_t handed() const { return last_n_; }
    uint64_t done_value() const { return done_ ? done_->GetCompletedValue() : 0; }
    // The renderer's one CPU wait on its own fence: a loop that re-reads the fence. While a hand-off is outstanding it
    // waits in 50 ms slices and rescues a helper that ended or has owed an answer for a second.
    static void wait(LookLink *link, ID3D12Fence *own, HANDLE event, uint64_t value);

    // The present throttle's target: two submissions back, plus the extra submission of each hand-off in the last two
    // frames (`extra`), so the CPU stays two frames ahead with the helper on or off. 0: nothing to wait for yet.
    static uint64_t throttle(uint64_t fence_value, uint64_t extra) { return fence_value > 2 + extra ? fence_value - 2 - extra : 0; }

    // The helper's own GPU time per job.
    void job_stats(uint64_t &count, double &mean_ms, double &max_ms) const;
    // The helper's DLSS: look::PartOff / PartReady / PartFailed / PartStalled, and NVIDIA's last result code.
    void sr_status(long &state, unsigned &result) const;
    // Its frame generation's: look::PartOff / PartReady / PartFailed / PartStalled, and NVIDIA's last result code.
    void between_status(long &state, unsigned &result) const;
    // Its DLSS 5's, the same way.
    void nr_status(long &state, unsigned &result) const;
    // Its path tracing's (look::PartOff until asked for, PartReady, PartFailed: today's light instead), and why.
    void traced_status(long &state, unsigned &result) const;
    // The frames between two NVIDIA allows on this card (0 until the helper first made frame generation).
    unsigned between_most() const { return control_ ? unsigned(InterlockedCompareExchange(&control_->between_most, 0, 0)) : 0; }
    // AMD's Ray Regeneration (path tracing's grain with FSR, where asked for): look::PartOff / PartReady / PartFailed.
    long regen_state() const { return control_ ? InterlockedCompareExchange(&control_->regen_state, 0, 0) : look::PartOff; }
    // The sun pass's (look::PartOff / PartReady / PartFailed and why), the casters in the helper's newest scene and its assets.
    unsigned sun_features() const { return control_ ? unsigned(control_->sun_features) : 0; }
    void sun_status(long &state, unsigned &result, unsigned &casters, unsigned &assets) const;
    // The sun passes the helper has counted so far, their rays and the alpha-tested candidates those rays met.
    void sun_rays(uint64_t &passes, uint64_t &rays, uint64_t &candidates) const;
    // the sun passes drawn in the check view so far, and their pixels by class (look::SunSkipped...).
    void sun_classes(uint64_t &passes, uint64_t (&pixels)[look::sun_classes]) const;
    // the sun passes traced with the turned faces' rule on so far, the faces turned from the light it shadowed,
    // the pixels facing the light by under 0.1 (at full weight near the camera) and of them those shadowed.
    void sun_turned(uint64_t &passes, uint64_t &shadowed, uint64_t &partial, uint64_t &partial_shadowed) const;
    // the helper's merged body builds so far, their GPU time in all and the longest (the bottom and top structures
    // together), the bodies' second rays, and the last build's bodies and triangles.
    void body_stats(uint64_t &builds, double &total_ms, double &max_ms, uint64_t &rays, unsigned &bodies, unsigned &triangles) const;
    // the helper could not open the bodies pool of `serial`, or bodies cannot cast there at all.
    bool bodies_refused(uint64_t serial) const {
        const uint64_t refused = control_ ? look::read64(control_->bodies_refused) : 0;
        return refused && (refused == serial || refused == look::bodies_refused_all);
    }
    // Bounce light: the light meters' two pictures (look_protocol.hpp), made with the link in COMMON, written by its
    // helper in each hand-off that asks (Slot::bounce) and read by the renderer's draws after it (null: not made); and the
    // helper's state for them (look::PartOff / PartReady / PartFailed and why).
    ID3D12Resource *bounce_light() const { return bounce_light_.Get(); }
    ID3D12Resource *bounce_reach() const { return bounce_reach_.Get(); }
    // Bounce light's two pictures made now, if they are not (once a link: after a failure, not again). True: they are
    // there, and a generation may then ask the helper to open bounce light (look::GenerationBounce).
    bool make_bounce();
    // ... let go (the helper could not open bounce light: it holds none of them then).
    void drop_bounce();
    // They were tried on this link and are not there (no memory, or let go after the helper's failure).
    bool bounce_unmade() const { return bounce_tried_ && !bounce_light_; }
    void bounce_status(long &state, unsigned &result) const;
    // The low 32 bits of the hand-off after which every light meter of the helper's zone is lit (0: not yet).
    uint32_t bounce_ready() const;
    // The helper's lamp program is made (lamps and torches as our own lights can be handed to it).
    bool lamps_ready() const;
    // The scene for the sun's rays: the scene ring (rt::Control), made with the link, served by this link's helper.
    rt::Control *scene() const { return scene_; }
    // No fence is shared with this link's helper (under Wine, look_relay.hpp): a shape's upload goes by our own fence's
    // value (rt::AssetSlot::ready_after), not a fence of its own.
    bool cpu_fences() const { return cpu_fences_; }
    uint64_t serial() const { return control_ ? control_->link_serial : 0; }   // unique per link (per helper)
    // The helper has opened this generation's pictures (and made DLSS for them): frames can be handed to it.
    bool acknowledged(uint64_t generation) const { return generation && control_ && look::read64(control_->acknowledged) == generation; }
    // The control mapping's name, which every shared object's name starts with (look::object_name); empty while off.
    const wchar_t *mapping() const { return control_ ? name_ : L""; }
    // The helper is Ready and has opened (and warmed up) this generation.
    bool opened(uint64_t generation) const;
    // Offline tests only: hold the helper's answers (true) or let them go (false).
    void test_hold(bool hold);

  private:
    bool outstanding(uint64_t own_done) const;
    bool raise();
    void check(uint64_t own_done);
    void fail(const char *fmt, ...);
    void release();
    ID3D12Device *dev_ = nullptr;
    ID3D12Fence *own_ = nullptr;
    State state_ = Off;
    bool other_version_ = false, missing_ = false;
    const char *why_ = "off";
    char why_text_[200]{};
    wchar_t name_[96]{};
    HANDLE mapping_ = nullptr, wake_ = nullptr, process_ = nullptr, job_ = nullptr;
    HANDLE inputs_handle_ = nullptr, done_handle_ = nullptr, between_handle_ = nullptr, fg_skip_handle_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Resource> fg_skip_;
    HANDLE texture_handles_[2][18]{};   // the latest two generations' names stay open for the helper (both eyes' in VR)
    Microsoft::WRL::ComPtr<ID3D12Resource> bounce_light_, bounce_reach_;
    HANDLE bounce_handles_[2]{};
    look::Control *control_ = nullptr;
    HANDLE scene_mapping_ = nullptr;
    rt::Control *scene_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Fence> inputs_, done_, between_;   // between: Signal(between, n) after the evaluate (or with done)
    bool cpu_fences_ = false;
    HANDLE to_helper_ = nullptr, to_game_ = nullptr;   // the relay's events (cpu_fences_)
    look::FenceRelay relay_;                           // (after the fences: stopped before they go)
    DWORD pid_ = 0;
    ULONGLONG started_ = 0, stall_since_ = 0, opening_since_ = 0;
    uint64_t opening_ = 0;         // a published generation not yet acknowledged, since opening_since_
    uint64_t last_n_ = 0;          // the last hand-off queued
    uint64_t queued_ = 0;          // H: the highest n behind a queued Wait(done, n)
    uint64_t after_ = 0;           // the renderer's fence value of its first submission behind that Wait
    uint64_t stall_done_ = 0;
    LONG logged_errors_ = 0;
    bool record_ = false;          // dead, with waits maybe still queued: re-assert done = H until own passes after_
    bool times_ = false;
    std::wstring fsr_framegen_;
    bool nvidia_early_ = false;
    uint32_t light_early_ = look::EarlyAll;   // (every part at the start, as before version 54, unless the renderer says)
    bool bounce_tried_ = false;               // make_bounce tried on this link
};
}
