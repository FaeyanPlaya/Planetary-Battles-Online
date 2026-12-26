// MatrixGame - licensed under GPLv2 or any later version.
#include "OrderQueue.hpp"

#include "MatrixMap.hpp"
#include "MatrixRobot.hpp"
#include "MatrixObjectBuilding.hpp"
#include "MatrixSide.hpp"
#include "Mods.hpp"
#include "BattleNotice.hpp"
#include "GameLanguage.hpp"
#include "Effects/MatrixEffect.hpp"
#include "random.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <sstream>

namespace {

constexpr auto no_shot_started = std::numeric_limits<std::uint64_t>::max();
constexpr auto salvo_complete = no_shot_started - 1;

bool ground_attack(const Commands::Command &order) {
    return order.type == Commands::Type::Attack && order.target == 0;
}

bool offensive_weapon(const SBotWeapon &weapon) {
    return weapon.IsEffectPresent() && weapon.m_On && weapon.GetWeaponType() != WEAPON_REPAIR &&
           weapon.GetWeaponType() != WEAPON_BIGBOOM;
}

bool can_fire(const CMatrixRobotAI &robot, float distance_squared) {
    for (int i = 0; i < robot.GetWeaponsCnt(); ++i) {
        const auto &weapon = robot.GetWeapon(i);
        if (offensive_weapon(weapon) && distance_squared <= POW2(weapon.GetWeaponDist()))
            return true;
    }
    return false;
}

bool FiredSalvo(const CMatrixRobotAI &robot, std::uint64_t baseline) {
    return baseline == salvo_complete ||
           (baseline != no_shot_started && robot.OffensiveFireCount() != baseline);
}

} // namespace

bool OrderQueue::IsManual(Commands::Type type) {
    using enum Commands::Type;
    return type == Move || type == Attack || type == Capture || type == Repair || type == Bomb || type == Stop;
}

bool OrderQueue::IsAutomatic(Commands::Type type) {
    using enum Commands::Type;
    return type == AutoAttack || type == AutoCapture || type == AutoDefence || type == Patrol;
}

CMatrixRobotAI *OrderQueue::FindRobot(int side, int id) {
    auto *object = Commands::find(id);
    return object && object->IsLiveRobot() && object->GetSide() == side && !object->AsRobot()->IsDriven()
        ? object->AsRobot() : nullptr;
}

void OrderQueue::ReplaceRecipients(std::span<const int> units) {
    if (m_Orders.empty() || units.empty())
        return;
    const std::set<int> replaced(units.begin(), units.end());
    for (auto &entry : m_Orders)
        std::erase_if(entry.recipients, [&](const auto &unit) { return replaced.contains(unit.id); });
    std::erase_if(m_Orders, [](const auto &entry) { return entry.recipients.empty(); });
}

void OrderQueue::Suspend() {
    // Shot counts may change under AI control. Retain the completed salvos, then take fresh baselines on return.
    for (auto &entry : m_Orders) {
        if (!entry.started || !ground_attack(entry.command))
            continue;
        for (auto &member : entry.recipients) {
            const auto *robot = FindRobot(entry.command.side, member.id);
            member.fire_count = robot && FiredSalvo(*robot, member.fire_count) ? salvo_complete : no_shot_started;
        }
    }
}

void OrderQueue::Resume() {
    for (auto &entry : m_Orders)
        entry.started = false;
}

void OrderQueue::Submit(Commands::Command command, CMatrixSideUnit &side) {
    if (m_Orders.size() >= max_orders)
        return;
    Entry entry{std::move(command), false, {}};
    std::set<int> unique;
    for (const int id : entry.command.units)
        if (unique.insert(id).second)
            entry.recipients.push_back({id});
    if (entry.recipients.empty())
        return;
    entry.command.units.clear();
    m_Orders.push_back(std::move(entry));
    StartReady(side);
    const auto &accepted = m_Orders.back();
    const auto &order = accepted.command;
    if (order.params.size() < 2 || order.params[1] != append_param || !side.IsLocalSide() ||
        order.pilot != Commands::local_pilot() || g_MatrixMap->IsSpectating())
        return;
    BattleNotice::show_own(GameLanguage::russian() ? L"Приказ добавлен в очередь" : L"Order added to queue");
    // Immediate orders already show their actual destinations in PGShowPlace.
    if (accepted.started || order.type == Commands::Type::Stop)
        return;
    std::vector<CMatrixRobotAI *> robots;
    for (const auto &member : accepted.recipients)
        if (auto *robot = FindRobot(order.side, member.id))
            robots.push_back(robot);
    random::CosmeticScope cosmetic;
    if (order.type == Commands::Type::Capture) {
        auto *target = Commands::find(order.target);
        if (target && target->IsLiveBuilding()) {
            const auto &p = target->AsBuilding()->m_Pos;
            CMatrixEffect::CreateMoveto({p.x, p.y, g_MatrixMap->GetZ(p.x, p.y) + 2.f});
        }
        return;
    }
    for (const auto &point : side.FormationState().Preview(side, robots, order)) {
        const float x = GLOBAL_SCALE_MOVE * (point.x + ROBOT_MOVECELLS_PER_SIZE / 2);
        const float y = GLOBAL_SCALE_MOVE * (point.y + ROBOT_MOVECELLS_PER_SIZE / 2);
        CMatrixEffect::CreateMoveto({x, y, g_MatrixMap->GetZ(x, y)});
    }
}

