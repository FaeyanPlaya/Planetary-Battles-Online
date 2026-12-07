// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "BattleSnapshotCombat.hpp"
#include "MatrixFlyer.hpp"
#include <array>

namespace BattleSnapshot {

inline constexpr std::uint32_t flyer_snapshot_flags = MF_TARGETMOVE | MF_TARGETFIRE | FLYER_BREAKING;

struct FlyerUnitState {
    int type, spinup;
    float angle, pitch;
    int time, time_next, frame, model_frame, animation, looped;
    std::optional<WeaponTiming> weapon;
};

struct FlyerState {
    int kind, side, team, group, air_slot, cargo, exact_path;
    int near_bases;
    std::uint32_t flags;
    D3DXVECTOR3 position, center, fire_target;
    D3DXVECTOR2 target;
    float radius, health, max_health;
    float angle, angle_sin, angle_cos, speed, yaw, pitch;
    float engine_target, yaw_target, pitch_target;
    float path_progress, path_length, path_inverse_length, path_bearing;
    std::array<D3DXVECTOR3, 4> path;
    D3DXVECTOR3 cargo_forward, cargo_up, cargo_up_back;
    float cargo_angle, cargo_mass;
    std::vector<FlyerUnitState> units;
    std::vector<int> spatial_groups;
};

bool valid_flyer(const FlyerState &state);
std::optional<std::string> encode_flyer(const FlyerState &state);
std::optional<FlyerState> decode_flyer(std::string_view bytes);

} // namespace BattleSnapshot
