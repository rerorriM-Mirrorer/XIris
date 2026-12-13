#include "look_link.hpp"
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace xi12 {
void log(const char *fmt, ...);   // the renderer's log (src/front); the offline test brings its own
}

namespace xi12::native {
namespace {
// First-use driver compilation can take as long as opening a new set of pictures. The game can still draw while either is pending.
constexpr ULONGLONG kSetupTimeoutMs = 60000;
// The helper's clocks (its start, new pictures, the stall): milliseconds the PC was awake. GetTickCount64 counts a sleep,
// so a hand-off owed as the PC went to sleep ended the helper at once on waking, and the lighting was off for a minute.
ULONGLONG awake_ms() {
    ULONGLONG t;   // (100 ns steps, without sleep or hibernation)
    QueryUnbiasedInterruptTime(&t);
    return t / 10000;
}

// (`slices`: an array of that many; `clear`: a render target's own clear value, its fast clear.)
HRESULT make_shared(ID3D12Device *dev, DXGI_FORMAT format, UINT width, UINT height, D3D12_RESOURCE_FLAGS flags,
                    const wchar_t *name, Microsoft::WRL::ComPtr<ID3D12Resource> &out, HANDLE &handle, UINT16 slices = 1,
                    const float *clear = nullptr) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = slices;
    desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Flags = flags;
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_CLEAR_VALUE value{format, {}};
    if (clear)
        std::memcpy(value.Color, clear, sizeof value.Color);
    HRESULT hr = dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON, clear ? &value : nullptr,
                                              IID_PPV_ARGS(&out));
    if (SUCCEEDED(hr))
        hr = dev->CreateSharedHandle(out.Get(), nullptr, GENERIC_ALL, name, &handle);
    return hr;
}
void close(HANDLE &h) {
    if (h)
        CloseHandle(h);
    h = nullptr;
}
}

