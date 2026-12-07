// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "BattleSnapshot.hpp"

#include <span>

namespace BattleSnapshot {

// Each record is length-prefixed. The containing section supplies the expected count.
std::optional<std::string> encode_scene_records(std::span<const std::string> records);
std::optional<std::vector<std::string_view>> decode_scene_records(std::string_view bytes, std::size_t count);

struct SpatialGroup {
    std::uint32_t index;
    float max_object_z, max_robot_z;
    bool has_base;
    std::vector<std::uint32_t> members;
};

struct SpatialState {
    std::vector<std::int32_t> near_bases;
    std::vector<SpatialGroup> groups;
};

std::optional<std::string> encode_spatial_state(const SpatialState &state, std::size_t group_count);
std::optional<SpatialState> decode_spatial_state(std::string_view bytes, std::size_t group_count,
                                                 std::size_t object_count);

} // namespace BattleSnapshot
