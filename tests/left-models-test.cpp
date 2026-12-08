// Issue 46's models left to the game (src/native/left_models.hpp), offline: the setting's list, the names as the game
// pads them, and the lines written when the graphics card is lost (which models, the 3 s window, at most 8 names, the
// settings line with the names already left).
#include "left_models.hpp"
#include <cstdio>
#include <cstdlib>
unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main() {
    using xi12::native::LeftModels;
    // The list: spaces around names dropped, empty items and repeats skipped.
    const auto names = LeftModels::parse(" pot_a , ,pot_b,pot_a,  tree 01 ,");
    CHECK(names.size() == 3 && names[0] == "pot_a" && names[1] == "pot_b" && names[2] == "tree 01");
    CHECK(LeftModels::parse("").empty() && LeftModels::parse(" , ").empty());

    LeftModels m;
    m.names = names;
    CHECK(m.left("pot_a           "));   // as the game holds it: 16 characters, spaces after
    CHECK(m.left("tree 01         "));
    CHECK(!m.left("pot_c           ") && !m.left("pot") && !m.left("                "));

    // Nothing taken over yet: the loss line says so, and no settings line.
    auto lines = m.loss_report(100);
    CHECK(lines.size() == 1 && lines[0].find("none") != std::string::npos);

    // Taken over: a name's first time is its log line; again, not.
    CHECK(m.joined("bench           ", 90));
    CHECK(m.joined("lamp            ", 98.5));
    CHECK(m.joined("bench           ", 99.4) == false);   // again: now the newest
    lines = m.loss_report(100);
    CHECK(lines.size() == 2);
    // Newest first; lamp 1.5 s before; the settings line keeps the names already left and adds the new ones.
    CHECK(lines[0].find("'bench' 0.6 s before, 'lamp' 1.5 s before") != std::string::npos);
    CHECK(lines[1].find("native.leave_models = pot_a, pot_b, tree 01, bench, lamp") != std::string::npos);

    // Past the window: lamp (taken over 3.5 s before) is left out.
    lines = m.loss_report(102);
    CHECK(lines[0].find("'bench'") != std::string::npos && lines[0].find("'lamp'") == std::string::npos);

    // At most 8 names, the newest.
    LeftModels many;
    char name[17];
    for (int i = 0; i < 12; ++i) { std::snprintf(name, sizeof name, "item%02d          ", i); many.joined(name, 50 + 0.1 * i); }
    lines = many.loss_report(51.2);
    CHECK(lines.size() == 2 && lines[0].find("'item11'") != std::string::npos && lines[0].find("'item04'") != std::string::npos);
    CHECK(lines[0].find("'item03'") == std::string::npos);
    CHECK(lines[1].find("= item11, item10, item09, item08, item07, item06, item05, item04") != std::string::npos);

    std::printf("left models: all %u checks passed\n", checks);
    return 0;
}
