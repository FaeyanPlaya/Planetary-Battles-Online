// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "BattleSnapshotRobot.hpp"

namespace BattleSnapshot {

struct WreckFragment {
    D3DXMATRIX matrix;
    D3DXVECTOR3 position, velocity, rotation;
    float ttl;
    int time, time_next, frame, model_frame, animation, looped;
};

struct WreckState {
    int parent, base_time;
    std::uint32_t flags;
    int ablaze_ms, shorted_ms;
    float health, max_health, radius;
    D3DXVECTOR3 center;
    D3DXMATRIX matrix;
    std::vector<WreckFragment> fragments;
};

struct RobotWreck {
    RobotAssembly model;
    WreckState wreck;
};

struct CannonWreck {
    int model, side, place, dismantled;
    D3DXVECTOR2 position;
    float angle, height_offset;
    WreckState wreck;
};

bool valid_wreck(const WreckState &wreck, std::size_t max_fragments);
std::optional<std::string> encode_wreck(const WreckState &wreck);
std::optional<WreckState> decode_wreck(std::string_view bytes, std::size_t max_fragments);
bool valid_cannon_wreck(const CannonWreck &wreck);
std::optional<std::string> encode_cannon_wreck(const CannonWreck &wreck);
std::optional<CannonWreck> decode_cannon_wreck(std::string_view bytes);

WreckFragment capture_fragment(const CVectorObjectAnim &graph, const D3DXMATRIX &matrix, float ttl);
bool valid_fragment_model(const WreckFragment &fragment, CVectorObjectAnim &graph);
void restore_fragment_model(const WreckFragment &fragment, CVectorObjectAnim &graph, D3DXMATRIX &matrix);

inline constexpr std::uint32_t wreck_flags = OBJECT_STATE_INVISIBLE | OBJECT_STATE_TRACE_INVISIBLE |
    OBJECT_STATE_INVULNERABLE | OBJECT_STATE_SPECIAL | OBJECT_STATE_ABLAZE | OBJECT_STATE_SHORTED;

} // namespace BattleSnapshot
