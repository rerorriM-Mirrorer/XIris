// The game's clock as XIris keeps it (src/native/game_clock.hpp), offline: the tick every reader gets at steady and uneven frame
// rates, a stall, and the frame limit's rate in each case.
#include "game_clock.hpp"
#include "guarded_read.hpp"
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>

using xi12::native::read_guarded;
using xi12::native::FrameLimit;
using xi12::native::GameStep;
using xi12::native::PacedCountdown;
using xi12::native::PhaseClock;
using xi12::native::WaitClock;
int main() {
    unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL %d: %s\n", __LINE__, #x); return 1; } } while (0)
    // A steady rate held by the limit: whole 60ths only, the game's own 60 a second, and spread evenly.
    for (const double rate : {165.0, 144.0, 120.0, 60.0, 45.0, 30.0}) {
        GameStep s;
        double total = 0, least = 99, most = 0;
        for (int frame = 0; frame < int(rate) * 10; ++frame) {
            const double whole = s.next(1 / rate);
            CHECK(whole == std::floor(whole));
            total += whole;
            if (frame > 4) least = (std::min)(least, whole), most = (std::max)(most, whole);
        }
        CHECK(std::fabs(total - 600) <= 1);   // ten seconds: 600 60ths
        CHECK(most - least <= 1);             // never 0 then 2: as even as whole 60ths can be
        CHECK(std::fabs(s.smooth - 60 / rate) < 1e-9);
    }
    // At exactly 60 every frame is one 60th, as the game itself counts.
    {
        GameStep s;
        for (int frame = 0; frame < 600; ++frame) CHECK(s.next(1 / 60.0) == 1);
    }
    // No limit and uneven frames (5 to 9 ms): the wall clock kept over a minute, within one 60th.
    {
        GameStep s;
        double total = 0, wall = 0;
        for (int frame = 0; frame < 8000; ++frame) {
            const double seconds = 0.005 + 0.004 * ((frame * 37) % 11) / 10;
            wall += seconds;
            total += s.next(seconds);
        }
        CHECK(std::fabs(total - wall * 60) <= 1.5);
    }
    // A hitch of 50 ms at 120: spread over the four frames after it and counted once (the world neither rushes ahead nor
    // falls behind afterwards); a stall of 2 s: 20 60ths of it at most, spread the same way, the rest let go as the game does.
    {
        GameStep s;
        double total = 0, wall = 0, most = 0, after = 0;
        for (int frame = 0; frame < 2400; ++frame) {
            const double seconds = frame == 600 ? 0.05 : frame == 1200 ? 2.0 : 1 / 120.0;
            wall += seconds;
            const double whole = s.next(seconds);
            total += whole;
            most = (std::max)(most, whole);
            if (frame >= 600 && frame < 610) after += s.smooth;
        }
        CHECK(most <= 6);                                               // the stall's 20 over four frames, never at once
        CHECK(std::fabs(after - (3 + 9 * 0.5)) < 1e-9);                 // the hitch's 3 60ths and nine ordinary frames, no more
        CHECK(std::fabs(total - (wall * 60 - (120 - 20))) <= 2);         // the stall lost all but 20 60ths; nothing else lost
    }
    // A cutscene at 3 times its speed, held at 60: three 60ths a frame, the wall clock's account unchanged.
    {
        GameStep s;
        double total = 0;
        for (int frame = 0; frame < 600; ++frame) total += s.next(1 / 60.0, frame < 300 ? 3 : 1);
        CHECK(std::fabs(total - (900 + 300)) <= 1 && std::fabs(s.real - 1) < 1e-9);
    }
    // The limit's rate.
    FrameLimit l;
    l.in_world = true;
    l.setting = 0;
    CHECK(l.per_second() == 0);
    l.setting = 60;
    CHECK(l.per_second() == 60);
    l.setting = 2000;
    CHECK(l.per_second() == 1000);
    l.setting = 1;
    l.refresh = 165;
    CHECK(std::fabs(l.per_second() - (165 - 165 * 165 / 3600.0)) < 1e-9);   // 157.4 at 165 Hz
    l.vsync = true;
    CHECK(l.per_second() == 0);   // vsync holds the screen's rate by itself
    l.vsync = false;
    l.vr = true;
    CHECK(l.per_second() == 0);   // the headset program holds it in VR
    l.setting = 90;
    CHECK(l.per_second() == 90);  // unless a rate is set
    l.vr = false;
    l.setting = 1;
    l.refresh = 0;
    CHECK(l.per_second() == 0);   // the screen not known: no wait
    l.background = 30;
    l.in_front = false;
    CHECK(l.per_second() == 30);
    l.setting = 20;
    CHECK(l.per_second() == 20);  // the background rate never above the limit
    l.in_front = true;
    l.setting = 0;
    l.in_world = false;
    CHECK(l.per_second() == 60);  // out of the world: never faster than 60
    l.setting = 30;
    CHECK(l.per_second() == 30);
    {   // Frame generation 2x: the limit counts the frames shown, so the game is held at half; no limit set: the screen's.
        FrameLimit g;
        g.in_world = true, g.shown = 2, g.refresh = 165;
        g.setting = 1;
        CHECK(std::fabs(g.per_second() - (165 - 165 * 165 / 3600.0) / 2) < 1e-9);   // 78.7 real for 157.4 shown
        g.setting = 0;
        CHECK(std::fabs(g.per_second() - (165 - 165 * 165 / 3600.0) / 2) < 1e-9);
        g.setting = 120;
        CHECK(g.per_second() == 60);
        g.setting = 1, g.vsync = true;
        CHECK(g.per_second() == 165 / 2.0);   // on vblanks: the screen's own rate over the frames shown (nothing queues up)
        g.setting = 0;
        CHECK(g.per_second() == 165 / 2.0);
        g.setting = 120;
        CHECK(g.per_second() == 60);   // a limit of one's own still counts what is shown
        g.shown = 4, g.setting = 1;
        CHECK(g.per_second() == 165 / 4.0);   // 4x on vblanks
        g.shown = 1;
        CHECK(g.per_second() == 0);   // vsync without frame generation: the screen holds it by itself, as before
        g.shown = 2, g.vsync = false, g.refresh = 0, g.setting = 0;
        CHECK(g.per_second() == 0);   // the screen not known and no limit: no wait of ours
        g.refresh = 165, g.shown = 4, g.setting = 1;
        CHECK(std::fabs(g.per_second() - (165 - 165 * 165 / 3600.0) / 4) < 1e-9);   // 4x with G-Sync: 39.3 real for 157.4 shown
    }

    // The waits counted in frames. A countdown of 60 the game lowers once a frame at 150 frames a second: held to 30 a second.
    {
        PacedCountdown c;
        int32_t value = 60, write = 0;
        CHECK(!c.next(value, 1 / 150.0, 30, write));   // the start
        for (int f = 0; f < 150; ++f) {
            --value;
            if (c.next(value, 1 / 150.0, 30, write)) value = write;
        }
        CHECK(value == 30);                             // one second: 30 counted, not 150
        CHECK(!c.next(60, 1 / 150.0, 30, write));       // a new start
        CHECK(!c.next(0, 1 / 150.0, 30, write) && !c.active);
    }
    // The connection timeout: two polls a frame at 300 frames a second, limit 3600: still waiting after 60 s, not after 6.
    {
        WaitClock w;
        uint32_t counter = 0, write = 0;
        CHECK(!w.next(counter, 0, 3600, write));        // the first frame only reads
        double t = 0;
        while (t < 60 && counter < 3600) {
            counter += 2;
            t += 1 / 300.0;
            if (w.next(counter, 1 / 300.0, 3600, write)) counter = write;
        }
        CHECK(counter < 3600 && counter >= 1790 && counter <= 1810);   // 30 polls a second: 1800 after a minute
        while (counter < 3600) { counter += 2; if (w.next(counter, 1 / 300.0, 3600, write)) counter = write; t += 1 / 300.0; }
        CHECK(t > 119 && t < 121);                      // the client's own expiry after two minutes
        CHECK(!w.next(0, 1 / 300.0, 3600, write) && !w.waiting);   // the server answered: the counter reset
        counter = 0;
        // A stall of half a second without polls ends a wait; a slow client (below 15 polls a second) is never held back.
        for (int f = 0; f < 10; ++f) w.next(++counter, 0.1, 3600, write);
        CHECK(w.waiting && counter == 10);
        CHECK(!w.next(counter, 0.3, 3600, write) && w.waiting && !w.next(counter, 0.3, 3600, write) && !w.waiting);
    }
    // The caret's blink: 26 draws a cycle, moved on by native frames (30 a second) whatever the frame rate.
    {
        PhaseClock p;
        CHECK(p.next(7, 0, 26) == 7);                   // taken over from the game's counter
        int phase = 7;
        for (int f = 0; f < 165; ++f) phase = p.next(phase + 1, 30 / 165.0, 26);   // the game adds one a draw; ours wins
        CHECK(phase == (7 + 30) % 26);                  // one second: 30 native frames
        PhaseClock q;
        CHECK(q.next(99, 0, 24) == 0);                  // a counter outside the cycle starts at 0
    }
    // The timing code's reads of the game's memory (guarded_read.hpp): the bytes where they can be read, "no" where they
    // cannot (a null pointer, a page no one may read, a read that runs into one), never a fault.
    {
        auto *pages = static_cast<uint8_t *>(VirtualAlloc(nullptr, 8192, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        CHECK(pages != nullptr);
        for (unsigned i = 0; i < 4096; ++i) pages[i] = uint8_t(i * 37 + 11);
        DWORD old = 0;
        CHECK(VirtualProtect(pages + 4096, 4096, PAGE_NOACCESS, &old));
        const auto at = reinterpret_cast<uintptr_t>(pages);
        uint8_t got[16]{};
        CHECK(read_guarded(at + 4096 - 16, got, 16) && !std::memcmp(got, pages + 4096 - 16, 16));   // up to the page's end
        CHECK(!read_guarded(at + 4096, got, 4));        // the unreadable page
        CHECK(!read_guarded(at + 4096 - 8, got, 16));   // half in it
        CHECK(!read_guarded(0, got, 4) && !read_guarded(0x16C, got, 4));   // no object: its field's offset alone
        VirtualFree(pages, 0, MEM_RELEASE);
        CHECK(!read_guarded(at, got, 4));               // memory the game has freed
    }
    std::printf("PASS %u checks\n", checks);
    return 0;
}