bool LookLink::start(ID3D12Device *dev, ID3D12Fence *own, const std::wstring &exe, unsigned debug, const std::wstring &nvidia_folder,
                     uint32_t test_version) {
    if (state_ != Off)
        return state_ == Starting || state_ == Ready;
    other_version_ = missing_ = false;
    dev_ = dev;
    own_ = own;
    static LONG serial = 0;
    const LONG link = InterlockedIncrement(&serial);
    swprintf_s(name_, L"Local\\XI12-LOOK-%lu-%ld-%llu", GetCurrentProcessId(), link, GetTickCount64());
    HRESULT hr = S_OK;
    const char *step = "the control block";
    mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(look::Control), name_);
    if (mapping_)
        control_ = static_cast<look::Control *>(MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(look::Control)));
    if (!control_)
        hr = HRESULT_FROM_WIN32(GetLastError());
    wchar_t name[128];
    if (SUCCEEDED(hr)) {
        std::memset(control_, 0, sizeof *control_);
        const LUID luid = dev->GetAdapterLuid();
        control_->magic_value = look::magic;
        control_->version_value = test_version ? test_version : look::version;
        control_->size_value = sizeof(look::Control);
        control_->owner_pid = GetCurrentProcessId();
        control_->adapter_low = luid.LowPart;
        control_->adapter_high = luid.HighPart;
        control_->debug = debug;
        control_->link_serial = uint64_t(link);
        // The scene for the sun's rays, beside it: the renderer's RtAssets fills it, the helper serves it.
        step = "the scene ring";
        look::object_name(name, name_, L"scene");
        // A new section is zero-filled, so the ring (about 12 MB) is not cleared here: that would make every page of it
        // resident in the game's process. A name already in use is refused rather than trusted to be zero.
        scene_mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(rt::Control), name);
        const bool reused = scene_mapping_ && GetLastError() == ERROR_ALREADY_EXISTS;
        if (scene_mapping_ && !reused)
            scene_ = static_cast<rt::Control *>(MapViewOfFile(scene_mapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(rt::Control)));
        if (!scene_)
            hr = HRESULT_FROM_WIN32(reused ? ERROR_ALREADY_EXISTS : GetLastError());
        else {
            scene_->magic_value = rt::magic;
            scene_->version_value = rt::version;
            scene_->owner_pid = GetCurrentProcessId();
            InterlockedExchange64(&scene_->scene_epoch, -1);
        }
    }
    if (SUCCEEDED(hr)) {
        step = "the wake event";
        look::object_name(name, name_, L"wake");
        wake_ = CreateEventW(nullptr, FALSE, FALSE, name);
        if (!wake_)
            hr = HRESULT_FROM_WIN32(GetLastError());
    }
    if (SUCCEEDED(hr)) {
        step = "the fences";
        // Under Wine none is shared: our own three, their values carried across by the relay (look_relay.hpp).
        cpu_fences_ = look::cpu_fences_wanted();
        const D3D12_FENCE_FLAGS flags = cpu_fences_ ? D3D12_FENCE_FLAG_NONE : D3D12_FENCE_FLAG_SHARED;
        const struct { Microsoft::WRL::ComPtr<ID3D12Fence> &fence; HANDLE &handle; const wchar_t *kind; } fences[] = {
            {inputs_, inputs_handle_, L"inputs"}, {done_, done_handle_, L"done"}, {between_, between_handle_, L"fgdone"}};
        for (const auto &f : fences) {
            if (SUCCEEDED(hr))
                hr = dev->CreateFence(0, flags, IID_PPV_ARGS(&f.fence));
            if (SUCCEEDED(hr) && !cpu_fences_) {
                look::object_name(name, name_, f.kind);
                hr = dev->CreateSharedHandle(f.fence.Get(), nullptr, GENERIC_ALL, name, &f.handle);
            }
        }
        if (SUCCEEDED(hr) && cpu_fences_) {
            step = "the fences' relay";
            look::object_name(name, name_, L"tohelper");
            to_helper_ = CreateEventW(nullptr, FALSE, FALSE, name);
            look::object_name(name, name_, L"togame");
            to_game_ = to_helper_ ? CreateEventW(nullptr, FALSE, FALSE, name) : nullptr;
            control_->cpu_fences = 1;
            if (!to_game_)
                hr = HRESULT_FROM_WIN32(GetLastError());
            else if (!relay_.start({{inputs_.Get(), &control_->relay_inputs}},
                                   {{done_.Get(), &control_->relay_done}, {between_.Get(), &control_->relay_between}}, to_helper_, to_game_))
                hr = E_OUTOFMEMORY;
            else
                log("native: look helper: no shared fences (%s): frames are handed over through the processor",
                    GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") ? "Wine" : "XIRIS_HELPER_FENCES=cpu");
        }
    }
    if (SUCCEEDED(hr)) {
        // Frame generation's "do not show the made frame" (NVIDIA's OutputDisableInterpolation), a byte per hand-off's
        // evaluate. Without it (no memory) the made frames are shown as they come.
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = look::fg_skip_bytes;
        desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
        HRESULT made = dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                    IID_PPV_ARGS(&fg_skip_));
        if (SUCCEEDED(made)) {
            look::object_name(name, name_, L"fgskip");
            made = dev->CreateSharedHandle(fg_skip_.Get(), nullptr, GENERIC_ALL, name, &fg_skip_handle_);
        }
        if (FAILED(made)) {
            log("native: look helper: frame generation's skip flag could not be made (0x%08X); made frames shown as they come", unsigned(made));
            fg_skip_.Reset();
        }
    }
    bounce_tried_ = false;
    if (SUCCEEDED(hr) && (light_early_ & look::EarlyBounce))
        make_bounce();   // (bounce light at the helper's start; else when it is first wanted)
    if (SUCCEEDED(hr)) {
        step = "the job object";
        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job_ || !SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof limits))
            hr = HRESULT_FROM_WIN32(GetLastError());
    }
    if (SUCCEEDED(hr)) {
        step = "the process";
        std::wstring command = L"\"" + exe + L"\" \"" + name_ + L"\"";
        std::wstring folder = nvidia_folder;   // a trailing backslash would escape the closing quote
        while (!folder.empty() && (folder.back() == L'\\' || folder.back() == L'/'))
            folder.pop_back();
        if (!folder.empty())
            command += L" \"" + folder + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        PROCESS_INFORMATION process{};
        // The helper's alone: copied into its environment, then cleared (no later child of the game inherits it).
        SetEnvironmentVariableW(L"XI12_LOOK_TIMES", times_ ? L"1" : nullptr);
        SetEnvironmentVariableW(L"XI12_FSR_FG", fsr_framegen_.empty() ? nullptr : fsr_framegen_.c_str());
        SetEnvironmentVariableW(L"XI12_NGX_EARLY", nvidia_early_ ? L"1" : nullptr);
        wchar_t parts[12];
        swprintf_s(parts, L"%u", light_early_);
        SetEnvironmentVariableW(L"XI12_LIGHT_EARLY", parts);
        const BOOL created = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                            nullptr, nullptr, &startup, &process);
        const DWORD error = GetLastError();
        SetEnvironmentVariableW(L"XI12_LOOK_TIMES", nullptr);
        SetEnvironmentVariableW(L"XI12_FSR_FG", nullptr);
        SetEnvironmentVariableW(L"XI12_NGX_EARLY", nullptr);
        SetEnvironmentVariableW(L"XI12_LIGHT_EARLY", nullptr);
        if (!created) {
            hr = HRESULT_FROM_WIN32(error);
            missing_ = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
        } else {
            process_ = process.hProcess;
            pid_ = process.dwProcessId;
            if (!AssignProcessToJobObject(job_, process_) || ResumeThread(process.hThread) == DWORD(-1)) {
                hr = HRESULT_FROM_WIN32(GetLastError());
                TerminateProcess(process_, 1);
            }
            CloseHandle(process.hThread);
        }
    }
    if (FAILED(hr)) {
        state_ = Starting;   // fail() latches from any live state
        if (missing_)
            log("native: look helper: %ls is not there", exe.c_str());
        fail("could not start it (%s: 0x%08X)%s", step, unsigned(hr), missing_ ? ": xiris-helper.exe is not in the xiris folder beside d3d8.dll" : "");
        return false;
    }
    state_ = Starting;
    why_ = "starting";
    started_ = awake_ms();
    log("native: look helper starting pid=%lu", pid_);
    return true;
}

