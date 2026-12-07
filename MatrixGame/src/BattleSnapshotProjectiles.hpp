// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include <d3dx9math.h>

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

enum EWeapon : unsigned int;

namespace BattleSnapshot {

struct ProjectileSource {
    int owner_id, weapon_slot, skip_owner;
    // Slot -1 identifies a retained weapon. Its owner may still exist as a wreck.
    int retired_side;
    D3DXVECTOR3 retired_aim;
    bool operator==(const ProjectileSource &) const = default;
};

struct PlasmaProjectile {
    ProjectileSource source;
    float remaining;
    D3DXVECTOR3 position, direction, end;
    bool operator==(const PlasmaProjectile &) const = default;
};

struct ShellProjectile {
    ProjectileSource source;
    EWeapon weapon;
    int side;
    float time, distance, max_distance, retired_range;
    D3DXVECTOR3 start, position, velocity, target;
    bool operator==(const ShellProjectile &) const = default;
};

struct MissileProjectile {
    ProjectileSource source;
    EWeapon weapon;
    int side, target_id, target_kind, burnt;
    float time, seek_at, reach, retired_range;
    D3DXVECTOR3 start, position, velocity, target;
    bool operator==(const MissileProjectile &) const = default;
};

struct BombProjectile {
    ProjectileSource source;
    int side, point_count;
    float time, progress, speed, next_smoke;
    D3DXVECTOR3 position;
    std::array<D3DXVECTOR3, 5> points;
    bool operator==(const BombProjectile &) const = default;
};

struct BlastProjectile {
    int owner_id, side; // Side -1 identifies a purely visual wave.
    std::uint32_t light;
    float time_left, inverse_lifetime, radius;
    D3DXVECTOR3 position, rotation;
    bool operator==(const BlastProjectile &) const = default;
};

struct FlamePuffState {
    float time, seek_at, smoke_at;
    D3DXVECTOR3 position, direction, velocity;
    int broken;
    std::uint32_t signs;
    bool operator==(const FlamePuffState &) const = default;
};

struct FlameProjectile {
    ProjectileSource source;
    float lifetime;
    int emitting;
    // The effect updates the newest puff first.
    std::vector<FlamePuffState> puffs;
    bool operator==(const FlameProjectile &) const = default;
};

struct RepairParticleState {
    float time, step;
    bool operator==(const RepairParticleState &) const = default;
};

struct RepairProjectile {
    ProjectileSource source;
    int target; // -1 when the beam still holds the core of a deleted patient.
    std::uint32_t flags;
    float time, seek_at, spawn_at, radius, amplitude, transition;
    D3DXVECTOR3 position, direction;
    std::vector<D3DXVECTOR3> target_curve;
    std::vector<RepairParticleState> particles;
    bool operator==(const RepairProjectile &) const = default;
};

// Keep the map's effect order, including interactions between projectile types.
using Projectile = std::variant<PlasmaProjectile, ShellProjectile, MissileProjectile, BombProjectile, BlastProjectile,
                                FlameProjectile, RepairProjectile>;

bool valid_projectile(const PlasmaProjectile &projectile);
bool valid_projectile(const ShellProjectile &projectile);
bool valid_projectile(const MissileProjectile &projectile);
bool valid_projectile(const BombProjectile &projectile);
bool valid_projectile(const BlastProjectile &projectile);
bool valid_projectile(const FlameProjectile &projectile);
bool valid_projectile(const RepairProjectile &projectile);
std::optional<std::vector<Projectile>> capture_projectiles();
bool restore_projectiles(std::span<const Projectile> projectiles);
std::optional<std::string> encode_projectiles(std::span<const Projectile> projectiles);
std::optional<std::vector<Projectile>> decode_projectiles(std::string_view bytes);

} // namespace BattleSnapshot
