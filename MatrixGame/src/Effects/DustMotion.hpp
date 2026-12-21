// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include <cmath>

namespace DustMotion {
// Calibrate to the legacy 1.5-unit first displacement at 60 Hz.
// Sum the exponentially damped steps at fractional frame counts too.
inline float radius(float age_ms) {
    constexpr double frame_ms = 1000.0 / 60.0;
    static const double scale = 1.5 / (1.0 - std::pow(0.996, frame_ms));
    return float(scale * (1.0 - std::pow(0.996, double(age_ms))));
}

inline float position(float origin, float direction, float radius, float velocity_per_ms, float age_ms) {
    return origin + direction * radius + velocity_per_ms * age_ms;
}
}  // namespace DustMotion
