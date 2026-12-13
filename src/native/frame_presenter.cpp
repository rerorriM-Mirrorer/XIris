// Frame generation's presenting (frame_presenter.hpp).
#include "frame_presenter.hpp"
#include "native.hpp"
#include <algorithm>

namespace xi12::native {

bool FramePresenter::start(Renderer &r) {
    if (renderer_) return true;
    QueryPerformanceFrequency(&frequency_);
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
    bool made = SUCCEEDED(r.dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_))) &&
                SUCCEEDED(r.dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)));
    for (auto &a : alloc_)
        made = made && SUCCEEDED(r.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)));
    made = made && SUCCEEDED(r.dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc_[0], nullptr, IID_PPV_ARGS(&list_)));
    if (made) list_->Close();
    if (made && !views_) {
        const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2 * kWorlds, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        made = SUCCEEDED(r.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&views_)));
        view_size_ = r.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        rtv_ = r.rtv_cpu.alloc();
    }
    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    slot_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    game_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!made || !fence_event_ || !slot_event_ || !game_event_) {
        why_ = "its queue could not be made";
        release();
        return false;
    }
    if (!r.swap_onto(queue_)) {   // (back on the game's queue, or none: the device reports itself lost then)
        why_ = "the swap chain could not be made on its queue";
        release();
        return false;
    }
    renderer_ = &r;
    stop_ = false;
    queued_ = 0;
    value_ = 0;
    for (auto &v : alloc_value_) v = 0;
    for (auto &v : slot_value_) v = 0;
    next_slot_ = current_ = 0;
    spacing_ = 0;
    last_real_.QuadPart = last_show_.QuadPart = 0;
    shown_ = made_shown_ = skipped_ = withheld_ = failed_ = 0;
    thread_ = std::thread([this] { run(); });
    why_ = "on";
    return true;
}

void FramePresenter::stop() {
    if (!renderer_) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
    // Our queue idle (its last copies and presents done) before the swap chain moves back.
    queue_->Signal(fence_, ++value_);
    while (fence_->GetCompletedValue() < value_) {
        fence_->SetEventOnCompletion(value_, fence_event_);
        WaitForSingleObject(fence_event_, 100);
    }
    Renderer &r = *renderer_;
    renderer_ = nullptr;
    r.swap_onto(r.queue);
    release();
    why_ = "off";
}

void FramePresenter::release() {
    if (list_) list_->Release();
    for (auto &a : alloc_) { if (a) a->Release(); a = nullptr; }
    if (fence_) fence_->Release();
    if (queue_) queue_->Release();
    list_ = nullptr, fence_ = nullptr, queue_ = nullptr;
    for (HANDLE *h : {&fence_event_, &slot_event_, &game_event_, &timer_}) { if (*h) CloseHandle(*h); *h = nullptr; }
}

bool FramePresenter::vsync() const { return renderer_ && (renderer_->sync_interval != 0 || vblank_); }

unsigned FramePresenter::next() {
    const unsigned k = current_ = next_slot_;
    next_slot_ = (k + 1) % kSlots;
    {   // the set's last job taken by the thread (its copies recorded)
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait(lock, [&] { return slot_value_[k] != UINT64_MAX || !thread_.joinable(); });
    }
    const uint64_t v = slot_value_[k];   // ... and done on the GPU
    while (v != UINT64_MAX && fence_->GetCompletedValue() < v) {
        fence_->SetEventOnCompletion(v, slot_event_);
        WaitForSingleObject(slot_event_, 100);
    }
    return k;
}

void FramePresenter::show(ID3D12Resource *const *made, unsigned count, ID3D12Resource *real, uint64_t ready, double interval,
                          const volatile uint8_t *skip, const Worlds &worlds) {
    const unsigned k = current_;   // (the set next() gave out last)
    if (renderer_->hdr) {   // this set's views (next() saw its last use done)
        D3D12_CPU_DESCRIPTOR_HANDLE at = views_->GetCPUDescriptorHandleForHeapStart();
        at.ptr += SIZE_T(k) * (kMade + 1) * view_size_;
        for (unsigned i = 0; i <= kMade; ++i, at.ptr += view_size_) {
            if (ID3D12Resource *p = i == kMade ? real : i < count ? made[i] : nullptr) renderer_->dev->CreateShaderResourceView(p, nullptr, at);
            if (ID3D12Resource *w = i == kMade ? worlds.real : i < count ? worlds.made[i] : nullptr)
                renderer_->dev->CreateShaderResourceView(w, nullptr, {at.ptr + SIZE_T(kWorlds) * view_size_});
        }
    }
    // The game's own cadence, as it hands its frames over (the presenter's pace never feeds back into it: measured where
    // the presenter took them, a slow pair widened the spacing, which slowed the next pair, and the game with it).
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (last_show_.QuadPart) {
        const double dt = (std::min)(double(now.QuadPart - last_show_.QuadPart) / double(frequency_.QuadPart), 0.1);
        spacing_ = spacing_ > 0 ? 0.9 * spacing_ + 0.1 * dt : dt;
    }
    last_show_ = now;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        slot_value_[k] = UINT64_MAX;
        if (queued_ < kSlots) {
            Job &j = pending_[queued_++] = Job{};
            j.count = (std::min)(count, kMade);
            for (unsigned i = 0; i < j.count; ++i) j.made[i] = made[i];
            j.real = real, j.ready = ready, j.interval = interval, j.spacing = spacing_, j.slot = k, j.skip = skip, j.worlds = worlds;
        } else slot_value_[k] = 0;   // (cannot happen: next() waited for this set's last job)
    }
    wake_.notify_all();
}

