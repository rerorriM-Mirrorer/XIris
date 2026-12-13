#pragma once
// Frame generation's presenting. While frame generation shows its frames the screen belongs to a queue and a thread of its
// own: each real frame comes with the frames made before it, and the thread shows the made ones, then the real one, a
// share of the real interval apart, while the game is already drawing its next frame. (On the game's queue a present waits
// behind that next frame's work, so the frames reached the screen late and in pairs: VanaCore's finding.) The pictures are
// drawn on the game's queue; the thread copies each into the swap chain's buffer on its own queue just before its Present.
// Pacing: with n made frames, a step of 1 / (n + 1) of the interval: the first made frame no sooner than a step after
// the last real one, each next a step later, the real one a step after the last made one; the interval is the frame
// limit's (known, not guessed) or, when the game runs slower, the frames' own spacing. With vsync the screen spaces them
// (each Present waits its turn). A frame that arrives while the last is still being shown skips its made frames.
#include <d3d12.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

namespace xi12::native {
class Renderer;
class FramePresenter {
public:
    ~FramePresenter() { stop(); }
    // On: the swap chain made again on the presenter's queue (a swap chain presents on the queue it was made on), the thread
    // started. False: off (the swap chain stays, or is back, on the game's queue); why() says what failed.
    bool start(Renderer &r);
    // Off: the thread's frames shown and the thread stopped, the swap chain back on the game's queue. Nothing when off.
    void stop();
    bool running() const { return renderer_ != nullptr; }
    ID3D12CommandQueue *queue() const { return queue_; }   // the swap chain's while running
    // On vblanks even with the game's vsync off (a screen that does not refresh when a frame arrives: the made frames would
    // tear otherwise). The game's vsync on: on vblanks anyway.
    void set_vblank(bool on) { vblank_ = on; }
    bool vsync() const;   // the frames go out on vblanks (the game's vsync, or set_vblank)
    // The set of pictures this frame draws into (0 to kSlots - 1), once the GPU has copied what was shown from it kSlots frames
    // ago (a wait only while the screen is behind: vsync, or a slow GPU). Three sets: the game runs up to two frames ahead
    // of the GPU, and a frame is shown only once the GPU has drawn it (with two, the game waited on the screen each frame).
    static constexpr unsigned kSlots = 3;
    unsigned next();
    // This frame's pictures, in COPY_SOURCE once the game's queue is past `ready`: `count` made ones (0 to kMade, in order),
    // then `real`. `interval`: seconds between real frames as the limit holds them (0: none). `skip` (null: none): 8 bytes
    // read once the game's queue is past `ready`; any set: the made ones are not shown (NVIDIA's "do not show them").
    static constexpr unsigned kMade = 3;
    // HDR output with an HDR world: each picture's world (null: none), in PIXEL_SHADER_RESOURCE once the game's queue is
    // past `ready`, and the tint the game's copy put on the real frame's (the same for its made ones).
    struct Worlds { ID3D12Resource *made[kMade] = {}, *real = nullptr; float tint[3] = {1.f, 1.f, 1.f}; };
    void show(ID3D12Resource *const *made, unsigned count, ID3D12Resource *real, uint64_t ready, double interval,
              const volatile uint8_t *skip, const Worlds &worlds = {});
    const char *why() const { return why_; }
    // Since start: frames shown, made frames shown, made frames skipped (the screen behind), made frames withheld (NVIDIA's
    // word), presents that failed.
    uint64_t shown() const { return shown_; }
    uint64_t made_shown() const { return made_shown_; }
    uint64_t skipped() const { return skipped_; }
    uint64_t withheld() const { return withheld_; }
    uint64_t failed() const { return failed_; }

private:
    // `spacing`: the game's real frames' own spacing, smoothed, as the game hands them over (never the presenter's own).
    struct Job { ID3D12Resource *made[kMade] = {}, *real = nullptr; unsigned count = 0; uint64_t ready = 0; double interval = 0,
                 spacing = 0; unsigned slot = 0; const volatile uint8_t *skip = nullptr; Worlds worlds; };
    void run();
    // The thread: copy into the swap chain's buffer (HDR: draw it in through Renderer::to_screen with its view `view`, one
    // of views_, and its world's beside it when `tint`), then Present.
    bool present(ID3D12Resource *picture, unsigned view, const float *tint = nullptr);
    void until(LARGE_INTEGER when);          // the thread: a high-resolution timer, then a short spin
    void release();
    Renderer *renderer_ = nullptr;
    ID3D12CommandQueue *queue_ = nullptr;
    ID3D12Fence *fence_ = nullptr;           // our queue's: each copy signals the next value
    // One event for each thread that waits on fence_: the thread's (fence_event_) and the game's in next() (slot_event_).
    // (On one shared event a signal meant for one could wake the other; the one it was meant for then slept until another
    // signal came, or out its 100 ms.)
    HANDLE fence_event_ = nullptr, slot_event_ = nullptr, game_event_ = nullptr, timer_ = nullptr;
    static constexpr unsigned kLists = 4;
    ID3D12CommandAllocator *alloc_[kLists] = {};
    uint64_t alloc_value_[kLists] = {};
    ID3D12GraphicsCommandList *list_ = nullptr;
    // HDR output: each set's pictures' views (the made ones, then the real one: kMade + 1 a set), then as many for their
    // worlds (kWorlds on), written by show() once next() has seen the set's last use done; and the thread's own descriptor
    // for the swap chain's buffer. Made once, kept.
    static constexpr unsigned kWorlds = kSlots * (kMade + 1);
    ID3D12DescriptorHeap *views_ = nullptr;
    UINT view_size_ = 0, rtv_ = UINT_MAX;
    unsigned ring_ = 0;
    uint64_t value_ = 0;                     // the thread's last signal on fence_
    std::atomic<uint64_t> slot_value_[kSlots] = {};   // fence_'s value once each set's pictures are copied (0: free)
    unsigned next_slot_ = 0, current_ = 0;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable wake_;
    Job pending_[kSlots];
    unsigned queued_ = 0;
    bool stop_ = false;
    std::atomic<bool> vblank_{false};
    LARGE_INTEGER frequency_{}, last_real_{}, last_show_{}, last_made_{};
    double spacing_ = 0;                     // the game's real frames' spacing, smoothed (seconds; the game's thread)
    std::atomic<uint64_t> shown_{0}, made_shown_{0}, skipped_{0}, withheld_{0}, failed_{0};
    const char *why_ = "off";
};
}
