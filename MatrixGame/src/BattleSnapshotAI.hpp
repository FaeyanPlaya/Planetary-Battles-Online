// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "BaseDef.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class CInfo;

namespace BattleSnapshot {

struct EnemyContact {
    int object, losing_ticks;
    std::uint32_t kind;
    bool operator==(const EnemyContact &) const = default;
};

struct IgnoredContact {
    int object, time;
    bool operator==(const IgnoredContact &) const = default;
};

struct RobotEnvironment {
    std::uint32_t enemy_kind, order_no_break;
    int target, attack_target, last_target;
    int target_change, repair_change;
    float target_angle;
    int place, last_place_failure;
    Base::CPoint extra_place;
    int last_fire, last_hit_target, last_hit_enemy, last_hit_friendly;
    std::vector<int> bad_places;
    std::vector<Base::CPoint> bad_coordinates;
    std::vector<IgnoredContact> ignored;
    std::vector<EnemyContact> enemies;
    bool operator==(const RobotEnvironment &) const = default;
};

bool valid_robot_environment(const RobotEnvironment &state);
std::optional<RobotEnvironment> capture_robot_environment(const CInfo &environment);
bool restore_robot_environment(CInfo &environment, const RobotEnvironment &state);
std::optional<std::string> encode_robot_environment(const RobotEnvironment &state);
std::optional<RobotEnvironment> decode_robot_environment(std::string_view bytes);

} // namespace BattleSnapshot
