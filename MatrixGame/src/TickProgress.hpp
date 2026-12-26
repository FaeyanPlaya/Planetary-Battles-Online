#pragma once

#include <cmath>
#include <cstdint>
#include <limits>

namespace TickProgress {

// Emergency bound per object and tick, even if a corrupt timer still makes tiny progress.
constexpr int max_events = 4096;

inline float positive_period(float period) {
    return period > 0 && std::isfinite(period) ? period : 1.0f;
}

// On x86 an x87 register can still show progress after the stored float has stalled.
inline float stored_float(float value) {
    volatile float stored = value;
    return stored;
}

template<class Emit>
void advance(float &deadline, double now, bool round_frame, Emit emit) {
    if (!std::isfinite(now)) return;
    if (!std::isfinite(deadline)) deadline = float(now);
    for (int i = 0; now > (round_frame ? std::round(double(deadline)) : double(deadline)); ++i) {
        if (i == max_events) {
            deadline = float(now);
            break;
        }
        const float previous = deadline;
        deadline = stored_float(previous + positive_period(emit()));
        // A sub-millisecond frame can be smaller than one float unit in a long battle.
        if (deadline == previous)
            deadline = std::nextafter(previous, std::numeric_limits<float>::infinity());
        if (!std::isfinite(deadline)) {
            deadline = float(now);
            break;
        }
    }
}

template<class Emit>
void particles(float &pending, Emit emit) {
    if (!std::isfinite(pending) || pending > max_events + 1) {
        pending = 0;
        return;
    }
    while (pending > 1.0f) {
        emit();
        pending -= 1.0f;
    }
}

template<class Fire>
void shots(float &time, float cooldown, Fire fire) {
    cooldown = positive_period(cooldown);
    if (!std::isfinite(time)) time = 0;
    for (int i = 0; time >= 0; ++i) {
        const float next = stored_float(time - cooldown);
        if (i == max_events || !(next < time)) {
            time = -cooldown;
            break;
        }
        fire();
        time = next;
    }
}

inline int frame_distance(int from, int to, int count) {
    if (from < 0 || from >= count || to < 0 || to >= count) return -1;
    return to >= from ? to - from : count - from + to;
}

inline void cursor(std::int64_t now, std::int64_t &deadline, int period, int count, bool reverse,
                   int &frame, int &direction) {
    if (count < 2 || now <= deadline) return;
    if (period <= 0) period = 1;
    const auto steps = 1 + (now - deadline - 1) / period;
    deadline += steps * period;
    if (!reverse) {
        frame = int((frame + steps) % count);
        return;
    }
    const auto cycle = 2LL * (count - 1);
    const auto phase = ((direction > 0 ? frame : cycle - frame) + steps) % cycle;
    frame = int(phase < count ? phase : cycle - phase);
    direction = phase > 0 && phase < count ? 1 : -1;
}

} // namespace TickProgress
