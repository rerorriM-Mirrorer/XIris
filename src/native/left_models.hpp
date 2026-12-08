// Issue 46: the models a player leaves to the game's own drawing (`native.leave_models` in xiris.ini, a comma list of
// names), and the models XIris lately took over, for the lines written when the graphics card is lost: which models
// came just before, and the settings line that leaves them to the game.
#pragma once
#include <algorithm>
#include <cstdio>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace xi12::native {
struct LeftModels {
    static constexpr double window = 3;   // seconds before the loss
    static constexpr size_t shown = 8;    // names at most in the line
    std::vector<std::string> names;       // the setting's

    // A name without the spaces around it (the game pads a short one with spaces).
    static std::string_view trimmed(std::string_view s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
        return s;
    }
    // shortcut: a model whose name holds a comma cannot be named in the list; none seen, add quoting if one turns up.
    static std::vector<std::string> parse(std::string_view list) {
        std::vector<std::string> out;
        for (size_t at = 0; at <= list.size();) {
            const auto comma = (std::min)(list.find(',', at), list.size());
            const auto name = trimmed(list.substr(at, comma - at));
            if (!name.empty() && std::find(out.begin(), out.end(), name) == out.end()) out.emplace_back(name);
            at = comma + 1;
        }
        return out;
    }
    bool left(std::string_view name) const {
        name = trimmed(name);
        return !name.empty() && std::find(names.begin(), names.end(), name) != names.end();
    }
    // A model taken over at `at` seconds; true the first time its name is seen (its line in the log).
    bool joined(std::string_view name, double at) {
        name = trimmed(name);
        std::lock_guard lock(mutex_);
        const auto again = std::find_if(recent_.begin(), recent_.end(), [&](const Join &j) { return j.name == name; });
        if (again != recent_.end()) recent_.erase(again);
        recent_.push_back({std::string(name), at});
        if (recent_.size() > shown) recent_.erase(recent_.begin());
        if (std::find(seen_.begin(), seen_.end(), name) != seen_.end()) return false;
        seen_.emplace_back(name);
        return true;
    }
    // The lines for the log when the card is lost at `now`: the models taken over in the seconds before, newest first,
    // and the settings line that leaves them (with the names already left) to the game.
    std::vector<std::string> loss_report(double now) const {
        std::lock_guard lock(mutex_);
        std::string list, line = "native: models XIris took over in the " + std::to_string(int(window)) + " s before:";
        auto all = names;
        bool any = false;
        for (auto j = recent_.rbegin(); j != recent_.rend(); ++j) {
            if (now - j->at > window || now < j->at) continue;
            char said[64];
            snprintf(said, sizeof said, " %.1f s before", now - j->at);
            line += (any ? ", '" : " '") + j->name + "'" + said;
            any = true;
            if (std::find(all.begin(), all.end(), j->name) == all.end()) all.push_back(j->name);
        }
        if (!any) return {line + " none"};
        for (const auto &n : all) list += (list.empty() ? "" : ", ") + n;
        return {line, "native: to leave them to the game's own drawing, put this line in xiris.ini: native.leave_models = " + list};
    }

private:
    struct Join { std::string name; double at; };
    mutable std::mutex mutex_;
    std::vector<Join> recent_;          // oldest first, one per name
    std::vector<std::string> seen_;     // every name taken over this session
};
// The session's (scenery_assets.cpp): the setting read once.
LeftModels &left_models();
// Seconds on a steady clock, for joined and loss_report.
double left_models_clock();
}
