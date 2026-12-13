// Outlines other programs ask for, offline (actor_outlines.hpp): each caller's list kept apart, a list not sent again by
// the second Present dropped, bad entries and bad calls refused, and a character found only with its server id.
#include "actor_outlines.hpp"
#include <cstdio>

static int failed = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAILED line %d: %s\n", __LINE__, #c); ++failed; } } while (0)

using xi12::native::ActorOutlines;
using Result = ActorOutlines::Result;

int main() {
    ActorOutlines o;
    const XIrisActorOutline red{0x1000, 7, 0x99FF0000, 4, 4}, blue{0x2000, 8, 0x990000FF, 4, 8};
    CHECK(o.set("one", &red, 1) == Result::First);
    CHECK(o.find(0x1000, 7).argb == red.argb);
    CHECK(o.find(0x1000, 9).actor == 0);   // another server id on the same actor: not outlined
    CHECK(o.find(0x3000, 7).actor == 0);

    // Two callers: the second's list does not replace the first's.
    CHECK(o.set("two", &blue, 1) == Result::First);
    CHECK(o.find(0x1000, 7).argb == red.argb && o.find(0x2000, 8).argb == blue.argb);
    CHECK(o.set("two", &blue, 1) == Result::Kept);
    // Both outline the same character: the earlier caller's wins.
    const XIrisActorOutline green{0x1000, 7, 0x9900FF00, 2, 4};
    CHECK(o.set("two", &green, 1) == Result::Kept);
    CHECK(o.find(0x1000, 7).argb == red.argb && o.find(0x2000, 8).actor == 0);

    // Kept through one Present, dropped at the second without a new list; a caller that sends each frame stays.
    o.present();
    CHECK(o.find(0x1000, 7).actor != 0);
    CHECK(o.set("one", &red, 1) == Result::Kept);
    o.present();
    CHECK(o.find(0x1000, 7).argb == red.argb);   // "one" sent again; "two" did not and is gone
    CHECK(o.set("two", &blue, 1) == Result::First);
    o.present(); o.present();
    CHECK(o.find(0x1000, 7).actor == 0 && o.find(0x2000, 8).actor == 0);

    // Count 0 clears only the caller's own list.
    o.set("one", &red, 1); o.set("two", &blue, 1);
    CHECK(o.set("one", nullptr, 0) == Result::Cleared);
    CHECK(o.find(0x1000, 7).actor == 0 && o.find(0x2000, 8).actor != 0);
    o.clear();
    CHECK(o.find(0x2000, 8).actor == 0);

    // Entries that cannot be drawn are left out; the rest of the list is kept.
    const XIrisActorOutline mixed[]{{0, 7, 0x99FF0000, 4, 4}, {0x10, 0, 0x99FF0000, 4, 4}, {0x11, 1, 0x00FF0000, 4, 4},
                                    {0x12, 2, 0x99FF0000, 0, 4}, {0x13, 3, 0x99FF0000, 17, 4}, {0x14, 4, 0x99FF0000, 4, 0},
                                    {0x15, 5, 0x99FF0000, 4, 17}, {0x16, 6, 0x99FF0000, NAN, 4}, {0x17, 7, 0x99FF0000, 16, 16}};
    CHECK(o.set("mixed", mixed, 9) == Result::First);
    for (uint32_t a = 0x10; a <= 0x16; ++a) CHECK(o.find(a, a - 0x10).actor == 0);
    CHECK(o.find(0x17, 7).actor == 0x17);
    o.clear();

    // Calls refused whole: no name, too long a name, too long a list, a count without entries, a ninth caller.
    CHECK(o.set(nullptr, &red, 1) == Result::Refused);
    CHECK(o.set("", &red, 1) == Result::Refused);
    char name[ActorOutlines::kLongestName + 2]{};
    std::memset(name, 'a', ActorOutlines::kLongestName + 1);
    CHECK(o.set(name, &red, 1) == Result::Refused);
    name[ActorOutlines::kLongestName] = 0;
    CHECK(o.set(name, &red, 1) == Result::First);
    CHECK(o.set("long", &red, ActorOutlines::kMostEntries + 1) == Result::Refused);
    CHECK(o.set("none", nullptr, 3) == Result::Refused);
    o.clear();
    char caller[] = "caller0";
    for (size_t i = 0; i < ActorOutlines::kMostCallers; ++i) { caller[6] = char('0' + i); CHECK(o.set(caller, &red, 1) == Result::First); }
    CHECK(o.set("ninth", &blue, 1) == Result::Refused);
    CHECK(o.set("caller0", nullptr, 0) == Result::Cleared);
    CHECK(o.set("ninth", &blue, 1) == Result::First);

    std::printf(failed ? "actor outlines: %d FAILED\n" : "actor outlines: all passed\n", failed);
    return failed ? 1 : 0;
}