bool LookLink::make_bounce() {
    if (bounce_light_ && bounce_reach_)
        return true;
    if (bounce_tried_ || !dev_ || !control_)
        return false;
    // Without them (no memory) the link works on, and bounce light is reported unavailable.
    bounce_tried_ = true;
    wchar_t name[128];
    look::object_name(name, name_, L"bouncelight");
    HRESULT made = make_shared(dev_, DXGI_FORMAT_R16G16B16A16_FLOAT, look::bounce_light_width, look::bounce_light_height,
                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, name, bounce_light_, bounce_handles_[0]);
    if (SUCCEEDED(made)) {
        look::object_name(name, name_, L"bouncereach");
        made = make_shared(dev_, DXGI_FORMAT_R16G16_FLOAT, look::bounce_reach_width, look::bounce_reach_height,
                           D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, name, bounce_reach_, bounce_handles_[1]);
    }
    if (FAILED(made)) {
        log("native: look helper: bounce light's pictures could not be made (0x%08X)", unsigned(made));
        drop_bounce();
        return false;
    }
    return true;
}

void LookLink::drop_bounce() {
    for (HANDLE &h : bounce_handles_)
        close(h);
    bounce_light_.Reset();
    bounce_reach_.Reset();
}

void LookLink::poll() {
    if (state_ == Starting) {
        const LONG s = InterlockedCompareExchange(&control_->state, 0, 0);
        DWORD code = 0;
        if (s == look::Ready) {
            state_ = Ready;
            why_ = "in use";
            log("native: look helper ready pid=%lu (debug layer %ld)", pid_,
                InterlockedCompareExchange(&control_->debug_active, 0, 0));
        } else if (s == look::Failed) {
            fail("the helper could not start (0x%08X)", unsigned(InterlockedCompareExchange(&control_->error, 0, 0)));
        } else if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
            GetExitCodeProcess(process_, &code);
            other_version_ = code == look::exit_other_version;
            fail("the helper ended at start (exit code %lu%s)", code, other_version_ ?
                 ": xiris-helper.exe and d3d8.dll are from different XIris versions; copy both from one download" :
                 code == look::exit_dll_missing ? ": one of its graphics DLLs could not be loaded; xiris-helper.log names it" :
                 ": the last \"start:\" line in xiris-helper.log names the step it stopped in");
        } else if (awake_ms() - started_ >= kSetupTimeoutMs) {
            fail("no Ready from the helper within 60 seconds");
        }
    } else if (state_ == Ready || record_) {
        check(own_->GetCompletedValue());
    }
    if (cpu_fences_ && scene_)   // shapes' uploads go by it (rt::AssetSlot::ready_after)
        InterlockedExchange64(&scene_->owner_done, LONG64(own_->GetCompletedValue()));
    if (control_) {
        const LONG errors = InterlockedCompareExchange(&control_->debug_errors, 0, 0);
        if (errors != logged_errors_) {
            logged_errors_ = errors;
            log("native: look helper debug layer: %ld errors (xiris-helper.log)", errors);
        }
    }
}

// Our queue may be (or come to be) held by a hand-off. A done value past the last hand-off counts too: it is what an
// ending helper leaves (check fails the link on it at the next slice), and a late signal from that helper could still
// lower it below a queued wait.
bool LookLink::outstanding(uint64_t own_done) const {
    if (record_)
        return true;
    if (state_ != Ready || !queued_ || own_done >= after_)
        return false;
    const uint64_t done = done_->GetCompletedValue(), between = between_->GetCompletedValue();
    return (std::min)(done, between) < queued_ || (std::max)(done, between) > last_n_;
}

