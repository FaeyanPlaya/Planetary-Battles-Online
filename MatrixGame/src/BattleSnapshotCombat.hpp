// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include <d3dx9math.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace BattleSnapshot {

inline constexpr std::uint32_t weapon_timing_flags = 0x0e; // fire, fired, hit
inline constexpr std::uint32_t damage_status_flags = 0x03; // ablaze, shorted
inline constexpr std::uint32_t cannon_state_flags = 0x202c; // invisible, invulnerable, trace invisible, special

struct WeaponTiming {
    std::uint32_t type, flags, skip_owner;
    int shots, credited_side;
    float time, cooldown, distance, coefficient;
    D3DXVECTOR3 position, direction, velocity;
    bool operator==(const WeaponTiming &) const = default;
};

struct DamageStatus {
    float health, max_health;
    std::uint32_t flags;
    int ablaze_ms, shorted_ms, next_ablaze, next_shorted, credited_side;
    bool operator==(const DamageStatus &) const = default;
};

struct BotWeaponState {
    WeaponTiming timing;
    int heat, heat_ms, cooling_ms, heat_gain, cooling_loss;
    std::uint32_t enabled;
    bool operator==(const BotWeaponState &) const = default;
};

struct CaptureCandidate {
    int building, time_left;
    bool operator==(const CaptureCandidate &) const = default;
};

struct RobotCombat {
    DamageStatus damage;
    D3DXVECTOR3 aim;
    float strength;
    int turn_sign, hull_turn_ticks;
    std::vector<BotWeaponState> weapons;
    std::vector<CaptureCandidate> capture_candidates;
    bool operator==(const RobotCombat &) const = default;
};

struct CannonUnitState {
    float angle;
    D3DXMATRIX matrix;
    int time, time_next, frame, model_frame, animation, looped;
    bool operator==(const CannonUnitState &) const = default;
};

struct CannonWeaponState {
    WeaponTiming timing;
    D3DXVECTOR3 muzzle, direction;
    bool operator==(const CannonWeaponState &) const = default;
};

struct CannonState {
    int model, side, place, parent, target, order_target, driver, pilot;
    int next_think, null_target_time, time_from_fire, under_attack;
    std::uint32_t flags, order_at_point;
    D3DXVECTOR2 position;
    float angle, pitch, height_offset, radius, retired_target_radius;
    D3DXVECTOR3 center, fire_center, target_dispersion, order_point, retired_target_center;
    DamageStatus damage;
    std::vector<CannonUnitState> units;
    std::vector<CannonWeaponState> weapons;
    bool operator==(const CannonState &) const = default;
};

bool valid_weapon_timing(const WeaponTiming &state);
bool valid_damage_status(const DamageStatus &state);
bool valid_robot_combat(const RobotCombat &state);
std::optional<std::string> encode_robot_combat(const RobotCombat &state);
std::optional<RobotCombat> decode_robot_combat(std::string_view bytes);
bool valid_cannon_state(const CannonState &state);
std::optional<std::string> encode_cannon_state(const CannonState &state);
std::optional<CannonState> decode_cannon_state(std::string_view bytes);

} // namespace BattleSnapshot
