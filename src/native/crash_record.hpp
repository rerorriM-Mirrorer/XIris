#pragma once
#include <windows.h>
#include <cstddef>
#include <cstdint>

namespace xi12::native::crash_record {
// Always on, once per process: when the game is about to crash (an exception nothing handled), one line in xiris.log
// names the fault, where it happened and on which thread (the one that installed it is taken for the game's; any other is
// named by where it started). Nothing of it runs before that.
void install();
// The line's text: the fault, its place as file+offset, and the return addresses a scan finds from `stack` up to
// `stack_end` (nearest first). Offline-testable; the crash handler passes the crashing thread's stack.
void describe(const EXCEPTION_RECORD &record, uintptr_t stack, uintptr_t stack_end, char *out, size_t size);

// The freeze record (KraturLabs/XIris#237: a game that stops answering ends xiris.log without a word, as a crash did
// before the crash record). After install(), a watcher thread looks once a second at when the game last showed a frame
// (frame_shown, from Present); once no frame has come for `seconds` (0: no watcher), one line names where the game's
// thread stands, and when frames come again, another says after how long. Once per freeze.
void watch_frames(unsigned seconds);
void frame_shown();
void frames_stop();   // (the device let go, as on logging out: no frames looked for until the next one shows)
// The freeze line's text: the place `at` the game's thread was stopped at, and the return addresses a scan finds among
// `count` words copied from its stack (nearest first). Offline-testable.
void describe_stop(uintptr_t at, const uintptr_t *words, size_t count, char *out, size_t size);
}
