// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include <d3dx9math.h>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace BattleSnapshot {

struct SpawnerSmoke {
    float ttl, puff_ttl, spawn_time, speed;
    std::uint32_t color;
    int intense;
};

struct SpawnerFire {
    float ttl, puff_ttl, spawn_time, speed, dispersion;
    int intense;
};

struct SpawnerSound {
    float pan_left, pan_right, volume_near, volume_far, attenuation;
    std::u16string name;
};

struct SpawnerLightning {
    float ttl, width, dispersion;
    std::uint32_t color;
    int pair;
};

struct EffectSpawnerState {
    int min_period, max_period, next, expires;
    // The map-object slot, or -1 before binding or -2 for landscape.
    int under;
    D3DXVECTOR3 position;
    std::variant<SpawnerSmoke, SpawnerFire, SpawnerSound, SpawnerLightning> effect;
};

std::optional<std::string> encode_effect_spawners(std::span<const EffectSpawnerState> states,
                                                  std::size_t map_objects);
std::optional<std::vector<EffectSpawnerState>> decode_effect_spawners(std::string_view bytes,
                                                                      std::size_t map_objects);

} // namespace BattleSnapshot