void OrderQueue::StartReady(CMatrixSideUnit &side) {
    std::set<int> preceding;
    for (auto &entry : m_Orders) {
        bool blocked = false;
        for (const auto &robot : entry.recipients)
            blocked |= !preceding.insert(robot.id).second;
        if (entry.started || blocked)
            continue;

        auto command = entry.command;
        for (const auto &recipient : entry.recipients) {
            if (FindRobot(command.side, recipient.id))
                command.units.push_back(recipient.id);
        }
        entry.started = true;
        const bool waits_for_target = command.type == Commands::Type::Capture ||
                                      command.type == Commands::Type::Repair ||
                                      (command.type == Commands::Type::Attack && command.target != 0);
        if (!command.units.empty() && (!waits_for_target || !Finished(entry)))
            side.ExecuteImmediateCommand(command);
        if (ground_attack(command))
            FireAtPoint(entry);
    }
}

bool OrderQueue::Finished(const Entry &entry) {
    using enum Commands::Type;
    const auto &command = entry.command;
    auto *target = Commands::find(command.target);
    switch (command.type) {
    case Capture:
        return !target || !target->IsLiveBuilding() || target->GetSide() == command.side;
    case Repair:
        if (!target || !target->IsLive() || target->GetSide() != command.side || !target->NeedRepair())
            return true;
        break;
    case Attack:
        if (command.target != 0) {
            return !target || (!target->IsLive() &&
                !(Mods::switches().objective_attack && target->GetObjectType() == OBJECT_TYPE_MAPOBJECT &&
                  static_cast<CMatrixMapObject *>(target)->IsAttackObjective()));
        }
        break;
    case Stop:
        return true;
    default:
        break;
    }

    for (const auto &member : entry.recipients) {
        const auto *robot = FindRobot(command.side, member.id);
        if (!robot)
            continue;
        if (command.type == Move) {
            if (!robot->PLIsInPlace() ||
                (Mods::switches().formations && !g_MatrixMap->GetSideById(command.side)->FormationState()
                                                          .IsAtFinalLeg(robot->GetGroupLogic())))
                return false;
        }
        if (command.type == Bomb && robot->HaveBomb())
            return false;
        if (command.type == Repair && robot->HaveRepair())
            return false;
        if (ground_attack(command) && can_fire(*robot, 0) && !FiredSalvo(*robot, member.fire_count))
            return false;
    }
    return true;
}

void OrderQueue::FireAtPoint(Entry &entry) {
    const auto &command = entry.command;
    const D3DXVECTOR3 aim(command.x, command.y, g_MatrixMap->GetZ(command.x, command.y));
    for (auto &member : entry.recipients) {
        auto *robot = FindRobot(command.side, member.id);
        if (!robot)
            continue;
        if (FiredSalvo(*robot, member.fire_count)) {
            member.fire_count = salvo_complete;
            robot->StopFire();
            continue;
        }
        const auto delta = aim - robot->GetGeoCenter();
        if (can_fire(*robot, D3DXVec3LengthSq(&delta))) {
            if (member.fire_count == no_shot_started)
                member.fire_count = robot->OffensiveFireCount();
            robot->Fire(aim, ROBOT_FIRE_GROUND);
        }
    }
}

void OrderQueue::Advance(CMatrixSideUnit &side) {
    for (auto &entry : m_Orders)
        std::erase_if(entry.recipients, [&](const auto &member) { return !FindRobot(side.m_Id, member.id); });
    std::erase_if(m_Orders, [](const auto &entry) { return entry.recipients.empty(); });

    std::erase_if(m_Orders, [&](auto &entry) {
        if (!entry.started)
            return false;
        if (!Finished(entry)) {
            if (ground_attack(entry.command))
                FireAtPoint(entry);
            return false;
        }
        if (ground_attack(entry.command)) {
            Commands::Command stop;
            stop.side = side.m_Id;
            stop.type = Commands::Type::Stop;
            for (const auto &member : entry.recipients)
                stop.units.push_back(member.id);
            stop.params = {1};
            side.ExecuteImmediateCommand(stop);
        }
        return true;
    });
    StartReady(side);
}

std::string OrderQueue::Save() const {
    std::ostringstream out;
    out << "1\n";
    for (const auto &entry : m_Orders) {
        auto command = entry.command;
        out << int(entry.started);
        for (const auto &recipient : entry.recipients) {
            command.units.push_back(recipient.id);
            out << ' ' << recipient.fire_count;
        }
        out << '\n' << Commands::to_line(command) << '\n';
    }
    return out.str();
}

std::optional<OrderQueue> OrderQueue::Load(std::string_view bytes, int side, int last_sim_id) {
    OrderQueue queue;
    std::istringstream input{std::string(bytes)};
    std::set<int> preceding;
    std::string counts, line;
    if (!std::getline(input, line) || line != "1")
        return std::nullopt;
    while (std::getline(input, counts)) {
        if (!std::getline(input, line) || queue.m_Orders.size() >= max_orders)
            return std::nullopt;
        Entry entry;
        if (!Commands::from_line(line, entry.command) || !IsManual(entry.command.type) ||
            entry.command.side != side || entry.command.units.empty() || entry.command.target < 0 ||
            entry.command.target > last_sim_id || !std::isfinite(entry.command.x) || !std::isfinite(entry.command.y) ||
            std::abs(entry.command.x) > 1e6f || std::abs(entry.command.y) > 1e6f)
            return std::nullopt;
        std::istringstream state(counts);
        if (!(state >> entry.started))
            return std::nullopt;
        std::set<int> unique;
        for (const int id : entry.command.units) {
            std::uint64_t fire_count = 0;
            if (id <= 0 || id > last_sim_id || !unique.insert(id).second ||
                (!preceding.insert(id).second && entry.started) || !(state >> fire_count))
                return std::nullopt;
            entry.recipients.push_back({id, fire_count});
        }
        state >> std::ws;
        if (!state.eof())
            return std::nullopt;
        entry.command.units.clear();
        queue.m_Orders.push_back(std::move(entry));
    }
    return queue;
}
