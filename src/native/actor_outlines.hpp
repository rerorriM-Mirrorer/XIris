#pragma once
// The outlines other programs ask for (xiris_outline_api.h): each caller's latest list, kept apart. Callers may run on
// another thread than the renderer (a plugin's unload), hence the lock.
#include "xiris_outline_api.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace xi12::native {
class ActorOutlines {
public:
    static constexpr size_t kMostCallers = 8, kMostEntries = 4096, kLongestName = 64;
    enum class Result { Kept, First, Cleared, Refused };   // First: this caller's first list since it last had none
    Result set(const char *source, const XIrisActorOutline *entries, uint32_t count) {
        if (!source || !*source || strnlen(source, kLongestName + 1) > kLongestName || count > kMostEntries || (count && !entries))
            return Result::Refused;
        std::lock_guard hold(lock_);
        auto it = std::find_if(callers_.begin(), callers_.end(), [&](const Caller &c) { return c.name == source; });
        if (!count) {
            if (it != callers_.end()) callers_.erase(it);
            return Result::Cleared;
        }
        const bool first = it == callers_.end();
        if (first) {
            if (callers_.size() >= kMostCallers) return Result::Refused;
            it = callers_.insert(callers_.end(), Caller{source, {}, 0});
        }
        it->presents = 0;
        it->entries.clear();
        for (uint32_t i = 0; i < count; ++i) {
            const auto &e = entries[i];
            if (e.actor && e.serverId && (e.argb >> 24) && std::isfinite(e.pixels) && e.pixels > 0 && e.pixels <= 16 &&
                e.samples && e.samples <= 16)
                it->entries.push_back(e);
        }
        std::sort(it->entries.begin(), it->entries.end(), [](const auto &a, const auto &b) { return a.actor < b.actor; });
        return first ? Result::First : Result::Kept;
    }
    // At each Present: a list not sent again since the Present before is dropped.
    void present() {
        std::lock_guard hold(lock_);
        callers_.erase(std::remove_if(callers_.begin(), callers_.end(), [](Caller &c) { return ++c.presents >= 2; }), callers_.end());
    }
    void clear() { std::lock_guard hold(lock_); callers_.clear(); }
    // The outline asked for this character (actor and server id both matching); actor 0: none.
    XIrisActorOutline find(uint32_t actor, uint32_t server_id) {
        std::lock_guard hold(lock_);
        for (const auto &c : callers_) {
            const auto it = std::lower_bound(c.entries.begin(), c.entries.end(), actor, [](const auto &e, uint32_t a) { return e.actor < a; });
            for (auto e = it; e != c.entries.end() && e->actor == actor; ++e)
                if (e->serverId == server_id) return *e;
        }
        return {};
    }
private:
    struct Caller { std::string name; std::vector<XIrisActorOutline> entries; unsigned presents; };
    std::mutex lock_;
    std::vector<Caller> callers_;   // in the order they first sent a list
};
inline ActorOutlines &actor_outlines() { static ActorOutlines outlines; return outlines; }
}
