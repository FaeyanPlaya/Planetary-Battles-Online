#pragma once
#include "random.hpp"

namespace random {
struct SimulationState {
    std::uint32_t value;
    std::uint64_t draws;
    Mode mode = Mode::ParkMiller;
};
std::optional<SimulationState> capture_simulation();
bool restore_simulation(SimulationState state);
}
