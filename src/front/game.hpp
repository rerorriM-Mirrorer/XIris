// XIris: patching FFXiMain.dll itself (pattern search in .text, detours, small code patches).
// Patterns must be unique in every client build checked (so far two: 0x6AC37846 and 0x6A7297F5).
// Never patch Ashita's own code.
#pragma once

#include <windows.h>
#include <cstdint>

namespace xi12::game
{
	bool text_section(HMODULE mod, uintptr_t &start, size_t &size);
	// Unique match of a byte pattern ("8B 4C ?? 04 ..."), or 0 for none or several.
	uintptr_t find_unique(uintptr_t start, size_t size, const char *pattern);

	// Replaces the first `bytes` (5 to 16) at target (which must be one or more whole instructions with no relative
	// operands) with a jump to hook. *trampoline runs the original. Returns false and changes nothing on failure.
	struct Detour { uintptr_t target = 0; uint8_t saved[16] = {}; unsigned size = 0; void *trampoline = nullptr; void *hook = nullptr; bool installed = false; };
	bool install(Detour &d, uintptr_t target, void *hook, unsigned bytes = 5);
	bool remove(Detour &d);   // false if someone else hooked on top of us, or the write failed (then ours stays as pass-through)
	bool is_jump_to(uintptr_t at, const void *dest);

	// Writes len bytes at addr, only the bytes that differ (one byte at a time is atomic for the game thread).
	bool write_code(uintptr_t addr, const void *bytes, size_t len);

	// Two bytes of the game's code (`at`, one byte each) switched between the game's own and ours. Left alone where they
	// hold neither (another tool changed them), or once FFXiMain.dll is no longer the module they were found in.
	struct CodeSwitch
	{
		enum Result { Same, Switched, Failed, Changed };
		HMODULE module = nullptr;
		uintptr_t at[2] = {};   // none: not found
		uint8_t game[2] = {}, ours[2] = {};
		bool found() const;
		bool holds(const uint8_t *bytes) const;   // (two)
		Result set(bool to_ours);
		Result restore();   // the game's own back where ours are, then forgotten
		// What they hold now: one of the two words given, "changed" or "unavailable".
		const char *state(const char *word_ours, const char *word_game) const;
	};
}
