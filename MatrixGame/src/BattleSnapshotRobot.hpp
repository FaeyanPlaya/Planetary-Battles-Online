// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "MatrixRobot.hpp"

#include <string>
#include <string_view>

namespace BattleSnapshot {

struct RobotPart {
    std::uint32_t type, kind;
    int slot, mount;
    std::uint32_t inverted;
    bool operator==(const RobotPart &) const = default;
};

// Construction data applies to both map-owned robots and detached queue items.
// The caller binds the base and registers the object before restoring live orders.
struct RobotAssembly {
    int side, team, logic_group;
    std::uint32_t state, flags;
    float hit_points, max_hit_points, self_repair;
    D3DXVECTOR2 position;
    D3DXVECTOR3 forward, hull_forward;
    std::vector<RobotPart> parts;
    bool operator==(const RobotAssembly &) const = default;
};

inline constexpr std::uint32_t robot_assembly_flags =
    ROBOT_CRAZY | ROBOT_FLAG_DISABLE_MANUAL | ROBOT_FLAG_INPOSITION | ROBOT_MUST_DIE_FLAG |
    ROBOT_CAPTURE_INFORMED | OBJECT_STATE_TRACE_INVISIBLE | OBJECT_STATE_INVULNERABLE;

bool valid_robot_assembly(const RobotAssembly &assembly);
std::optional<std::string> encode_robot_assembly(const RobotAssembly &assembly);
std::optional<RobotAssembly> decode_robot_assembly(std::string_view bytes);

struct RobotAirState {
    int carrier;
    D3DXMATRIX matrix;
    D3DXVECTOR3 center;
    float radius, falling_speed;
};

bool valid_robot_air(const RobotAirState &state);

struct RobotPoseUnit {
    D3DXMATRIX matrix, inverse;
    CVectorObjectAnim::State animation;
    float angle, next_animation_time;
};

struct RobotPose {
    D3DXMATRIX matrix, inverse;
    D3DXVECTOR3 center, bounds_min, bounds_max;
    D3DXVECTOR2 linked_foot;
    float radius, max_speed;
    int animation, bounds_time, linked_frame, base_time;
    std::uint32_t dirty_transform, flags;
    std::vector<RobotPoseUnit> units;
};

inline constexpr std::uint32_t robot_pose_flags = ROBOT_FLAG_MOVING_BACK | ROBOT_FLAG_COLLISION |
    ROBOT_FLAG_ONWATER | ROBOT_FLAG_LINKED | ROBOT_FLAG_ROT_LEFT | ROBOT_FLAG_ROT_RIGHT;
inline constexpr std::uint32_t robot_pose_dirty = MR_Matrix | MR_Rotate | MR_Pos;

bool valid_robot_pose(const RobotPose &pose);
std::optional<std::string> encode_robot_pose(const RobotPose &pose);
std::optional<RobotPose> decode_robot_pose(std::string_view bytes);

struct RobotRecord {
    int sim_id;
    RobotMotionState motion;
    std::vector<RobotOrderState> orders;
    std::optional<RobotAirState> air{};
};

// The terrain and referenced entities are checked by the simulation on restore.
std::optional<std::string> encode_robot(const RobotRecord &robot);
std::optional<RobotRecord> decode_robot(std::string_view bytes, int zone_count);

} // namespace BattleSnapshot
