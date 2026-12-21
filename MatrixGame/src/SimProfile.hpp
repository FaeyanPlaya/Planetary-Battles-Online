// MatrixGame - licensed under GPLv2 or any later version.
#pragma once
#include <chrono>
#include <cstdint>

namespace SimProfile {
// Only the SimLab thread records time. Nested calls charge their own bucket
// and resume the parent on exit, including early returns and callbacks.
enum Phase {
    Other, Gather, Objects, Robots, Buildings, Cannons, Sides, Driven, Movement, Collision, Path,
    Trace, Search, UnitAnimation, MapAnimation, Visible, Spawners, Effects, UnitMatrices, MapMatrices, Local,
    RobotTransforms, LocalPath, VisibleObjects, VisibleGroups, PointLights, SmokeFire, Explosions, Projectiles, Flames, Spots, MiscEffects, Count
};
struct Sample {
    int time_ms;
    std::int64_t ns[Count];
    unsigned calls[Count];
};
struct Recorder {
    using Clock = std::chrono::steady_clock;
    bool detailed = false;
    Sample sample{};
    Phase current = Other;
    Clock::time_point last;

    void change(Phase next) {
        const auto now = Clock::now();
        sample.ns[current] += std::chrono::duration_cast<std::chrono::nanoseconds>(now - last).count();
        current = next;
        last = now;
    }
};
inline thread_local Recorder *active = nullptr;

struct Scope {
    Recorder *const rec = active;
    Phase parent;
    explicit Scope(Phase phase) {
        if (rec) {
            parent = rec->current;
            set(phase);
        }
    }
    void set(Phase phase) {
        if (rec) {
            rec->change(phase);
            ++rec->sample.calls[phase];
        }
    }
    ~Scope() {
        if (rec) rec->change(parent);
    }
};
struct Tick {
    explicit Tick(int time_ms);
    ~Tick();
};
} // namespace SimProfile