// Both answers raised to H where they are below it (our queue's waits on either are released).
bool LookLink::raise() {
    bool raised = false;
    for (ID3D12Fence *f : {done_.Get(), between_.Get()})
        if (f && f->GetCompletedValue() < queued_) {
            f->Signal(queued_);
            raised = true;
        }
    return raised;
}

void LookLink::wait_between(ID3D12CommandQueue *queue, uint64_t n, uint64_t after) {
    if (!between_ || !n)
        return;
    queue->Wait(between_.Get(), n);
    if (after > after_)
        after_ = after;
}

void LookLink::check(uint64_t own_done) {
    if (record_) {
        // A dying process's late GPU signal can lower the done fence: keep it at H until our queue is past the Wait.
        raise();
        if (own_done >= after_)
            record_ = false;
        return;
    }
    if (state_ != Ready)
        return;
    DWORD code = 0;
    if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
        GetExitCodeProcess(process_, &code);
        fail("the helper ended (exit code %lu)", code);
        return;
    }
    if (InterlockedCompareExchange(&control_->state, 0, 0) != look::Ready) {
        fail("the helper reported a failure (0x%08X)", unsigned(InterlockedCompareExchange(&control_->error, 0, 0)));
        return;
    }
    // (the later of the two answers: Signal(between, n) follows Signal(done, n) on the helper's queue)
    const uint64_t done = (std::min)(done_->GetCompletedValue(), between_->GetCompletedValue());
    if (const uint64_t past = (std::max)(done_->GetCompletedValue(), between_->GetCompletedValue()); past > last_n_) {
        const uint64_t done = past;
        // A helper that ends releases the shared fence to its maximum before its process object is signalled
        // (seen offline); UINT64_MAX is also what a lost device of ours reads.
        if (WaitForSingleObject(process_, 200) == WAIT_OBJECT_0) {
            GetExitCodeProcess(process_, &code);
            fail("the helper ended (exit code %lu)", code);
        } else {
            fail("its done fence is past the last hand-off (%llu of %llu)", static_cast<unsigned long long>(done),
                 static_cast<unsigned long long>(last_n_));
        }
        return;
    }
    // New pictures, and DLSS's feature with them, are opened on the helper's CPU with no hand-off
    // owed; a helper stuck there (in NVIDIA's DLL, say) is ended after a minute without progress (each new generation
    // restarts the clock, so a window being dragged never counts), and a new try can start another.
    if (const uint64_t published = look::read64(control_->published); published != look::read64(control_->acknowledged)) {
        const ULONGLONG now = awake_ms();
        if (opening_ != published) {
            opening_ = published;
            opening_since_ = now;
        } else if (now - opening_since_ >= kSetupTimeoutMs) {
            fail("the helper did not open new pictures within a minute (generation %llu)", static_cast<unsigned long long>(published));
            return;
        }
    }
    // The stall clock counts only work the helper owes: inputs given, no answer yet. It resets whenever done moves.
    if (inputs_->GetCompletedValue() > done) {
        const ULONGLONG now = awake_ms();
        if (!stall_since_ || done != stall_done_) {
            stall_since_ = now;
            stall_done_ = done;
        } else if (now - stall_since_ >= 1000) {
            fail("no answer from the helper for a second (hand-off %llu)", static_cast<unsigned long long>(done + 1));
        }
    } else {
        stall_since_ = 0;
    }
}

void LookLink::fail(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(why_text_, sizeof why_text_, fmt, args);
    va_end(args);
    why_ = why_text_;
    const bool queued = queued_ && done_;
    // End the helper first, then release our queue: the job's close ends the process; a bounded wait lets its GPU
    // work wind down before we signal done ourselves.
    if (job_) {
        TerminateJobObject(job_, 1);
        close(job_);
    }
    if (process_)
        WaitForSingleObject(process_, 2000);
    relay_.stop();   // (no late value from the helper may lower what raise() sets)
    const char *release = "nothing was waiting";
    if (queued) {
        release = raise() ? "the wait released here" : "the wait was already released";
        record_ = own_ ? own_->GetCompletedValue() < after_ : false;
    }
    state_ = Dead;
    log("native: look helper stopped: %s (pid %lu, hand-off %llu, %s); the plain resize until %s",
        why_text_, pid_, static_cast<unsigned long long>(last_n_), release, other_version_ ? "the game restarts" : "`/look helper on`");
}

void LookLink::wait(LookLink *link, ID3D12Fence *own, HANDLE event, uint64_t value) {
    for (;;) {
        const uint64_t done = own->GetCompletedValue();
        if (done >= value)
            return;
        DWORD slice = INFINITE;
        if (link && link->state_ != Off) {
            link->check(done);
            if (link->outstanding(done))
                slice = 50;
        }
        own->SetEventOnCompletion(value, event);
        WaitForSingleObject(event, slice);
    }
}

