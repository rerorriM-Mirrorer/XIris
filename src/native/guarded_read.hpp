// The game's memory read: plainly where it is known to be readable (rd), else without first asking Windows whether it can
// be read (read_guarded): VirtualQuery takes 30 to 40 us a call in the game's process, too slow for what runs every
// frame. The read is tried, and a fault means "cannot be read".
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <excpt.h>

namespace xi12::native {
// A value at `p` in memory already known to be readable (a found code site, a structure checked before): a plain copy.
template<class T> T rd(uintptr_t p) { T v; std::memcpy(&v, reinterpret_cast<const void *>(p), sizeof v); return v; }
inline uint32_t word(uintptr_t p) { return rd<uint32_t>(p); }

// Copies the `n` bytes at `from`; false where any of them cannot be read (`to` may then be partly written).
// No C++ objects in here: a function with __try cannot hold any that need unwinding.
inline bool read_guarded(uintptr_t from, void *to, size_t n) noexcept {
    if (from <= 0x10000) return false;   // never mapped: a null pointer is not worth a fault every frame
    __try { std::memcpy(to, reinterpret_cast<const void *>(from), n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}
