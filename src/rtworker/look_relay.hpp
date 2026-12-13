#pragma once
// No shared fences, for Wine and Proton: there a D3D12 fence cannot be opened from another process (Wine's
// vkImportSemaphoreWin32HandleKHR logs "d3d12 fence from other process" and the helper dies in an access violation:
// GitHub KraturLabs/XIris#8). The idea is VanaCore's (github.com/CatsAndBoats/VanaCore, GPL-3.0), whose DLSS helper
// hands its frames over the same way there. Each side keeps its own fences, unshared, and this thread carries their
// values across through the control block: our outgoing fences' completed values are written there and the other
// side's event set; the other side's values are signalled on our incoming fences from the CPU. The queues' waits and
// signals stay as they are.
#include "look_protocol.hpp"
#include <d3d12.h>
#include <initializer_list>
#include <thread>

namespace xi12::look {
// Wanted: XIRIS_HELPER_FENCES=cpu or =gpu decides; otherwise only under Wine (its ntdll exports wine_get_version).
inline bool cpu_fences_wanted() {
    wchar_t v[8]{};
    const DWORD n = GetEnvironmentVariableW(L"XIRIS_HELPER_FENCES", v, 8);
    if (n && n < 8 && !_wcsicmp(v, L"cpu"))
        return true;
    if (n && n < 8 && !_wcsicmp(v, L"gpu"))
        return false;
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version");
}

struct RelayFence {
    ID3D12Fence *fence;
    volatile LONG64 *value;
};

class FenceRelay {
  public:
    FenceRelay() = default;
    FenceRelay(const FenceRelay &) = delete;
    FenceRelay &operator=(const FenceRelay &) = delete;
    ~FenceRelay() { stop(); }
    // `out`: our fences (two at most) whose progress goes across, then `tell` is set; `in`: the other side's values (two at
    // most), read whenever `heard` is set, each signalled on its fence once above it. The caller keeps the fences, the
    // values and both events alive until stop(). False when the thread cannot be made.
    bool start(std::initializer_list<RelayFence> out, std::initializer_list<RelayFence> in, HANDLE tell, HANDLE heard) {
        stop();
        n_out_ = n_in_ = 0;
        for (const RelayFence &f : out)
            if (n_out_ < 2)
                out_[n_out_++] = f;
        for (const RelayFence &f : in)
            if (n_in_ < 2)
                in_[n_in_++] = f;
        tell_ = tell;
        heard_ = heard;
        stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        for (unsigned i = 0; i < n_out_; ++i)
            reached_[i] = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!stop_ || (n_out_ && !reached_[0]) || (n_out_ > 1 && !reached_[1])) {
            stop();
            return false;
        }
        try {
            thread_ = std::thread([this] { run(); });
        } catch (...) {
            stop();
            return false;
        }
        return true;
    }
    void stop() {
        if (thread_.joinable()) {
            SetEvent(stop_);
            thread_.join();
        }
        for (HANDLE *h : {&stop_, &reached_[0], &reached_[1]})
            if (*h) {
                CloseHandle(*h);
                *h = nullptr;
            }
    }

  private:
    void run() {
        uint64_t sent[2]{}, armed[2]{};
        for (;;) {
            bool told = false;
            for (unsigned i = 0; i < n_out_; ++i) {
                const uint64_t v = out_[i].fence->GetCompletedValue();
                if (v != sent[i]) {
                    write64(*out_[i].value, v);
                    sent[i] = v;
                    told = true;
                }
                if (v != UINT64_MAX && armed[i] != v + 1) {   // (UINT64_MAX: a lost device, nothing more to come)
                    out_[i].fence->SetEventOnCompletion(v + 1, reached_[i]);
                    armed[i] = v + 1;
                }
            }
            if (told)
                SetEvent(tell_);
            for (unsigned i = 0; i < n_in_; ++i) {
                const uint64_t v = read64(*in_[i].value);
                if (v > in_[i].fence->GetCompletedValue())
                    in_[i].fence->Signal(v);
            }
            HANDLE waits[4] = {stop_, heard_, reached_[0], reached_[1]};
            const DWORD woke = WaitForMultipleObjects(2 + n_out_, waits, FALSE, INFINITE);
            if (woke == WAIT_OBJECT_0 || woke == WAIT_FAILED)
                return;   // (stopped; or broken, and the renderer's stall rescue ends the link within a second)
        }
    }
    RelayFence out_[2]{}, in_[2]{};
    unsigned n_out_ = 0, n_in_ = 0;
    HANDLE tell_ = nullptr, heard_ = nullptr, stop_ = nullptr, reached_[2]{};
    std::thread thread_;
};
}