void FramePresenter::until(LARGE_INTEGER when) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const LONGLONG left = when.QuadPart - now.QuadPart, spin = frequency_.QuadPart / 2000;   // the last 0.5 ms spun
    if (left <= 0) return;
    if (timer_ && left > spin) {
        LARGE_INTEGER due;
        due.QuadPart = -LONGLONG(double(left - spin) * 1e7 / double(frequency_.QuadPart));   // relative, 100 ns units
        if (SetWaitableTimerEx(timer_, &due, 0, nullptr, nullptr, nullptr, 0)) WaitForSingleObject(timer_, 1000);
    }
    do { YieldProcessor(); QueryPerformanceCounter(&now); } while (now.QuadPart < when.QuadPart);
}

bool FramePresenter::present(ID3D12Resource *picture, unsigned view, const float *tint) {
    Renderer &r = *renderer_;
    if (fence_->GetCompletedValue() == UINT64_MAX) { ++failed_; return false; }   // a lost device: nothing more sent to it (issue 87)
    ID3D12Resource *target = nullptr;
    if (!r.swap || FAILED(r.swap->GetBuffer(r.swap->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&target))) || !target) { ++failed_; return false; }
    const unsigned i = ring_++ % kLists;
    while (fence_->GetCompletedValue() < alloc_value_[i]) {
        fence_->SetEventOnCompletion(alloc_value_[i], fence_event_);
        WaitForSingleObject(fence_event_, 100);
    }
    alloc_[i]->Reset();
    list_->Reset(alloc_[i], nullptr);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    if (r.hdr) {   // (the picture back in COPY_SOURCE after, as the game's queue left it)
        b.Transition = {picture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
        list_->ResourceBarrier(1, &b);
        list_->SetDescriptorHeaps(1, &views_);
        D3D12_GPU_DESCRIPTOR_HANDLE at = views_->GetGPUDescriptorHandleForHeapStart();
        at.ptr += UINT64(view) * view_size_;
        const D3D12_GPU_DESCRIPTOR_HANDLE world{tint ? at.ptr + UINT64(kWorlds) * view_size_ : 0};
        r.to_screen(list_, target, r.rtv_cpu.at(rtv_), at, world, tint);
    } else {
        b.Transition = {target, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST};
        list_->ResourceBarrier(1, &b);
        list_->CopyResource(target, picture);   // (the picture in COPY_SOURCE, the game's queue done with it)
    }
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list_->ResourceBarrier(1, &b);
    list_->Close();
    ID3D12CommandList *lists[] = {list_};
    queue_->ExecuteCommandLists(1, lists);
    queue_->Signal(fence_, ++value_);
    alloc_value_[i] = value_;
    target->Release();
    const int interval = r.sync_interval ? r.sync_interval : vblank_ ? 1 : 0;
    const HRESULT hr = r.swap->Present(interval, interval == 0 && r.tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
    if (FAILED(hr)) ++failed_;
    return SUCCEEDED(hr);
}

void FramePresenter::run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    ID3D12Fence *game = renderer_->own_fence();
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [&] { return stop_ || queued_; });
            if (!queued_) break;   // stopped with nothing left to show
            j = pending_[0];
            for (unsigned i = 1; i < queued_; ++i) pending_[i - 1] = pending_[i];
            --queued_;
        }
        // The game's queue past the frame's work (in slices: a helper that stopped answering is rescued by the game
        // thread's own waits; a lost device reads as done).
        while (game->GetCompletedValue() < j.ready) {
            game->SetEventOnCompletion(j.ready, game_event_);
            WaitForSingleObject(game_event_, 50);
        }
        // NVIDIA's word for these made frames (read now: the game's queue copied it before `ready`).
        if (j.count && j.skip && (j.skip[0] || j.skip[4] || j.skip[5] || j.skip[6] || j.skip[7])) {
            withheld_ += j.count;
            j.count = 0;
        }
        // A step: 1 / (made + 1) of the real interval, the limit's while it holds the game, the game's own spacing when it
        // runs slower.
        const double step = (std::max)(j.interval, j.spacing) / double(j.count + 1);
        const LONGLONG step_ticks = LONGLONG(step * double(frequency_.QuadPart));
        const bool vsync = this->vsync();
        // Behind: the next frame is already drawn too. Its made frames would come late; show this real one at once.
        bool behind = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            behind = queued_ && game->GetCompletedValue() >= pending_[0].ready;
        }
        if (j.count && !behind) {
            for (unsigned i = 0; i < j.count; ++i) {
                if (!vsync && (i || last_real_.QuadPart)) {
                    LARGE_INTEGER at;
                    at.QuadPart = (i ? last_made_ : last_real_).QuadPart + step_ticks;
                    until(at);   // (the first no sooner than a step after the last real frame, each next a step after it)
                }
                QueryPerformanceCounter(&last_made_);
                present(j.made[i], j.slot * (kMade + 1) + i, j.worlds.made[i] ? j.worlds.tint : nullptr);
                ++made_shown_;
            }
            if (!vsync) {
                LARGE_INTEGER at;
                at.QuadPart = last_made_.QuadPart + step_ticks;
                until(at);
            }
        } else if (j.count)
            skipped_ += j.count;   // the next frame is already here: the real one at once
        present(j.real, j.slot * (kMade + 1) + kMade, j.worlds.real ? j.worlds.tint : nullptr);
        QueryPerformanceCounter(&last_real_);
        ++shown_;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            slot_value_[j.slot] = value_;   // (the real copy's signal; the made one's came before it)
        }
        wake_.notify_all();
    }
}
}