// One view's set of a generation's shared textures, named "<mapping>-g<n>-<prefix><kind>" (prefix "" for the flat view or
// the left eye, "r-" for the right eye), its eight names into `handles`.
static HRESULT make_set(ID3D12Device *dev, const wchar_t *mapping, const look::Generation &g, const wchar_t *prefix,
                        LookLink::Textures &t, HANDLE (&handles)[8]) {
    wchar_t name[128];
    std::wstring kind;
    const auto named = [&](const wchar_t *k) { kind = std::wstring(prefix) + k; look::object_name(name, mapping, kind.c_str(), g.number); };
    named(L"colour");
    HRESULT hr = make_shared(dev, DXGI_FORMAT(g.colour_format), g.render_width, g.render_height, D3D12_RESOURCE_FLAG_NONE,
                             name, t.colour, handles[0]);
    // Motion and depth: render targets too, the motion passes (flat's and VR's eyes') drawing them in place (LookMotion::size).
    if (SUCCEEDED(hr)) {
        named(L"motion");
        hr = make_shared(dev, DXGI_FORMAT_R16G16_FLOAT, g.render_width, g.render_height, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, name,
                         t.motion, handles[1]);
    }
    if (SUCCEEDED(hr)) {
        named(L"depth");
        hr = make_shared(dev, DXGI_FORMAT_R32_FLOAT, g.render_width, g.render_height, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, name,
                         t.depth, handles[2]);
    }
    if (SUCCEEDED(hr)) {
        named(L"result");
        hr = make_shared(dev, DXGI_FORMAT(g.result_format), g.result_width, g.result_height,
                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, name, t.result, handles[3]);
    }
    // The sun pass's inputs, at the picture's size, our scenery's targets in place (version 29): the sun term, our
    // scenery's depth, and its surface (our own sun light's exact point and true face; made with the others, so switching
    // our own light needs no new generation). One texture of a slice per view each, with the first set's names (VR: the
    // game's draws into both eyes write both slices at once); the right eye's set takes the same.
    if (SUCCEEDED(hr) && g.sun && !*prefix) {
        const UINT16 slices = UINT16(g.views == 2 ? 2 : 1);
        const D3D12_RESOURCE_FLAGS target = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        const float zero[4]{}, nowhere[4]{2, 0, 0, 0};   // (LookSunTargets::begin's clears)
        named(L"sunterm");
        hr = make_shared(dev, DXGI_FORMAT_R8G8B8A8_UNORM, g.render_width, g.render_height, target, name, t.sun_term, handles[4], slices, zero);
        if (SUCCEEDED(hr)) {
            named(L"sundepth");
            hr = make_shared(dev, DXGI_FORMAT_R32_FLOAT, g.render_width, g.render_height, target, name, t.sun_depth, handles[5], slices,
                             nowhere);
        }
        if (SUCCEEDED(hr)) {
            named(L"sunsurface");
            hr = make_shared(dev, DXGI_FORMAT_R32G32_UINT, g.render_width, g.render_height, target, name, t.sun_surface, handles[6], slices);
        }
        if (SUCCEEDED(hr)) {   // ... and the lamp surface (lamps and torches as our own lights), made with the others
            named(L"sunlamps");
            hr = make_shared(dev, DXGI_FORMAT_R32G32_UINT, g.render_width, g.render_height, target, name, t.sun_lamps, handles[7], slices);
        }
    }
    return hr;
}

