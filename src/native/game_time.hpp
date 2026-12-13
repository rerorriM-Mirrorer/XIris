#pragma once
#include "client_discovery.hpp"
#include "game_clock.hpp"
#include "game_waits.hpp"
#include <windows.h>
#include <string>

namespace xi12::native {
// The game's calls of its two tick functions (`ticks`) sent to `answer`: a jump to it is written in the padding after each
// function, and every call of a function goes to that jump. The functions' own bytes stay as the game has them: other
// tools find them by their first bytes (Nameplate, TrueFPS). All or none: after a write that failed, everything is put
// back. Returns how many calls moved (0: none, nothing changed). Apart from GameTime so the offline test runs it on a
// saved copy of the game's code (tests/native-processor-test.cpp).
size_t tick_calls_move(ClientText text, const uintptr_t (&ticks)[2], uintptr_t answer);

// The game's clock, ours. The game counts each frame as at least a whole 60th of a second (its tick), so it runs fast above
// 60 frames a second and slow between 30 and 60. XIris answers the game's two tick functions itself (GameStep; smooth motion
// in game_smooth.cpp), sets the game's own frame limit off and holds the rate (FrameLimit). Found and patched once for the
// process at the first device, left in until the game ends. Left out (the game's own timing stays) when anything does not
// match, or when another frame-rate tool (TrueFPS, FrameFix) is loaded first; one loaded after keeps its own limit and
// XIris's steps aside.
class GameTime {
public:
    ~GameTime() { shutdown(); }
    void init();
    void shutdown();
    // At the end of Present: the wait for the frame limit, then the tick for the frame that starts now. `limit` without the
    // window's facts: whether it is in front and its screen's refresh are read here (the refresh once a second). `player`:
    // the local player's entity index (-1 not known) and `entity` its entity (0 not known); `cutscene`: how much faster
    // cutscenes play (1 normal, to 6). Smooth motion is always on (its routines whole 60ths only while another tool holds the
    // rate).
    void frame(FrameLimit limit, HWND window, long player, uintptr_t entity, uint32_t cutscene);
    // Why the game's own timing holds (for the panel), or nullptr while XIris's does.
    const char *why() const;
    // The interval the limit held the last frame to, seconds (0: no limit of ours): frame generation spaces its frames by it.
    double interval() const { return interval_; }
    // The routines given their own step now, and how many the client has (for the panel).
    static unsigned routines_on();
    static unsigned routines_present() { return routines_; }
    // The game's own event flag is set now (a talk, a cutscene: the game hands its control handle to the event's NPC).
    static bool in_event() { return cutscene_.event_flag && *reinterpret_cast<const uint8_t *>(cutscene_.event_flag); }
    // The tick as the game's own call returning to `ret` reads it now: XIris's answer for that call site while its tick
    // functions are in (smooth_tick), else the game's tick function at `stock`. For XIris's copies of the game's routines.
    static float tick_at(uintptr_t ret, uintptr_t stock);
    // A player character's entity index, not an NPC's (any index while the client's ranges are not known).
    static bool player_index(uint32_t index) {
        return !ranges_.players_end || (index >= ranges_.players && index < ranges_.players_end);
    }
    static const EntityRanges &entity_ranges() { return ranges_; }   // (all 0: not found)
private:
    void wait(double per_second);
    double cutscene_speed(uintptr_t entity, uint32_t setting, bool in_world);
    GameStep step_{};
    HANDLE timer_ = nullptr;
    LARGE_INTEGER frequency_{}, last_{};
    LONGLONG deadline_ = 0;
    double interval_ = 0;
    ULONGLONG tools_checked_ = 0;
    uint32_t refresh_ = 0;
    int32_t divisor_seen_ = 0;
    bool started_ = false, in_cutscene_ = false, flag_seen_ = false, flag_cutscene_ = false, flag_was_cutscene_ = false;
    uint32_t flag_status_ = 0;
    std::string paused_menu_;
    GameWaits waits_{};
    static bool installed_, other_tool_;
    static const char *why_;
    static unsigned routines_;
    static GameClockSites sites_;
    static CutsceneSites cutscene_;
    static EntityRanges ranges_;
    static GameWaitSites wait_sites_;
};
}
