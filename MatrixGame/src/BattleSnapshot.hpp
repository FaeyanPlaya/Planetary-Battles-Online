// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "random_snapshot.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace BattleSnapshot {

inline constexpr std::size_t max_bytes = 32u << 20;

struct Identity {
    std::string battle, build, data, map;
    bool operator==(const Identity &) const = default;
};

struct Boundary {
    std::uint32_t turn, time_ms, turn_ms, step_ms;
};

enum class SectionKind : std::uint32_t {
    map = 1, sides, objects, effects, mods, object_roster, robot_assembly, player_groups, effect_spawners, spatial_groups,
    side_tactics, order_queues, formations
};

struct Section {
    SectionKind kind;
    std::string bytes;
};

struct Snapshot {
    Identity identity;
    Boundary boundary;
    random::SimulationState rng;
    std::uint32_t next_sim_id; // Last allocated ID, as stored by CMatrixMapStatic.
    std::vector<Section> sections;
};

struct ObjectIdentity {
    std::uint32_t type, sim_id;
    std::uint64_t collision_id;
    bool operator==(const ObjectIdentity &) const = default;
};

struct ProductionQueue {
    std::uint32_t building_slot, elapsed_ms;
    std::vector<std::uint32_t> items;
    bool operator==(const ProductionQueue &) const = default;
};

struct ObjectRoster {
    std::uint32_t last_sim_id;
    std::uint64_t last_collision_id;
    // Map-owned objects come first. Queued robots follow in queue order.
    std::uint32_t map_object_count;
    std::vector<ObjectIdentity> objects;
    std::vector<std::uint32_t> logic_order;
    std::vector<ProductionQueue> production;
    bool operator==(const ObjectRoster &) const = default;
};

bool valid_object_roster(const ObjectRoster &roster);
std::optional<std::string> encode_object_roster(const ObjectRoster &roster);
std::optional<ObjectRoster> decode_object_roster(std::string_view bytes, std::uint32_t last_sim_id);

// The envelope validates structure and match identity. Section readers must
// validate their own data and confirm restore coverage before applying anything.
std::optional<std::string> encode(const Snapshot &snapshot);
std::optional<Snapshot> decode(std::string_view bytes, const Identity &expected);
std::optional<std::string> compress(std::string_view envelope);
std::optional<Snapshot> decode_compressed(std::string_view bytes, const Identity &expected);

} // namespace BattleSnapshot
