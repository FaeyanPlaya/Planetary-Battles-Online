#pragma once

#include <chrono>
#include <deque>

class fps_counter
{
public:
    using clock = std::chrono::steady_clock;

    void record(clock::time_point now = clock::now())
    {
        const auto cutoff = now - std::chrono::seconds(1);
        while (!frames.empty() && frames.front() <= cutoff)
            frames.pop_front();
        frames.push_back(now);
    }

    int count() const { return static_cast<int>(frames.size()); }

private:
    std::deque<clock::time_point> frames;
};