bool LookLink::publish(const look::Generation &in, Textures &out) {
    if (state_ != Starting && state_ != Ready)
        return false;
    static uint64_t counter = 0;   // process-wide, so a new link never reuses a number
    look::Generation g = in;
    g.number = ++counter;
    Textures t;
    t.generation = g.number;
    HANDLE (&handles)[18] = texture_handles_[g.number & 1];
    for (HANDLE &h : handles)
        close(h);
    HRESULT hr = make_set(dev_, name_, g, L"", t, reinterpret_cast<HANDLE (&)[8]>(handles[0]));
    if (SUCCEEDED(hr) && g.views == 2) {   // VR: the right eye's set
        t.right = std::make_shared<Textures>();
        t.right->generation = g.number;
        hr = make_set(dev_, name_, g, L"r-", *t.right, reinterpret_cast<HANDLE (&)[8]>(handles[8]));
        t.right->sun_term = t.sun_term, t.right->sun_depth = t.sun_depth, t.right->sun_surface = t.sun_surface;   // (their slice 1)
        t.right->sun_lamps = t.sun_lamps;
    }
    // (Flat: handles 8 to 11. VR: 12 to 14, which the right eye's set leaves free: it has no sun pictures of its own; 16 and 17.)
    const bool vr = g.views == 2;
    wchar_t name[128];
    if (SUCCEEDED(hr)) {   // the effects mask (VR: each eye's, "r-effects" the right's)
        look::object_name(name, name_, L"effects", g.number);
        hr = make_shared(dev_, DXGI_FORMAT_R8_UNORM, g.render_width, g.render_height, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, name,
                         t.effects, handles[vr ? 16 : 8]);
        if (SUCCEEDED(hr) && vr) {
            look::object_name(name, name_, L"r-effects", g.number);
            hr = make_shared(dev_, DXGI_FORMAT_R8_UNORM, g.render_width, g.render_height, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, name,
                             t.right->effects, handles[17]);
        }
    }
    // The picture before effects (version 34; VR, version 39: each eye's; the effects mask is made from it too).
    // (a render target: a glowing body of ours drawn after the copy goes into it too, Device::draw_body_glow)
    if (SUCCEEDED(hr)) {
        look::object_name(name, name_, L"before", g.number);
        hr = make_shared(dev_, DXGI_FORMAT(g.colour_format), g.render_width, g.render_height, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, name,
                         t.before, handles[vr ? 12 : 9]);
        if (SUCCEEDED(hr) && vr) {
            look::object_name(name, name_, L"r-before", g.number);
            hr = make_shared(dev_, DXGI_FORMAT(g.colour_format), g.render_width, g.render_height, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                             name, t.right->before, handles[13]);
        }
    }
    // Each pixel's own colour as layered; without it the lamp surface's. A slice per view, as the sun pictures (VR,
    // version 39: our scenery draws each eye into its slice), the right eye's set holding the same texture.
    if (SUCCEEDED(hr) && g.sun) {
        look::object_name(name, name_, L"paint", g.number);
        if (FAILED(make_shared(dev_, DXGI_FORMAT_R8G8B8A8_UNORM, g.render_width, g.render_height, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                               name, t.paint, handles[vr ? 14 : 10], UINT16(vr ? 2 : 1))))
            t.paint.Reset();
        if (vr) t.right->paint = t.paint;
    }
    // The game's sky round the eye (version 51), with the paint; handle 15, free in both kinds of generation.
    if (SUCCEEDED(hr) && g.sun) {
        look::object_name(name, name_, L"sky", g.number);
        if (FAILED(make_shared(dev_, DXGI_FORMAT(g.colour_format), look::sky_face, look::sky_face, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                               name, t.sky, handles[15], 6)))
            t.sky.Reset();
        if (vr) t.right->sky = t.sky;
    }
    // Frame generation's made frame (version 40, flat, when asked): as the result is; without the memory, none.
    if (SUCCEEDED(hr) && !vr && (g.before & look::GenerationBetween)) {
        look::object_name(name, name_, L"between", g.number);
        if (FAILED(make_shared(dev_, DXGI_FORMAT(look::between_format(g)), g.result_width, g.result_height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                               name, t.between, handles[11])))
            t.between.Reset();
        // ... and at 3x and 4x the others (handles 12 and 13, free in a flat generation); as many as could be made.
        const unsigned more = (g.before & look::GenerationBetweenMore) >> look::GenerationBetweenShift;
        for (unsigned i = 0; t.between && i < more && i < look::max_between - 1; ++i) {
            look::object_name(name, name_, i ? L"between3" : L"between2", g.number);
            if (FAILED(make_shared(dev_, DXGI_FORMAT(look::between_format(g)), g.result_width, g.result_height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                   name, t.between_more[i], handles[12 + i]))) {
                t.between_more[i].Reset();
                break;
            }
        }
    }
    const unsigned made = t.between_count();
    g.before = (g.before & ~(1u | look::GenerationBetween | look::GenerationBetweenMore)) | (t.before ? 1u : 0u) |
        (made ? look::GenerationBetween | ((made - 1) << look::GenerationBetweenShift) : 0u);   // (the caller's other bits kept)
    if (FAILED(hr)) {
        for (HANDLE &h : handles)
            close(h);
        fail("could not make the shared pictures (0x%08X)", unsigned(hr));
        return false;
    }
    InterlockedIncrement(&control_->generation_sequence);
    control_->generation = g;
    InterlockedIncrement(&control_->generation_sequence);
    look::write64(control_->published, g.number);
    SetEvent(wake_);
    out = t;
    return true;
}

bool LookLink::usable(uint64_t generation, const char *&why) {
    if (state_ == Ready)
        check(own_->GetCompletedValue());
    if (state_ != Ready) {
        why = state_ == Starting ? "starting" : state_ == Dead ? "stopped after a failure" : "off";
        return false;
    }
    if (!generation || look::read64(control_->acknowledged) != generation) {
        why = "the helper is opening new pictures";
        return false;
    }
    why = "in use";
    return true;
}

