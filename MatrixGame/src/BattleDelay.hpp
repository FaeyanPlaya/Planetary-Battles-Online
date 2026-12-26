// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "Lobby.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <deque>
#include <optional>
#include <vector>

namespace BattleDelay {

inline bool host_silent(std::chrono::steady_clock::time_point last,
                        std::chrono::steady_clock::time_point now) {
    return last != std::chrono::steady_clock::time_point{} && now - last >= std::chrono::seconds(15);
}

// Application round trips include transport queues and both game loops. They are not wire latency.
class Recovery {
public:
    using Time = std::chrono::steady_clock::time_point;
    struct Sample { Time at; int ms; };
    struct Decision { int turns; int typical_ms; int peak_ms; bool complete; };

    void observe(int peer, int ms, Time at, bool local_stall = false) {
        // Keep a stalled frame out of both decisions. The freshness checks still apply.
        if (local_stall) return;
        if (peer < 0) return;
        if (std::size_t(peer) >= samples.size()) samples.resize(std::size_t(peer) + 1);
        auto &s = samples[std::size_t(peer)];
        // A backlog drained in one pump is one observation, not sustained lag.
        if (!s.empty() && s.back().at == at) {
            s.back().ms = std::min(s.back().ms, ms);
            return;
        }
        s.push_back({at, ms});
        if (s.size() > 6) s.pop_front();
    }

    Decision update(int current, int least, int turn_ms, Time at, const std::vector<bool> &active) {
        samples.resize(active.size());
        int typical = 0, peak = 0, recovery_ms = 0;
        bool complete = true, any = false;
        for (std::size_t i = 0; i < active.size(); ++i) {
            auto &s = samples[i];
            if (!active[i]) { s.clear(); continue; }
            any = true;
            // Six 500 ms pings span 2.5 s plus frame jitter. Allow slack
            // before the next reply or per-frame checks reset the recovery timer.
            while (!s.empty() && at - s.front().at > std::chrono::seconds(4)) s.pop_front();
            // Missing replies must never look like a fast peer. Require a full, fresh window to lower.
            if (s.size() < 6 || at - s.back().at > std::chrono::seconds(1)) complete = false;
            if (s.size() < 3) continue;
            std::array<int, 6> values{};
            // Left padding with zeros preserves the ranks of the highest samples.
            auto out = values.end() - s.size();
            for (const auto &v : s) *out++ = v.ms;
            std::sort(values.begin(), values.end());
            typical = std::max(typical, values[values.size() - 1 - s.size() / 2]);
            peak = std::max(peak, values.back());
            // Five of six must fit the lower delay with headroom. Even the
            // outlier must fit the current delay, or recovery starts over.
            recovery_ms = std::max(recovery_ms, values[4] + 10);
        }
        complete = complete && any;
        const int wanted = std::max(least, Lobby::auto_delay_for(typical, turn_ms) / turn_ms);
        const int lower = std::max(least, Lobby::auto_delay_for(recovery_ms, turn_ms) / turn_ms);
        int result = current;
        if (wanted > current) { result = wanted; stable.reset(); }
        else if (complete && lower < current && peak + turn_ms + 50 <= current * turn_ms) {
            if (!stable) stable = at;
            else if (at - *stable >= std::chrono::seconds(5)) { result = current - 1; stable = at; }
        } else stable.reset();
        return {result, typical, peak, complete};
    }

private:
    std::vector<std::deque<Sample>> samples;
    std::optional<Time> stable;
};

}  // namespace BattleDelay
