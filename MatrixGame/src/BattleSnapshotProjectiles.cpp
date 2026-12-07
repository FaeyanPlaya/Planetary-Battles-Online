// MatrixGame - licensed under GPLv2 or any later version.
#include "BattleSnapshotProjectiles.hpp"
#include "Commands.hpp"
#include "MatrixMap.hpp"
#include "Effects/MatrixEffectBigBoom.hpp"
#include "Effects/MatrixEffectFirePlasma.hpp"
#include "Effects/MatrixEffectFlame.hpp"
#include "Effects/MatrixEffectMovingObject.hpp"
#include "Effects/MatrixEffectRepair.hpp"
#include <stupid_logger.hpp>

#include <type_traits>
#include <unordered_set>

namespace BattleSnapshot {

std::optional<std::vector<Projectile>> capture_projectiles() {
    if (!g_MatrixMap || g_MatrixMap->m_EffectsInTakt) return std::nullopt;
    std::vector<Projectile> projectiles;
    const auto capture = [&projectiles](auto &effect, auto state, std::string_view kind) {
        const bool captured = effect.CaptureProjectile(state);
        if (!captured || !valid_projectile(state)) {
            lgr.warning("Snapshot projectile {} {}")(kind, captured ? "has invalid state" : "could not be captured");
            return false;
        }
        projectiles.push_back(std::move(state));
        return true;
    };
    for (auto *effect = g_MatrixMap->m_EffectsFirst; effect; effect = effect->m_Next) {
        if (effect->IsDIP()) continue;
        if (effect->GetType() == EFFECT_FIRE_PLASMA) {
            if (!capture(*static_cast<CMatrixEffectFirePlasma *>(effect), PlasmaProjectile{}, "plasma"))
                return std::nullopt;
        }
        else if (effect->GetType() == EFFECT_BIG_BOOM) {
            if (!capture(*static_cast<CMatrixEffectBigBoom *>(effect), BlastProjectile{}, "shockwave"))
                return std::nullopt;
        }
        else if (effect->GetType() == EFFECT_FLAME) {
            if (!capture(*static_cast<CMatrixEffectFlame *>(effect), FlameProjectile{}, "flame"))
                return std::nullopt;
        }
        else if (effect->GetType() == EFFECT_REPAIR) {
            if (!capture(*static_cast<CMatrixEffectRepair *>(effect), RepairProjectile{}, "repair"))
                return std::nullopt;
        }
        else if (effect->GetType() == EFFECT_MOVING_OBJECT) {
            auto *moving = static_cast<CMatrixEffectMovingObject *>(effect);
            if (moving->IsShell()) {
                if (!capture(*moving, ShellProjectile{}, "shell")) return std::nullopt;
            }
            else if (moving->IsMissile()) {
                if (!capture(*moving, MissileProjectile{}, "missile")) return std::nullopt;
            }
            else if (moving->IsBomb()) {
                if (!capture(*moving, BombProjectile{}, "bomb")) return std::nullopt;
            }
        }
    }
    return projectiles;
}

bool restore_projectiles(std::span<const Projectile> projectiles) {
    if (!g_MatrixMap || g_MatrixMap->m_EffectsInTakt || projectiles.size() > MAX_EFFECTS_COUNT)
        return false;
    std::size_t simulation = 0;
    for (auto *effect = g_MatrixMap->m_EffectsFirst; effect; effect = effect->m_Next)
        if (!effect->IsCosmetic()) ++simulation;
    if (simulation + projectiles.size() > MAX_EFFECTS_COUNT) return false;

    struct Binding { CMatrixEffectWeapon *weapon; CMatrixMapStatic *object; };
    std::vector<Binding> bindings;
    bindings.reserve(projectiles.size());
    std::unordered_set<CMatrixEffectWeapon *> linked_weapons;
    for (const auto &projectile : projectiles) {
        const bool bound = std::visit([&](const auto &state) {
            if (!valid_projectile(state)) return false;
            using State = std::decay_t<decltype(state)>;
            if constexpr (std::is_same_v<State, BlastProjectile>) {
                auto *owner = state.owner_id ? Commands::find(state.owner_id) : nullptr;
                bindings.push_back({nullptr, owner});
                return state.owner_id == 0 || owner != nullptr;
            }
            else {
                auto type = WEAPON_PLASMA;
                if constexpr (std::is_same_v<State, BombProjectile>) type = WEAPON_BOMB;
                else if constexpr (std::is_same_v<State, FlameProjectile>) type = WEAPON_FLAMETHROWER;
                else if constexpr (std::is_same_v<State, RepairProjectile>) type = WEAPON_REPAIR;
                else if constexpr (!std::is_same_v<State, PlasmaProjectile>) type = state.weapon;
                const auto &source = state.source;
                auto *weapon = source.weapon_slot >= 0 ? CMatrixEffectWeapon::FindProjectileWeapon(source, type) : nullptr;
                if (source.weapon_slot >= 0 && !weapon) return false;
                if (source.weapon_slot == -1 && source.owner_id) {
                    auto *owner = Commands::find(source.owner_id);
                    if (!owner || !((owner->IsRobot() && !owner->IsLiveRobot()) ||
                                    (owner->IsCannon() && !owner->IsLiveCannon()))) return false;
                }
                if constexpr (std::is_same_v<State, FlameProjectile>) {
                    if (weapon && (!CMatrixEffectFlame::CanBindSnapshot(*weapon) || !linked_weapons.insert(weapon).second))
                        return false;
                }
                CMatrixMapStatic *target = nullptr;
                if constexpr (std::is_same_v<State, MissileProjectile>) {
                    if (state.target_id) {
                        target = Commands::find(state.target_id);
                        if (!target || target->GetObjectType() != state.target_kind) return false;
                    }
                }
                else if constexpr (std::is_same_v<State, RepairProjectile>) {
                    if (!weapon || !CMatrixEffectRepair::CanBindSnapshot(*weapon) || !linked_weapons.insert(weapon).second)
                        return false;
                    if (state.target > 0) {
                        target = Commands::find(state.target);
                        if (!target || (!target->IsUnit() && !target->IsBuilding())) return false;
                    }
                }
                bindings.push_back({weapon, target});
                return true;
            }
        }, projectile);
        if (!bound) return false;
    }
    for (std::size_t i = 0; i < projectiles.size(); ++i) {
        const bool restored = std::visit([&](const auto &state) {
            const auto &binding = bindings[i];
            using State = std::decay_t<decltype(state)>;
            if constexpr (std::is_same_v<State, BlastProjectile>)
                return CMatrixEffectBigBoom::RestoreProjectile(state, binding.object) != nullptr;
            else if constexpr (std::is_same_v<State, FlameProjectile>)
                return CMatrixEffectFlame::RestoreProjectile(state, binding.weapon) != nullptr;
            else if constexpr (std::is_same_v<State, RepairProjectile>)
                return CMatrixEffectRepair::RestoreProjectile(state, *binding.weapon, binding.object) != nullptr;
            else if constexpr (std::is_same_v<State, MissileProjectile>)
                return CMatrixEffectMovingObject::RestoreProjectile(state, binding.weapon, binding.object) != nullptr;
            else if constexpr (std::is_same_v<State, ShellProjectile> || std::is_same_v<State, BombProjectile>)
                return CMatrixEffectMovingObject::RestoreProjectile(state, binding.weapon) != nullptr;
            else
                return CMatrixEffectFirePlasma::RestoreProjectile(state, binding.weapon) != nullptr;
        }, projectiles[i]);
        if (!restored) return false;
    }
    return true;
}

} // namespace BattleSnapshot