bool LookLink::hand_off(ID3D12CommandQueue *queue, look::Slot &slot, uint64_t after) {
    if (state_ != Ready || WaitForSingleObject(process_, 0) != WAIT_TIMEOUT)
        return false;
    const uint64_t n = last_n_ + 1;
    slot.n = n;
    look::Slot &s = control_->slots[n % look::slot_count];
    constexpr size_t body = offsetof(look::Slot, mode);
    // Up to the last body in use (the helper reads none past `bodies`).
    const size_t used = offsetof(look::Slot, body) + size_t(slot.bodies < look::max_bodies ? slot.bodies : look::max_bodies) * sizeof(look::Body);
    InterlockedIncrement(&s.sequence);   // odd: being written
    std::memcpy(reinterpret_cast<char *>(&s) + body, reinterpret_cast<const char *>(&slot) + body, used - body);
    InterlockedIncrement(&s.sequence);
    look::write64(control_->written, n);
    if (FAILED(queue->Signal(inputs_.Get(), n)))
        return false;
    queued_ = n;
    after_ = after;
    queue->Wait(done_.Get(), n);
    last_n_ = n;
    SetEvent(wake_);
    return true;
}

bool LookLink::opened(uint64_t generation) const {
    return state_ == Ready && generation && look::read64(control_->acknowledged) == generation;
}

void LookLink::sr_status(long &state, unsigned &result) const {
    state = control_ ? InterlockedCompareExchange(&control_->sr_state, 0, 0) : look::PartOff;
    result = control_ ? unsigned(InterlockedCompareExchange(&control_->sr_result, 0, 0)) : 0;
}

void LookLink::between_status(long &state, unsigned &result) const {
    state = control_ ? InterlockedCompareExchange(&control_->between_state, 0, 0) : look::PartOff;
    result = control_ ? unsigned(InterlockedCompareExchange(&control_->between_result, 0, 0)) : 0;
}

void LookLink::nr_status(long &state, unsigned &result) const {
    state = control_ ? InterlockedCompareExchange(&control_->nr_state, 0, 0) : look::PartOff;
    result = control_ ? unsigned(InterlockedCompareExchange(&control_->nr_result, 0, 0)) : 0;
}

void LookLink::traced_status(long &state, unsigned &result) const {
    state = control_ ? InterlockedCompareExchange(&control_->traced_state, 0, 0) : look::PartOff;
    result = control_ ? unsigned(InterlockedCompareExchange(&control_->traced_result, 0, 0)) : 0;
}

void LookLink::sun_status(long &state, unsigned &result, unsigned &casters, unsigned &assets) const {
    state = control_ ? InterlockedCompareExchange(&control_->sun_state, 0, 0) : look::PartOff;
    result = control_ ? unsigned(InterlockedCompareExchange(&control_->sun_result, 0, 0)) : 0;
    casters = control_ ? unsigned(InterlockedCompareExchange(&control_->sun_casters, 0, 0)) : 0;
    assets = control_ ? unsigned(InterlockedCompareExchange(&control_->sun_assets, 0, 0)) : 0;
}

void LookLink::bounce_status(long &state, unsigned &result) const {
    state = control_ ? InterlockedCompareExchange(&control_->bounce_state, 0, 0) : look::PartOff;
    result = control_ ? unsigned(InterlockedCompareExchange(&control_->bounce_result, 0, 0)) : 0;
}

uint32_t LookLink::bounce_ready() const {
    return control_ ? uint32_t(InterlockedCompareExchange(&control_->bounce_ready, 0, 0)) : 0;
}

bool LookLink::lamps_ready() const {
    return control_ && InterlockedCompareExchange(&control_->lamp_state, 0, 0) == look::PartReady;
}

void LookLink::sun_rays(uint64_t &passes, uint64_t &rays, uint64_t &candidates) const {
    passes = control_ ? look::read64(control_->sun_passes) : 0;   // first: the counts read after it cover these passes
    rays = control_ ? look::read64(control_->sun_rays) : 0;
    candidates = control_ ? look::read64(control_->sun_candidates) : 0;
}

void LookLink::sun_classes(uint64_t &passes, uint64_t (&pixels)[look::sun_classes]) const {
    passes = control_ ? look::read64(control_->sun_view_passes) : 0;   // first, as sun_rays
    for (uint32_t k = 0; k < look::sun_classes; ++k)
        pixels[k] = control_ ? look::read64(control_->sun_class[k]) : 0;
}

