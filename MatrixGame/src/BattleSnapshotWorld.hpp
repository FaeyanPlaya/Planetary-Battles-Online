// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "BattleSnapshot.hpp"
#include "BattleSnapshotCombat.hpp"
#include "MatrixLogic.hpp"

#include <array>
#include <span>

namespace BattleSnapshot {

inline constexpr std::uint32_t map_simulation_flags =
    MMFLAG_MEGABUSTALREADY | MMFLAG_ROBOT_IN_POSITION | MMFLAG_DISABLEINSHORE_BUILD |
    MMFLAG_AUTOMATIC_MODE | MMFLAG_FULLAUTO | MMFLAG_TERRON_DEAD | MMFLAG_TERRON_ONMAP | MMFLAG_SPECIAL_BROKEN |
    terron_side_mask;

struct MapClock {
    int time_ms, next_side_tick, last_gather, status_check, remaining_objectives;
    std::uint32_t flags, absent_sides, human_sides;
    std::array<int, CMatrixMap::SIDE_SLOTS> maintenance;
    std::vector<std::uint8_t> under_fire;
    bool operator==(const MapClock &) const = default;
};

struct PilotInput {
    int pilot, object, keys, aim_time;
    D3DXVECTOR3 aim;
    D3DXVECTOR2 aim_rate;
    float robot_max_speed;
    bool operator==(const PilotInput &) const = default;
};

struct SideEconomy {
    int side, status, robots, income_multiplier, last_bomb_time;
    int waiting_design, last_design, previous_design, third_design;
    std::array<int, MAX_RESOURCES> resources;
    std::array<int, MAX_STATISTICS> statistics;
    std::vector<PilotInput> pilots{};
    bool operator==(const SideEconomy &) const = default;
};

struct BuildingState {
    int kind, angle, side, state;
    D3DXVECTOR2 position;
    float floor, hit_points, max_hit_points;
    std::uint32_t flags, capture_color;
    int resource_elapsed, capture_left, capture_erase, capture_paint, capture_seek, capture_request;
    int capturer_id, capture_points, color_ready, under_attack;
    int rally_side;
    D3DXVECTOR2 rally;
    int turret_count;
    int next_explosion, next_explosion_sound;
    std::vector<int> turret_slots;
    int repair_idle = 0;
    std::array<std::optional<WeaponTiming>, 2> repair_weapons{};
    bool operator==(const BuildingState &) const = default;
};

struct MapPropState {
    int uid, model, behavior;
    int ruin_kind, ruin_angle, ruin_overlay;
    std::uint32_t flags;
    D3DXVECTOR3 position, angles;
    float scale;
    int ablaze_ms, next_effect, next_sound, burn_time, burn_opacity;
    int health, max_health, animation_state;
    int nearby_state, spawned_robot, photo, photo_time;
    float seek_radius;
    int time, time_next, frame, model_frame, animation, looped;
    bool operator==(const MapPropState &) const = default;
};

inline constexpr std::uint32_t map_prop_flags =
    OBJECT_STATE_ABLAZE | OBJECT_STATE_INVISIBLE | OBJECT_STATE_TRACE_INVISIBLE | OBJECT_STATE_BURNED |
    OBJECT_STATE_SPECIAL | OBJECT_STATE_TERRON_EXPL | OBJECT_STATE_TERRON_EXPL1 | OBJECT_STATE_TERRON_EXPL2;

bool valid_map_prop(const MapPropState &prop);
std::optional<std::string> encode_map_prop(const MapPropState &prop);
std::optional<MapPropState> decode_map_prop(std::string_view bytes);

struct QueuedCannon {
    int model, side, place, next_think;
    D3DXVECTOR2 position;
    float angle, height_offset, hit_points, max_hit_points;
    bool operator==(const QueuedCannon &) const = default;
};

bool valid_queued_cannon(const QueuedCannon &cannon);
std::optional<std::string> encode_queued_cannon(const QueuedCannon &cannon);
std::optional<QueuedCannon> decode_queued_cannon(std::string_view bytes);

struct RoadStep {
    int road, junction; // -1 is a null road at the start of a route.
    bool operator==(const RoadStep &) const = default;
};

struct RoadAlternative {
    int distance;
    std::vector<RoadStep> steps;
    bool operator==(const RoadAlternative &) const = default;
};

struct RoadRoute {
    int start = -1;
    int end = -1;
    std::vector<RoadAlternative> alternatives;
    bool operator==(const RoadRoute &) const = default;
};

struct TeamTactics {
    SMatrixTeam team{};
    RoadRoute route;
};

struct SideTactics {
    int last_high_level, last_tactical, last_regroup, last_under_fire, next_opponent, opponent;
    float strength;
    std::vector<SMatrixLogicGroup> groups;
    std::array<TeamTactics, MAX_TEAM_CNT> teams;
    std::vector<SMatrixLogicRegion> regions;
};

std::optional<std::string> encode_side_tactics(const SideTactics &state, int region_count);
std::optional<SideTactics> decode_side_tactics(std::string_view bytes, int region_count);

struct PlayerGroup {
    int index, order, robots, target, region;
    std::uint32_t flags;
    CPoint from, to;
    std::vector<int> regions;
    RoadRoute route;
    bool operator==(const PlayerGroup &) const = default;
};

inline constexpr std::uint32_t player_group_flags = 7; // war, show place, patrol return

bool valid_player_groups(std::span<const PlayerGroup> groups);
std::optional<std::vector<PlayerGroup>> capture_player_groups(const CMatrixSideUnit &side);
bool restore_player_groups(CMatrixSideUnit &side, std::span<const PlayerGroup> groups);
std::optional<std::string> encode_player_groups(std::span<const PlayerGroup> groups);
std::optional<std::vector<PlayerGroup>> decode_player_groups(std::string_view bytes);

inline constexpr std::uint32_t building_snapshot_flags =
    OBJECT_STATE_INVISIBLE | OBJECT_STATE_TRACE_INVISIBLE | OBJECT_STATE_INVULNERABLE |
    OBJECT_STATE_SPECIAL | BUILDING_CAPTURE_IN_PROGRESS | BUILDING_SPAWNBOT;

bool valid_map_clock(const MapClock &clock);
bool valid_side_economy(std::span<const SideEconomy> sides);
bool valid_building_state(const BuildingState &building);
std::optional<std::string> encode_map_clock(const MapClock &clock);
std::optional<MapClock> decode_map_clock(std::string_view bytes);
std::optional<std::string> encode_side_economy(std::span<const SideEconomy> sides);
std::optional<std::vector<SideEconomy>> decode_side_economy(std::string_view bytes);
std::optional<std::string> encode_building_state(const BuildingState &building);
std::optional<BuildingState> decode_building_state(std::string_view bytes);

} // namespace BattleSnapshot
