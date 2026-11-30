// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "Lobby.hpp"
#include <algorithm>
#include <chrono>
#include <deque>
#include <optional>
#include <vector>

namespace BattleDelay {

// Application round trips include transport queues and both game loops. They are not wire latency.
class Recovery {
public:
    using Time = std::chrono::steady_clock::time_point;
    struct Sample { Time at; int ms; };
    struct Decision { int turns; int typical_ms; int peak_ms; bool complete; };

    void observe(int peer, int ms, Time at) {
        if (peer < 0) return;
        if (std::size_t(peer) >= samples.size()) samples.resize(std::size_t(peer) + 1);
        auto &s = samples[std::size_t(peer)];
        s.push_back({at, ms});
        if (s.size() > 6) s.pop_front();
    }

    Decision update(int current, int least, int turn_ms, Time at, const std::vector<bool> &active) {
        samples.resize(active.size());
        int typical = 0, peak = 0;
        bool complete = true, any = false;
        for (std::size_t i = 0; i < active.size(); ++i) {
            auto &s = samples[i];
            if (!active[i]) { s.clear(); continue; }
            any = true;
            while (!s.empty() && at - s.front().at > std::chrono::seconds(3)) s.pop_front();
            // Missing replies must never look like a fast peer. Require a full, fresh window to lower.
            if (s.size() < 6 || at - s.back().at > std::chrono::seconds(1)) complete = false;
            if (s.size() < 3) continue;
            std::vector<int> values;
            for (const auto &v : s) values.push_back(v.ms);
            std::sort(values.begin(), values.end());
            typical = std::max(typical, values[(values.size() - 1) / 2]);
            peak = std::max(peak, values.back());
        }
        complete = complete && any;
        const int wanted = std::max(least, Lobby::auto_delay_for(typical, turn_ms) / turn_ms);
        const int lower = std::max(least, Lobby::auto_delay_for(peak + 30, turn_ms) / turn_ms);
        int result = current;
        if (wanted > current) { result = wanted; stable.reset(); }
        else if (complete && lower < current) {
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
