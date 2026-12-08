#include "game_time.hpp"
#include "game_smooth.hpp"
#include "game.hpp"
#include "xi.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>

namespace xi12::native {
namespace {
// Your character's movement takes the frame's 60ths from +0x2C of what its `mov eax,[app]` loads; ours loads this block.
float g_move_block[12] = {1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f};
constexpr size_t kMoveTicks = 0x2C / sizeof(float);
constexpr size_t kTickLength = 33;   // the tick function's bytes; its padding follows
constexpr uint32_t kAppDivisor = 0x30;

// Where the game's calls of its tick functions land, for every caller and thread (through the jump in the padding after each
// function): the answer for this caller (game_smooth.cpp), with ecx and edx kept as the game's own leaves edx (ecx it
// overwrites anyway).
__declspec(naked) void tick_stub() {
    __asm {
        push ecx
        push edx
        push esi
        push dword ptr [esp + 12]   // the caller's return address
        call smooth_tick
        add esp, 8
        pop edx
        pop ecx
        ret
    }
}

// The call at `call` sent from `from` to `to`, only while it still calls `from`: its four bytes in one locked write (whole even
// where they cross a cache line), so a thread running the code takes the old call or the new, never half of each.
bool move_call(uintptr_t call, uintptr_t from, uintptr_t to) {
    const auto rel = reinterpret_cast<volatile LONG *>(call + 1);
    const auto was = LONG(from - (call + 5)), now = LONG(to - (call + 5));
    DWORD old;
    if (!VirtualProtect(reinterpret_cast<void *>(call + 1), 4, PAGE_EXECUTE_READWRITE, &old)) return false;
    const bool ok = InterlockedCompareExchange(rel, now, was) == was;
    VirtualProtect(reinterpret_cast<void *>(call + 1), 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void *>(call + 1), 4);
    return ok;
}
const char *other_frame_tool() {
    if (GetModuleHandleW(L"truefps.dll")) return "TrueFPS";
    if (GetModuleHandleW(L"framefix.dll")) return "FrameFix";
    return nullptr;
}
}

size_t tick_calls_move(ClientText text, const uintptr_t (&ticks)[2], uintptr_t answer) {
    const auto calls = tick_calls(text, ticks);
    uint8_t pad_bytes[2][5];
    bool ok = !calls.empty();
    for (int i = 0; i < 2; ++i) {
        const uintptr_t pad = ticks[i] + kTickLength;
        std::memcpy(pad_bytes[i], reinterpret_cast<const void *>(pad), 5);
        uint8_t jump[5] = {0xE9};
        const uint32_t to = uint32_t(answer - (pad + 5));
        std::memcpy(jump + 1, &to, 4);
        ok = ok && game::write_code(pad, jump, 5);
    }
    size_t moved = 0;
    for (; ok && moved < calls.size(); ++moved) {
        const uintptr_t tick = text.branch(calls[moved]);
        if (!move_call(calls[moved], tick, tick + kTickLength)) { ok = false; break; }
    }
    if (ok) return moved;
    while (moved--) {   // all or none (a call that failed stays as it was)
        const uintptr_t entry = text.branch(calls[moved]);
        move_call(calls[moved], entry, entry - kTickLength);
    }
    for (int i = 0; i < 2; ++i) game::write_code(ticks[i] + kTickLength, pad_bytes[i], 5);
    return 0;
}

bool GameTime::installed_ = false, GameTime::other_tool_ = false;
const char *GameTime::why_ = "not started";
unsigned GameTime::routines_ = 0;
GameClockSites GameTime::sites_{};
CutsceneSites GameTime::cutscene_{};
GameWaitSites GameTime::wait_sites_{};
EntityRanges GameTime::ranges_{};

void GameTime::init() {
    QueryPerformanceFrequency(&frequency_);
    QueryPerformanceCounter(&last_);
    if (!timer_) timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    started_ = true;
    static bool tried = false;   // once for the process
    if (tried) return;
    tried = true;
    if (const char *tool = other_frame_tool()) {
        why_ = tool[0] == 'T' ? "TrueFPS is loaded (XIris's timing replaces it)" : "FrameFix is loaded (XIris's timing replaces it)";
        log("native: frame rate: %s is loaded, so the game's timing stays as it has it (XIris's own is off)", tool); return;
    }
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"));
    const auto text = ClientText::loaded(base);
    if (const char *missing = discover_game_clock(text, sites_)) {
        why_ = "its clock was not found in this game build";
        log("native: frame rate: the game's timing stays as it has it (%s not found)", missing); return;
    }
    // Smooth motion's routines and their answers first: the tick functions answer through them from the moment they are ours.
    std::string left_out;
    unsigned present = 0;
    const unsigned in = smooth_install(text, sites_.app_slot, sites_.tick, present, left_out);
    // The tick functions answer through ours. The calls are found now, after smooth motion has taken the ones it answers itself.
    const size_t calls = tick_calls_move(text, sites_.tick, reinterpret_cast<uintptr_t>(&tick_stub));
    if (!calls) {
        why_ = "its tick functions could not be written";
        log("native: frame rate: the game's timing stays as it has it (its tick functions could not be written)"); return;
    }
    for (const uintptr_t tick : sites_.tick) smooth_tick_entry(tick, tick + kTickLength);
    // Your character's movement: `mov eax,[app]` (A1) becomes `mov eax,<our block>` (B8), the same five bytes.
    uint8_t move[5] = {0xB8};
    const auto block = uint32_t(reinterpret_cast<uintptr_t>(g_move_block));
    std::memcpy(move + 1, &block, 4);
    game::write_code(sites_.move, move, 5);
    if (const char *missing = discover_cutscene(text, cutscene_))
        log("native: frame rate: cutscenes play at their own speed only (%s not found)", missing);
    if (discover_entity_ranges(text, ranges_)) ranges_ = {};   // (then any index counts as a player's)
    std::string waits_missing;
    discover_game_waits(text, sites_.app_slot, wait_sites_, waits_missing);
    log("native: frame rate: the game's waits counted in frames kept to the clock: %u of 8%s%s", game_waits_found(wait_sites_),
        waits_missing.empty() ? "" : "; counted as the game has them: ", waits_missing.c_str());
    installed_ = true;
    why_ = nullptr;
    log("native: frame rate: XIris keeps the game's time (tick functions at RVA 0x%X and 0x%X, their %zu calls, movement at "
        "0x%X; %s); smooth motion: %u of the %u routines this client has%s%s", unsigned(sites_.tick[0] - base),
        unsigned(sites_.tick[1] - base), calls, unsigned(sites_.move - base),
        timer_ ? "high-resolution timer" : "no high-resolution timer: Sleep", in, present,
        left_out.empty() ? "" : "; left as the game has them: ", left_out.c_str());
    routines_ = present;
}

void GameTime::shutdown() {
    // (the patches stay until the game ends: the next device carries on with them)
    started_ = false;
    if (timer_) CloseHandle(timer_), timer_ = nullptr;
}

const char *GameTime::why() const { return installed_ && !other_tool_ ? nullptr : why_; }

float GameTime::tick_at(uintptr_t ret, uintptr_t stock) {
    return installed_ ? smooth_tick(ret, 0) : reinterpret_cast<float(__cdecl *)()>(stock)();
}

// A cutscene played faster: while the server has your character in an event (its status 4, at +0x16C of its entity, as
// Ashita's SDK names it) and the game's own local event flag is set, and not while one of the cutscene's choice menus has
// focus (TrueFPS's list: answering, items shown, the yes-no). In the world only.
double GameTime::cutscene_speed(uintptr_t entity, uint32_t setting, bool in_world) {
    const auto readable = [](uintptr_t a, size_t n) {
        MEMORY_BASIC_INFORMATION m;
        return a > 0x10000 && VirtualQuery(reinterpret_cast<const void *>(a), &m, sizeof m) && m.State == MEM_COMMIT &&
               !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && a + n <= uintptr_t(m.BaseAddress) + m.RegionSize;
    };
    bool event = false;
#ifdef XI12_SCENE_DEBUG
    {   // the inspection build: every change of what the cutscene check reads (the entity's three status words, the event flag)
        static uint32_t seen[6] = {~0u};
        uint32_t now[6] = {entity != 0, in_world, 0, 0, 0, cutscene_.event_flag ? *reinterpret_cast<const uint8_t *>(cutscene_.event_flag) : 0xFFu};
        if (readable(entity + 0x16C, 12)) std::memcpy(now + 2, reinterpret_cast<const void *>(entity + 0x16C), 12);
        if (std::memcmp(now, seen, sizeof now)) {
            std::memcpy(seen, now, sizeof now);
            log("native: cutscene probe: entity %u in world %u status server %u status %u status event %u event flag %u", now[0], now[1], now[2], now[3], now[4], now[5]);
        }
    }
#endif
    if (in_world && cutscene_.event_flag && readable(entity + 0x16C, 4)) {   // (told at any setting: the log's times are the check)
        const uint32_t status = *reinterpret_cast<const uint32_t *>(entity + 0x16C);
        event = status == 4 && *reinterpret_cast<const uint8_t *>(cutscene_.event_flag) != 0;
    }
    // An event that ended without being taken as a cutscene (the server's status comes a little after the flag): why, once.
    const bool flag = in_world && in_event();
    if (flag && !event) flag_status_ = !entity ? ~0u : readable(entity + 0x16C, 4) ? *reinterpret_cast<const uint32_t *>(entity + 0x16C) : ~1u;
    flag_cutscene_ = flag && (flag_cutscene_ || event);
    if (!flag && flag_seen_ && !flag_was_cutscene_)
        log("native: frame rate: an event ended that was not taken as a cutscene (%s)", flag_status_ == ~0u ? "your character not found"
            : flag_status_ == ~1u ? "your character not readable" : ("your character's server status " + std::to_string(flag_status_) + ", not 4").c_str());
    flag_was_cutscene_ = flag_cutscene_;
    flag_seen_ = flag;
    if (event != in_cutscene_) {
        in_cutscene_ = event;
        log("native: frame rate: cutscene %s", !event ? "ended" : setting > 1 ? ("started, played " + std::to_string((std::min)(setting, 6u)) + " times as fast").c_str() : "started, at its own speed");
    }
    if (!event || setting < 2) return 1;
    std::string menu;   // the focused window: [window+4]+0x46 holds its 16-character name, "menu    <name>"
    const uintptr_t window = cutscene_.menu_focus ? *reinterpret_cast<const uintptr_t *>(cutscene_.menu_focus) : 0;
    if (readable(window, 0x74) && *reinterpret_cast<const int32_t *>(window + 0x10) != 0xE && !*reinterpret_cast<const uint8_t *>(window + 0x70)) {
        const uintptr_t def = *reinterpret_cast<const uintptr_t *>(window + 4);
        char raw[16];
        if (readable(def + 0x46, sizeof raw) && (std::memcpy(raw, reinterpret_cast<const void *>(def + 0x46), sizeof raw), !std::memcmp(raw, "menu    ", 8)))
            for (int i = 8; i < 16 && raw[i] > ' ' && raw[i] < 0x7F; ++i) menu += char(tolower(raw[i]));
    }
    const bool paused = menu == "query" || menu == "evitem" || menu == "evitem01" || menu == "comyn";
    if ((paused ? menu : std::string()) != paused_menu_) {
        paused_menu_ = paused ? menu : std::string();
        if (paused) log("native: frame rate: cutscene at its own speed while the menu \"%s\" is open", menu.c_str());
    }
    return paused ? 1 : double((std::min)(setting, 6u));
}
unsigned GameTime::routines_on() { return smooth_routines_on(); }

void GameTime::wait(double per_second) {
    const auto interval = LONGLONG(double(frequency_.QuadPart) / per_second);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    LONGLONG next = deadline_ ? deadline_ + interval : now.QuadPart;
    if (now.QuadPart > next) next = now.QuadPart;   // a late frame: the cadence starts again from now (no short frame to catch up)
    const LONGLONG spin = frequency_.QuadPart / 2000;           // the last half millisecond spun
    while (now.QuadPart < next) {
        const LONGLONG left = next - now.QuadPart;
        if (left > spin * 3) {
            if (timer_) {
                LARGE_INTEGER due;
                due.QuadPart = -LONGLONG(double(left - spin * 2) * 1e7 / double(frequency_.QuadPart));
                if (SetWaitableTimerEx(timer_, &due, 0, nullptr, nullptr, nullptr, 0)) WaitForSingleObject(timer_, 100);
            } else Sleep(1);
        } else YieldProcessor();
        QueryPerformanceCounter(&now);
    }
    deadline_ = next;
}

void GameTime::frame(FrameLimit limit, HWND window, long player, uintptr_t entity, uint32_t cutscene) {
    if (!installed_ || !started_) return;
    const ULONGLONG ms = GetTickCount64();
    if (ms - tools_checked_ >= 1000) {
        tools_checked_ = ms;
        if (const char *tool = other_tool_ ? nullptr : other_frame_tool()) {
            other_tool_ = true;
            why_ = tool[0] == 'T' ? "TrueFPS was loaded after XIris and holds the frame rate (unload it)"
                                  : "FrameFix was loaded after XIris and holds the frame rate (unload it)";
            log("native: frame rate: %s was loaded after XIris's timing: its own frame limit holds from now (unload it: XIris's "
                "timing replaces it)", tool);
        }
        // The screen the window is on, as it is now (a move to another screen or a mode change is followed).
        MONITORINFOEXW monitor{};
        monitor.cbSize = sizeof monitor;
        DEVMODEW mode{};
        mode.dmSize = sizeof mode;
        uint32_t hz = 0;
        if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor) &&
            EnumDisplaySettingsW(monitor.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
            hz = mode.dmDisplayFrequency;
        if (hz != refresh_) {
            refresh_ = hz;
            log("native: frame rate: the screen runs at %u Hz", hz);
        }
    }
    limit.refresh = refresh_;
    limit.in_front = GetForegroundWindow() == window;
    const double rate = other_tool_ ? 0 : limit.per_second();
    interval_ = rate > 0 ? 1 / rate : 0;
    if (rate > 0) wait(rate); else deadline_ = 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const double seconds = double(now.QuadPart - last_.QuadPart) / double(frequency_.QuadPart);
    last_ = now;
    const double whole = step_.next(seconds, other_tool_ ? 1 : cutscene_speed(entity, cutscene, limit.in_world));
    smooth_frame(step_.smooth, whole, step_.carry_before, step_.real, !other_tool_, player);
    g_move_block[kMoveTicks] = float(smooth_move_real() ? step_.real : whole);   // (your own movement: never sped up)
    if (other_tool_) return;
    waits_.frame(wait_sites_, sites_.app_slot, seconds);
    // The game's own limit off (its divisor 0), unless another tool holds the rate now.
    const auto app = *reinterpret_cast<const uintptr_t *>(sites_.app_slot);
    if (!app) return;
    auto &divisor = *reinterpret_cast<int32_t *>(app + kAppDivisor);
    if (divisor == 0) return;
    if (divisor != divisor_seen_) {
        divisor_seen_ = divisor;
        log("native: frame rate: the game's own limit (divisor %d) set off; XIris holds the rate", divisor);
    }
    divisor = 0;
}
}