void LookLink::sun_turned(uint64_t &passes, uint64_t &shadowed, uint64_t &partial, uint64_t &partial_shadowed) const {
    passes = control_ ? look::read64(control_->sun_turned_passes) : 0;   // first, as sun_rays
    shadowed = control_ ? look::read64(control_->sun_turned_shadowed) : 0;
    partial = control_ ? look::read64(control_->sun_partial) : 0;
    partial_shadowed = control_ ? look::read64(control_->sun_partial_shadowed) : 0;
}

void LookLink::body_stats(uint64_t &builds, double &total_ms, double &max_ms, uint64_t &rays, unsigned &bodies,
                          unsigned &triangles) const {
    builds = control_ ? look::read64(control_->body_builds) : 0;   // first: the times read after it cover these builds
    const double frequency = control_ ? double(look::read64(control_->gpu_frequency)) : 0;
    total_ms = frequency > 0 ? double(look::read64(control_->body_build_ticks)) * 1000.0 / frequency : 0;
    max_ms = frequency > 0 ? double(look::read64(control_->body_build_ticks_max)) * 1000.0 / frequency : 0;
    rays = control_ ? look::read64(control_->sun_body_rays) : 0;
    bodies = control_ ? unsigned(InterlockedCompareExchange(&control_->body_count, 0, 0)) : 0;
    triangles = control_ ? unsigned(InterlockedCompareExchange(&control_->body_triangles, 0, 0)) : 0;
}

void LookLink::job_stats(uint64_t &count, double &mean_ms, double &max_ms) const {
    count = 0;
    mean_ms = max_ms = 0;
    if (!control_)
        return;
    count = look::read64(control_->job_count);
    const double frequency = double(look::read64(control_->gpu_frequency));
    if (!count || frequency <= 0)
        return;
    mean_ms = double(look::read64(control_->job_ticks)) * 1000.0 / frequency / double(count);
    max_ms = double(look::read64(control_->job_ticks_max)) * 1000.0 / frequency;
}

void LookLink::test_hold(bool hold) {
    if (control_)
        InterlockedExchange(&control_->test_hold, hold ? 1 : 0);
}

void LookLink::stop(DWORD wait_ms) {
    if (state_ == Off)
        return;
    if (state_ != Dead && control_ && process_ && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT) {
        InterlockedExchange(&control_->stop, 1);
        SetEvent(wake_);
        DWORD code = STILL_ACTIVE;
        if (WaitForSingleObject(process_, wait_ms) == WAIT_OBJECT_0)
            GetExitCodeProcess(process_, &code);
        uint64_t jobs;
        double mean, max;
        job_stats(jobs, mean, max);
        if (code == STILL_ACTIVE && !wait_ms)
            log("native: look helper let go pid=%lu, not waited for (%llu jobs)", pid_, static_cast<unsigned long long>(jobs));
        else
            log("native: look helper stopped pid=%lu code=%lu, %llu jobs (GPU %.3f ms mean, %.3f max), debug errors %ld", pid_,
                code, static_cast<unsigned long long>(jobs), mean, max, InterlockedCompareExchange(&control_->debug_errors, 0, 0));
    }
    release();
}

bool LookLink::rearm() {
    if (state_ == Off)
        return true;
    if (state_ != Dead)
        return false;
    if (record_)
        check(own_->GetCompletedValue());
    if (record_)
        return false;
    release();
    return true;
}

void LookLink::release() {
    if (job_) {
        TerminateJobObject(job_, 1);
        close(job_);
    }
    relay_.stop();
    if (queued_)
        raise();   // nothing may stay blocked on a fence we are about to let go
    close(process_);
    close(wake_);
    close(to_helper_);
    close(to_game_);
    cpu_fences_ = false;
    close(inputs_handle_);
    close(done_handle_);
    close(between_handle_);
    close(fg_skip_handle_);
    fg_skip_.Reset();   // (the renderer holds its own reference while its frames may read it)
    for (auto &generation : texture_handles_)
        for (HANDLE &h : generation)
            close(h);
    for (HANDLE &h : bounce_handles_)
        close(h);
    bounce_light_.Reset();   // (the renderer holds its own references while its frames may read them)
    bounce_reach_.Reset();
    if (control_)
        UnmapViewOfFile(control_);
    control_ = nullptr;
    close(mapping_);
    if (scene_)
        UnmapViewOfFile(scene_);
    scene_ = nullptr;
    close(scene_mapping_);
    inputs_.Reset();
    done_.Reset();
    between_.Reset();
    state_ = Off;
    why_ = "off";
    pid_ = 0;
    started_ = stall_since_ = opening_since_ = 0;
    last_n_ = queued_ = after_ = stall_done_ = opening_ = 0;
    logged_errors_ = 0;
    record_ = false;
}
}
