// The game's code is searched by byte patterns (game::find_unique, src/front/game.cpp). Its answer must never change: a
// wrong address puts a hook in the wrong place. This keeps the search it replaced (a comparison at every byte) and demands
// the same answer from both over many random buffers and patterns, and over the cases that matter by hand. Offline.
#include "game.hpp"
#include <cstdio>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#define CHECK(x) do { if (!(x)) { printf("FAIL %u: %s\n", __LINE__, #x); return 1; } ++checks; } while (0)

namespace {
// The search as it was until December 11, 2026, unchanged.
std::vector<int> parse(const char *s) {
    std::vector<int> out;
    std::istringstream is(s);
    std::string tok;
    while (is >> tok)
        out.push_back(tok == "??" ? -1 : static_cast<int>(std::stoul(tok, nullptr, 16)));
    return out;
}
uintptr_t reference(uintptr_t start, size_t size, const char *pattern) {
    const auto pat = parse(pattern);
    uintptr_t hit = 0;
    int hits = 0;
    const auto p = reinterpret_cast<const uint8_t *>(start);
    for (size_t i = 0; i + pat.size() <= size; i++) {
        size_t j = 0;
        for (; j < pat.size(); j++)
            if (pat[j] >= 0 && p[i + j] != static_cast<uint8_t>(pat[j]))
                break;
        if (j == pat.size()) {
            hit = start + i;
            if (++hits > 1)
                return 0;
        }
    }
    return hits == 1 ? hit : 0;
}
std::string text(const std::vector<int> &pat) {
    std::string s;
    char b[4];
    for (int v : pat) { snprintf(b, sizeof b, v < 0 ? "??" : "%02X", v); s += (s.empty() ? "" : " ") + std::string(b); }
    return s;
}
}

int main() {
    unsigned checks = 0;
    std::vector<uint8_t> buf(64);
    const auto at = [&](size_t i) { return uintptr_t(buf.data()) + i; };
    const auto both = [&](size_t size, const char *pattern) {
        const uintptr_t a = xi12::game::find_unique(uintptr_t(buf.data()), size, pattern), b = reference(uintptr_t(buf.data()), size, pattern);
        if (a != b) printf("differs over %zu bytes for '%s': %p, reference %p\n", size, pattern, (void *)a, (void *)b);
        return a == b ? a : uintptr_t(-1);
    };
    // By hand: a buffer of 0x11 with a few marks.
    std::fill(buf.begin(), buf.end(), 0x11);
    buf[10] = 0xA1, buf[11] = 0xB2, buf[12] = 0xC3;
    CHECK(both(64, "A1 B2 C3") == at(10));                 // exactly one
    CHECK(both(64, "?? A1 B2") == at(9));                  // a wildcard at the start
    CHECK(both(64, "A1 ?? C3") == at(10));                 // in the middle
    CHECK(both(64, "B2 C3 ??") == at(11));                 // at the end
    CHECK(both(64, "?? ?? A1 ?? C3 ?? ??") == at(8));      // several
    CHECK(both(64, "A1 C3") == 0);                         // none
    CHECK(both(12, "A1 B2 C3") == 0);                      // the stretch ends before the last byte
    buf[40] = 0xA1, buf[41] = 0xB2, buf[42] = 0xC3;
    CHECK(both(64, "A1 B2 C3") == 0);                      // two: not unique
    CHECK(both(64, "A1 ?? C3") == 0);
    CHECK(both(41, "A1 B2") == at(10));                    // the second one cut off by the stretch
    CHECK(both(42, "A1 B2") == 0);                         // ... and not
    buf[40] = 0x11;
    buf[61] = 0xD4, buf[62] = 0xE5, buf[63] = 0xF6;
    CHECK(both(64, "D4 E5 F6") == at(61));                 // at the last place it can be
    CHECK(both(64, "?? E5 F6") == at(61));
    CHECK(both(64, "D4 ?? ??") == at(61));
    CHECK(both(3, "11 11 11 11") == 0);                    // longer than the stretch
    CHECK(both(0, "11") == 0);
    CHECK(both(3, "?? ?? ??") == at(0));                   // wildcards only: unique only where it fills the stretch
    CHECK(both(4, "?? ?? ??") == 0);
    CHECK(both(2, "?? ?? ??") == 0);
    CHECK(both(0, "") == at(0));                           // nothing to find: as the old search answered
    CHECK(both(5, "") == 0);
    CHECK(both(64, "11 11 11") == 0);                      // everywhere
    // Random: small alphabets make many hits, wide ones few; patterns made up or cut from the buffer with wildcards.
    std::mt19937 rng(20261211);
    for (int trial = 0; trial < 200000; ++trial) {
        const int alphabet = trial % 4 == 0 ? 256 : 2 + int(rng() % 4);
        const size_t size = trial % 50 == 0 ? rng() % 4000 : rng() % 80;
        buf.resize(size + 1);
        for (auto &b : buf) b = uint8_t(alphabet == 256 ? rng() : 0xA0 + rng() % alphabet);
        std::vector<int> pat(rng() % 10);
        const bool cut = size >= pat.size() && rng() % 2;
        const size_t from = cut ? rng() % (size - pat.size() + 1) : 0;
        const unsigned wild = rng() % 4;   // a quarter of the patterns without wildcards, others with more and more
        for (size_t j = 0; j < pat.size(); ++j)
            pat[j] = rng() % 4 < wild ? -1 : cut ? buf[from + j] : alphabet == 256 ? int(rng() % 256) : 0xA0 + int(rng() % alphabet);
        const auto s = text(pat);
        CHECK(both(size, s.c_str()) != uintptr_t(-1));
    }
    printf("%u checks: the search gives the old search's answer\n", checks);
    return 0;
}
