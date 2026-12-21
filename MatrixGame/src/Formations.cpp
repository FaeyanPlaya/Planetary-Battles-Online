// MatrixGame - licensed under GPLv2 or any later version.
#include "Formations.hpp"

#include "MatrixMap.hpp"
#include "MatrixObjectCannon.hpp"
#include "MatrixRobot.hpp"
#include "MatrixSide.hpp"
#include "Mods.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <sstream>

namespace {

constexpr int spacing = ROBOT_MOVECELLS_PER_SIZE + 1;
constexpr int max_offset = 1024;
constexpr int max_trail = MAX_ROBOTS * spacing;
constexpr int turns = 256;
const auto directions = [] {
    std::array<std::array<float, 2>, turns> table{};
    for (int i = 0; i < turns; ++i) {
        const double angle = 6.283185307179586 * i / turns;
        table[i] = {float(std::round(std::cos(angle) * 65536) / 65536),
                    float(std::round(std::sin(angle) * 65536) / 65536)};
    }
    return table;
}();

bool Placed(const Commands::Command *order) {
    return order && Mods::switches().formations && order->type == Commands::Type::Move &&
           order->params.size() == 4 && order->params[2] > 0 && order->params[2] <= MAX_ROBOTS &&
           order->params[3] >= 0 && order->params[3] < turns;
}

int Heading(float x, float y, int fallback = 0) {
    if (x == 0 && y == 0)
        return fallback;
    int direction = 0;
    float best = -1e20f;
    for (int i = 0; i < int(directions.size()); ++i) {
        const auto axis = directions[i];
        const float projection = x * axis[0] + y * axis[1];
        if (projection > best) {
            best = projection;
            direction = i;
        }
    }
    return direction;
}

CPoint Offset(const CPoint &center, int heading, int forward, int lateral) {
    const auto [x, y] = directions[heading];
    return CPoint(center.x + int(std::round(x * forward - y * lateral)),
                  center.y + int(std::round(y * forward + x * lateral)));
}

CPoint Cell(const CMatrixRobotAI &robot) { return CPoint(robot.GetMapPosX(), robot.GetMapPosY()); }

CPoint Center(std::span<CMatrixRobotAI *const> robots) {
    CPoint sum(0, 0);
    for (auto *robot : robots)
        sum += Cell(*robot);
    return CPoint(sum.x / int(robots.size()), sum.y / int(robots.size()));
}

// On a reversal, trailing slots relative to the leader can lie behind the
// entire squad. Keep the actual destinations until the front rank catches up.
// Near the goal the moving anchor would also overshoot the parking slots.
bool DeployDirectly(CPoint leader, CPoint center, CPoint goal, int direction) {
    const auto [x, y] = directions[direction];
    return (leader.x - center.x) * x + (leader.y - center.y) * y < 0 ||
           center.Dist2(goal) <= spacing * spacing * 4;
}

bool Overlap(const CPoint &a, const CPoint &b) {
    return std::abs(a.x - b.x) < ROBOT_MOVECELLS_PER_SIZE && std::abs(a.y - b.y) < ROBOT_MOVECELLS_PER_SIZE;
}

bool CanStand(const CMatrixRobotAI &robot, const CPoint &cell) {
    return g_MatrixMap->IsAbsenceWall(robot.m_Unit[0].u1.s1.m_Kind - 1, ROBOT_MOVECELLS_PER_SIZE, cell.x, cell.y);
}

bool Controlled(CMatrixSideUnit &side, CMatrixMapStatic *object) {
    return object && object->IsLiveRobot() && object->GetSide() == side.m_Id && !object->AsRobot()->IsDriven();
}

} // namespace

int Formations::Role(CMatrixRobotAI &robot) {
    if (robot.HaveRepair())
        return 3;
    if (robot.HaveBomb())
        return 0;
    return robot.FindWeapon(WEAPON_FLAMETHROWER) ? 1 : 2;
}

std::vector<Formations::Slot> Formations::Capture(std::span<CMatrixRobotAI *const> robots) {
    const auto center = Center(robots);
    D3DXVECTOR2 average(0, 0);
    for (const auto *robot : robots)
        average += D3DXVECTOR2(robot->m_Forward.x, robot->m_Forward.y);
    const auto [x, y] = directions[Heading(average.x, average.y)];
    std::vector<Slot> slots;
    for (auto *robot : robots) {
        auto delta = Cell(*robot);
        delta -= center;
        slots.push_back({std::clamp(int(std::round(delta.x * x + delta.y * y)), -max_offset, max_offset),
                         std::clamp(int(std::round(-delta.x * y + delta.y * x)), -max_offset, max_offset),
                         Role(*robot)});
    }
    return slots;
}

int Formations::Pack(const Slot &slot) {
    return (slot.role << 24) | ((slot.forward + max_offset) << 12) | (slot.lateral + max_offset);
}

std::optional<Formations::Slot> Formations::Unpack(int value) {
    const Slot slot{((value >> 12) & 4095) - max_offset, (value & 4095) - max_offset, value >> 24};
    if (slot.role < 0 || slot.role > 3 || slot.forward > max_offset || slot.lateral > max_offset)
        return std::nullopt;
    return slot;
}

std::vector<CMatrixRobotAI *> Formations::Selection(CMatrixSideUnit &side) {
    std::vector<CMatrixRobotAI *> units;
    if (const auto *group = side.GetCurGroup()) {
        for (auto *member = group->m_FirstObject; member; member = member->m_NextObject)
            if (auto *object = member->GetObject(); Controlled(side, object))
                units.push_back(object->AsRobot());
    }
    return units;
}

bool Formations::Issue(CMatrixSideUnit &side, Action action) {
    const auto robots = Selection(side);
    if (robots.size() < 2 || action == Action::Apply)
        return false;
    Commands::Command command;
    command.side = side.m_Id;
    command.type = Commands::Type::Formation;
    command.params = {int(action)};
    for (auto *robot : robots)
        command.units.push_back(robot->GetSimId());
    Commands::issue(std::move(command));
    return true;
}

void Formations::Execute(CMatrixSideUnit &side, const Commands::Command &command) {
    if (command.params.empty() || command.units.size() < 2 || command.units.size() > MAX_ROBOTS ||
        command.params.front() < int(Action::Remember) || command.params.front() > int(Action::Hold))
        return;
    const auto action = static_cast<Action>(command.params.front());
    const auto expected = action == Action::Apply ? command.units.size() + 1 : 1;
    if (command.params.size() != expected)
        return;
    std::vector<CMatrixRobotAI *> robots;
    std::vector<Slot> slots;
    std::set<int> unique;
    for (std::size_t i = 0; i < command.units.size(); ++i) {
        auto *object = Commands::find(command.units[i]);
        if (!Controlled(side, object) || !unique.insert(object->GetSimId()).second)
            continue;
        robots.push_back(object->AsRobot());
        if (action == Action::Apply) {
            const auto slot = Unpack(command.params[i + 1]);
            if (!slot) return;
            slots.push_back(*slot);
        }
    }
    if (robots.size() < 2)
        return;
    for (auto *robot : robots) {
        if (action == Action::Free) m_Free.insert(robot->GetSimId());
        else m_Free.erase(robot->GetSimId());
    }
    if (action == Action::Free || action == Action::Hold) return;
    for (auto &layout : m_Layouts)
        for (auto *robot : robots)
            layout.erase(robot->GetSimId());
    std::erase_if(m_Layouts, [](const auto &layout) { return layout.empty(); });
    if (action == Action::Remember)
        slots = Capture(robots);
    if (action == Action::Line || action == Action::Column || action == Action::Wedge) {
        slots = Slots(robots, action == Action::Column ? 1 : int(robots.size()));
        if (action == Action::Wedge) {
            for (int i = 0; i < int(slots.size()); ++i) {
                const int rank = (i + 1) / 2;
                slots[i].forward = (int(slots.size()) / 4 - rank) * spacing;
                slots[i].lateral = (i % 2 ? -rank : rank) * spacing;
            }
        }
    }
    if (action != Action::Reset) {
        Layout layout;
        for (std::size_t i = 0; i < robots.size(); ++i)
            layout.emplace(robots[i]->GetSimId(), slots[i]);
        m_Layouts.push_back(std::move(layout));
    }
    // Reassign the current destination without issuing a new player order.
    std::set<int> refreshed;
    for (const auto *robot : robots) {
        const int group = robot->GetGroupLogic();
        if (!m_Marches.contains(group) || !refreshed.insert(group).second ||
            side.m_PlayerGroup[group].Order() != mpo_MoveTo) continue;
        const auto members = GroupRobots(side, group);
        if (!std::ranges::all_of(members, [&](auto *r) { return unique.contains(r->GetSimId()); })) continue;
        const auto goal = m_Marches.at(group).goal;
        if (!BeginMove(side, group, goal, nullptr)) side.PGAssignPlacePlayer(group, goal);
    }
}

std::vector<CMatrixRobotAI *> Formations::GroupRobots(CMatrixSideUnit &side, int group) {
    std::vector<CMatrixRobotAI *> robots;
    for (auto *object = CMatrixMapStatic::GetFirstLogic(); object; object = object->GetNextLogic())
        if (Controlled(side, object) && object->AsRobot()->GetGroupLogic() == group)
            robots.push_back(object->AsRobot());
    return robots;
}

std::vector<Formations::Slot> Formations::Slots(std::vector<CMatrixRobotAI *> &robots, int width) const {
    for (const auto &layout : m_Layouts) {
        if (width || !std::ranges::all_of(robots, [&](const auto *robot) { return layout.contains(robot->GetSimId()); }))
            continue;
        std::ranges::sort(robots, [&](const auto *a, const auto *b) {
            const int one = layout.at(a->GetSimId()).forward, two = layout.at(b->GetSimId()).forward;
            if (one != two) return one > two;
            const auto ar = layout.at(a->GetSimId()).role, br = layout.at(b->GetSimId()).role;
            if (ar != br) return ar < br;
            if (a->GetMaxSpeed() != b->GetMaxSpeed()) return a->GetMaxSpeed() > b->GetMaxSpeed();
            return a->GetSimId() < b->GetSimId();
        });
        std::vector<Slot> slots;
        for (const auto *robot : robots)
            slots.push_back(layout.at(robot->GetSimId()));
        return slots;
    }
    std::ranges::sort(robots, [](auto *a, auto *b) {
        const int one = Role(*a), two = Role(*b);
        if (one != two) return one < two;
        if (a->GetMaxSpeed() != b->GetMaxSpeed()) return a->GetMaxSpeed() > b->GetMaxSpeed();
        return a->GetSimId() < b->GetSimId();
    });
    std::vector<Slot> slots;
    int row = 0;
    for (std::size_t i = 0; i < robots.size();) {
        const int role = Role(*robots[i]);
        auto end = i + 1;
        while (end < robots.size() && int(end - i) < (width ? width : 3) && (width || Role(*robots[end]) == role))
            ++end;
        const int lanes = int(end - i);
        for (int lane = 0; lane < lanes; ++lane) {
            const bool faster = robots[i + lane]->GetMaxSpeed() > robots[end - 1]->GetMaxSpeed();
            const int lateral = (2 * lane - lanes + 1) * spacing / 2;
            const bool stagger = !width && robots[i]->GetMaxSpeed() > robots[end - 1]->GetMaxSpeed();
            slots.push_back({-row * spacing + (stagger && faster ? 2 : 0),
                             stagger ? -lateral : lateral, Role(*robots[i + lane])});
        }
        i = end;
        ++row;
    }
    for (auto &slot : slots)
        slot.forward += (row - 1) * spacing / 2;
    return slots;
}

// A wide line or wedge can put several roles abreast at the destination.
// Keep successive roles behind each other until the squad deploys.
void Formations::MarchRanks(std::vector<Slot> &slots) {
    int shift = 0;
    for (std::size_t i = 1; i < slots.size(); ++i) {
        if (slots[i].role != slots[i - 1].role)
            shift = std::max(shift, slots[i].forward - slots[i - 1].forward + spacing);
        slots[i].forward -= shift;
    }
    int sum = 0;
    for (const auto &slot : slots) sum += slot.forward;
    for (auto &slot : slots) slot.forward -= sum / int(slots.size());
}

bool Formations::Assign(CMatrixSideUnit &side, int group, March &march, std::vector<CMatrixRobotAI *> &robots,
                         const std::vector<Slot> &slots, const CPoint &anchor, bool column, bool traveling, std::vector<CPoint> *preview) const {
    std::vector<CPoint> places;
    std::vector<CPoint> reserved;
    for (auto *object = CMatrixMapStatic::GetFirstLogic(); object; object = object->GetNextLogic()) {
        if (object->IsLiveRobot() && (preview ? std::ranges::find(robots, object->AsRobot()) == robots.end()
                                              : object->GetSide() != side.m_Id || object->AsRobot()->GetGroupLogic() != group)) {
            CPoint place;
            if (!object->AsRobot()->GetMoveToCoords(place))
                place = Cell(*object->AsRobot());
            reserved.push_back(place);
        }
        else if (object->IsLiveCannon()) {
            const int place = object->AsCannon()->m_Place;
            if (place >= 0 && place < g_MatrixMap->m_RN.m_PlaceCnt)
                reserved.push_back(g_MatrixMap->m_RN.GetPlace(place)->m_Pos);
        }
    }

    for (std::size_t i = 0; i < robots.size(); ++i) {
        auto *robot = robots[i];
        CPoint wanted;
        if (traveling && i == 0) {
            // The first robot keeps its route to the destination while the rest file in behind it.
            if (!robot->GetMoveToCoords(wanted))
                wanted = march.goal;
        }
        else if (column && traveling) {
            int remaining = int(i) * spacing;
            wanted = anchor;
            for (auto point = march.trail.rbegin(); point != march.trail.rend(); ++point) {
                const int length = std::max(std::abs(wanted.x - point->x), std::abs(wanted.y - point->y));
                if (length > remaining) {
                    wanted = CPoint(wanted.x + (point->x - wanted.x) * remaining / length,
                                    wanted.y + (point->y - wanted.y) * remaining / length);
                    remaining = 0;
                    break;
                }
                wanted = *point;
                remaining -= length;
            }
            if (remaining > 0)
                wanted = Offset(wanted, march.direction, -remaining, 0);
        }
        else if (column) {
            wanted = Offset(anchor, march.direction, (int(robots.size() / 2) - int(i)) * spacing, 0);
        }
        else {
            wanted = Offset(anchor, !traveling && march.facing >= 0 ? march.facing : march.direction,
                            slots[i].forward, slots[i].lateral);
            // A fast repair unit should follow the front's current position, not its lookahead.
            if (traveling && slots[i].role == 3 && slots.front().role != 3) {
                wanted = Offset(Cell(*robots.front()), march.direction, slots[i].forward - slots.front().forward,
                                slots[i].lateral - slots.front().lateral);
            }
        }
        const auto free = [&](const CPoint &cell) {
            return CanStand(*robot, cell) && std::ranges::none_of(reserved, [&](const auto &used) {
                return Overlap(cell, used);
            });
        };
        auto chosen = free(wanted) ? std::optional(wanted) : std::nullopt;
        if (!chosen) {
            for (int index = 0; index < turns; index += turns / 8) {
                const auto &axis = directions[index];
                const CPoint nearby(wanted.x + int(std::round(axis[0] * 2)), wanted.y + int(std::round(axis[1] * 2)));
                if (free(nearby)) {
                    chosen = nearby;
                    break;
                }
            }
        }
        // Keep the remaining slots even when one robot needs a small detour.
        // Final positions (including the preview) stay within one slot of the requested front.
        if (!chosen) {
            const int limit = traveling ? spacing * 2 : spacing;
            for (int radius = 3; !chosen && radius <= limit; ++radius) {
                for (int offset = -radius; offset <= radius; ++offset) {
                    for (const auto cell : {CPoint(wanted.x + offset, wanted.y - radius),
                                            CPoint(wanted.x + offset, wanted.y + radius),
                                            CPoint(wanted.x - radius, wanted.y + offset),
                                            CPoint(wanted.x + radius, wanted.y + offset)}) {
                        if (free(cell)) {
                            chosen = cell;
                            break;
                        }
                    }
                    if (chosen) break;
                }
            }
        }
        if (!chosen)
            return false;
        reserved.push_back(*chosen);
        places.push_back(*chosen);
    }
    if (preview) {
        *preview = std::move(places);
        return true;
    }
    for (std::size_t i = 0; i < robots.size(); ++i) {
        auto *robot = robots[i];
        if (robot->IsDisableManual() || (traveling && i == 0))
            continue;
        if (robot->FindOrderLikeThat(ROT_MOVE_RETURN)) {
            for (int j = 0; j < robot->m_OrdersInPool; ++j) {
                auto &order = robot->m_OrdersList[j];
                if (order.GetOrderType() == ROT_MOVE_RETURN && order.m_Param4 > 0) {
                    // Finish the sidestep first, then rejoin the slot the formation now needs.
                    order.m_Param1 = float(places[i].x);
                    order.m_Param2 = float(places[i].y);
                    break;
                }
            }
        }
        robot->GetEnv()->m_Place = -1;
        robot->GetEnv()->m_PlaceAdd = places[i];
    }
    march.column = column;
    march.final_leg = !traveling;
    return true;
}

Commands::Command Formations::Drag(CMatrixSideUnit &side, float x, float y, float end_x, float end_y, bool append) {
    Commands::Command order;
    order.side = side.m_Id;
    order.type = Commands::Type::Move;
    order.x = (x + end_x) * .5f;
    order.y = (y + end_y) * .5f;
    for (auto *robot : Selection(side))
        order.units.push_back(robot->GetSimId());
    const float length = std::hypot(end_x - x, end_y - y);
    const int width = std::clamp(int(std::round(length / (spacing * GLOBAL_SCALE_MOVE))), 1,
                                 std::max(1, int(order.units.size())));
    order.params = {0, append ? OrderQueue::append_param : 0, width, Heading(end_y - y, x - end_x)};
    return order;
}

std::vector<CPoint> Formations::Preview(CMatrixSideUnit &side, std::vector<CMatrixRobotAI *> robots,
                                         const Commands::Command &order) const {
    if (robots.empty()) return {};
    const CPoint goal(Float2Int(order.x / GLOBAL_SCALE_MOVE) - ROBOT_MOVECELLS_PER_SIZE / 2,
                      Float2Int(order.y / GLOBAL_SCALE_MOVE) - ROBOT_MOVECELLS_PER_SIZE / 2);
    auto center = Center(robots);
    if (!Placed(&order) && order.type == Commands::Type::Move) {
        CPoint sum(0, 0), destination;
        int count = 0;
        for (auto *r : robots)
            if (r->GetMoveToCoords(destination)) {
                sum += destination;
                ++count;
            }
        if (count) center = CPoint(sum.x / count, sum.y / count);
    }
    March march{};
    march.direction = Placed(&order) ? order.params[3] : Heading(goal.x - center.x, goal.y - center.y);
    const auto slots = Slots(robots, Placed(&order) ? order.params[2] : 0);
    std::vector<CPoint> result;
    if (Mods::switches().formations && robots.size() >= 2 && order.type == Commands::Type::Move &&
        (Assign(side, -1, march, robots, slots, goal, false, false, &result) ||
         (!Placed(&order) && Assign(side, -1, march, robots, slots, goal, true, false, &result))))
        return result;
    if (Placed(&order)) return {};
    if (order.type != Commands::Type::Move) {
        if (goal.x >= 0 && goal.y >= 0 && goal.x < g_MatrixMap->m_SizeMove.x && goal.y < g_MatrixMap->m_SizeMove.y)
            result.push_back(goal);
        return result;
    }
    // Mirror PGAssignPlacePlayer without mutating reservations or issuing movement.
    std::vector<CPoint> reserved;
    for (auto *o = CMatrixMapStatic::GetFirstLogic(); o; o = o->GetNextLogic()) {
        int place = -1;
        if (o->IsLiveRobot()) {
            auto *robot = o->AsRobot();
            if (std::ranges::find(robots, robot) != robots.end()) continue;
            const auto *env = robot->GetEnv();
            place = env->m_Place;
            if (place < 0 && env->m_PlaceAdd.x >= 0) reserved.push_back(env->m_PlaceAdd);
        }
        else if (o->IsLiveCannon()) place = o->AsCannon()->m_Place;
        if (place >= 0 && place < g_MatrixMap->m_RN.m_PlaceCnt)
            reserved.push_back(g_MatrixMap->m_RN.GetPlace(place)->m_Pos);
    }
    std::vector<int> sizes(reserved.size() + robots.size(), ROBOT_MOVECELLS_PER_SIZE);
    for (auto *robot : robots) {
        auto p = goal;
        if (g_MatrixMap->PlaceFindNear(robot->m_Unit[0].u1.s1.m_Kind - 1, ROBOT_MOVECELLS_PER_SIZE,
                                       p.x, p.y, int(reserved.size()), sizes.data(), reserved.data())) {
            result.push_back(p);
            reserved.push_back(p);
        }
    }
    return result;
}

bool Formations::BeginMove(CMatrixSideUnit &side, int group, const CPoint &goal, const Commands::Command *order) {
    auto robots = GroupRobots(side, group);
    m_Marches.erase(group);
    if (robots.size() < 2)
        return false;
    const auto center = Center(robots);
    const int heading = Heading(float(goal.x - center.x), float(goal.y - center.y));
    March march{goal, heading, heading, 0, 0, false, true, {}};
    const auto slots = Slots(robots, Placed(order) ? order->params[2] : 0);
    march.facing = Placed(order) ? order->params[3] : heading;
    const bool assigned = Assign(side, group, march, robots, slots, goal, false, false) ||
                          Assign(side, group, march, robots, slots, goal, true, false);
    // Keep pacing and the route even when the last few cells require normal parking.
    if (Placed(order)) {
        Commands::Command remember;
        remember.params = {int(Action::Apply)};
        for (std::size_t i = 0; i < robots.size(); ++i) {
            remember.units.push_back(robots[i]->GetSimId());
            remember.params.push_back(Pack(slots[i]));
        }
        Execute(side, remember);
    }
    m_Marches.emplace(group, std::move(march));
    return assigned;
}

bool Formations::FreeMarch(const std::vector<CMatrixRobotAI *> &robots) const {
    return !m_Free.empty() && std::ranges::all_of(robots, [&](auto *r) { return m_Free.contains(r->GetSimId()); });
}

void Formations::Update(CMatrixSideUnit &side) {
    std::erase_if(m_Free, [&](int id) {
        auto *o = Commands::find(id);
        return !o || !o->IsLiveRobot() || o->GetSide() != side.m_Id;
    });
    for (auto &layout : m_Layouts)
        std::erase_if(layout, [&](const auto &item) {
            const auto *object = Commands::find(item.first);
            return !object || !object->IsLiveRobot() || object->GetSide() != side.m_Id;
        });
    std::erase_if(m_Layouts, [](const auto &layout) { return layout.empty(); });
    for (auto it = m_Marches.begin(); it != m_Marches.end();) {
        const auto group = it->first;
        auto &march = it->second;
        auto robots = GroupRobots(side, group);
        const auto &orders = side.m_PlayerGroup[group];
        // Patrol chooses fresh end slots on each reversal. Combat owns positions during contact.
        if (orders.Order() == mpo_Patrol && !orders.IsWar() && robots.size() >= 2) {
            ++it;
            continue;
        }
        if (robots.size() < 2 || orders.Order() != mpo_MoveTo ||
            (march.final_leg && std::ranges::all_of(robots, &CMatrixRobotAI::PLIsInPlace))) {
            it = m_Marches.erase(it);
            continue;
        }
        ++it;
        auto slots = Slots(robots);
        const auto *leader = robots.front();
        if (leader->FindOrderLikeThat(ROT_MOVE_RETURN))
            continue;
        const auto leader_cell = Cell(*leader);
        // Only a higher-priority slot can request a pass. Never back up in a choke.
        if (!march.column && !FreeMarch(robots) && leader_cell.Dist2(march.goal) > spacing * spacing * 9) {
            const auto [x, y] = directions[march.direction];
            const D3DXVECTOR2 axis(x, y);
            for (std::size_t i = 0; i + 1 < robots.size(); ++i) {
                auto *fast = robots[i];
                CPoint goal;
                if (fast->IsDriven() || fast->FindOrderLikeThat(ROT_MOVE_RETURN) || !fast->GetMoveToCoords(goal))
                    continue;
                const auto start = Cell(*fast);
                if ((goal.x - start.x) * x + (goal.y - start.y) * y < spacing * 2)
                    continue;
                CMatrixRobotAI *blocker = nullptr;
                float nearest = COLLIDE_BOT_R * 4;
                for (auto *slow : std::span(robots).subspan(i + 1)) {
                    if (fast->GetMaxSpeed() <= slow->GetMaxSpeed())
                        continue;
                    const float dx = slow->m_PosX - fast->m_PosX, dy = slow->m_PosY - fast->m_PosY;
                    const float ahead = dx * x + dy * y;
                    if (ahead <= 0 || ahead >= nearest || std::abs(dx * y - dy * x) > COLLIDE_BOT_R * 1.5f)
                        continue;
                    nearest = ahead;
                    blocker = slow;
                }
                if (blocker && blocker->CanBreakOrder() && blocker->FindOrderLikeThat(ROT_MOVE_TO) &&
                    !blocker->FindOrderLikeThat(ROT_MOVE_RETURN))
                    blocker->YieldToRobot(*fast, axis, false);
            }
        }
        if (march.trail.empty() || march.trail.back().Dist2(leader_cell) >= 4) {
            if (march.trail.size() >= max_trail) march.trail.erase(march.trail.begin());
            march.trail.push_back(leader_cell);
        }
        const auto finish = [&] {
            const auto slots = Slots(robots);
            if (Assign(side, group, march, robots, slots, march.goal, false, false) ||
                Assign(side, group, march, robots, slots, march.goal, true, false)) return;
            // Another squad can occupy the previously empty destination during the march.
            // Retiring the temporary trail goals also lets a queued order finish.
            side.PGAssignPlacePlayer(group, march.goal);
            march.final_leg = true;
            march.column = false;
        };
        if (leader_cell.Dist2(march.goal) < spacing * spacing * 4 ||
            !leader->FindOrderLikeThat(ROT_MOVE_TO)) {
            if (!march.final_leg) finish();
            continue;
        }
        if (leader->m_MovePathCur < 0 || leader->m_MovePathCur + 1 >= leader->m_MovePathCnt)
            continue;
        if (march.final_leg && DeployDirectly(leader_cell, Center(robots), march.goal, march.direction))
            continue;
        MarchRanks(slots);
        const auto next = leader->m_MovePath[leader->m_MovePathCur + 1];
        const int direction = Heading(float(next.x - leader_cell.x), float(next.y - leader_cell.y), march.direction);
        march.direction_ticks = direction == march.candidate_direction ? std::min(3, march.direction_ticks + 1) : 1;
        march.candidate_direction = direction;
        const int delta = (direction - march.direction + turns * 3 / 2) % turns - turns / 2;
        const bool rotate = std::abs(delta) >= 5 && march.direction_ticks >= 2;
        if (rotate) march.direction = (march.direction + turns + std::clamp(delta, -16, 16)) % turns;

        const int distance = std::max(std::abs(next.x - leader_cell.x), std::abs(next.y - leader_cell.y));
        const auto probe = Offset(leader_cell, march.direction, std::min(distance, spacing * 2), 0);
        bool narrow = false;
        for (std::size_t i = 0; i < robots.size(); ++i) {
            if (!CanStand(*robots[i], Offset(probe, march.direction, 0, slots[i].lateral))) {
                narrow = true;
                break;
            }
        }
        march.column_clear_ticks = narrow ? 0 : std::min(3, march.column_clear_ticks + 1);
        const bool was_column = march.column;
        march.column = narrow || (was_column && march.column_clear_ticks < 3);
        if (march.column && !FreeMarch(robots)) {
            if (!Assign(side, group, march, robots, slots, leader_cell, true, true) && !march.final_leg)
                finish();
        }
        else if (!FreeMarch(robots) && leader_cell.Dist2(march.goal) > spacing * spacing * 9) {
            // Advance the virtual center along the shared route. Keep the pathfinder's lead
            // destination intact and only move the followers' slots after meaningful progress.
            const auto anchor = Offset(leader_cell, march.direction, std::min(distance, spacing * 2) - slots[0].forward,
                                       -slots[0].lateral);
            const auto previous = robots[1]->GetEnv()->m_PlaceAdd;
            const auto desired = Offset(anchor, march.direction, slots[1].forward, slots[1].lateral);
            if (was_column || rotate || march.final_leg || previous.Dist2(desired) >= spacing * spacing)
                if (!Assign(side, group, march, robots, slots, anchor, false, true) &&
                    !Assign(side, group, march, robots, slots, leader_cell, true, true) && !march.final_leg)
                    finish();
        }
        else if (was_column || rotate || !march.final_leg) {
            finish();
        }
    }
}

void Formations::AdjustPace(CMatrixSideUnit &side) const {
    for (const auto &[group, march] : m_Marches) {
        const auto &orders = side.m_PlayerGroup[group];
        if (orders.Order() != mpo_MoveTo && (orders.Order() != mpo_Patrol || orders.IsWar()))
            continue;
        auto robots = GroupRobots(side, group);
        if (robots.size() < 2)
            continue;
        for (auto *robot : robots)
            robot->m_GroupSpeed = robot->GetMaxSpeed();
    }
}

bool Formations::IsAtFinalLeg(int group) const {
    const auto march = m_Marches.find(group);
    return march == m_Marches.end() || march->second.final_leg;
}

std::string Formations::Save() const {
    std::ostringstream out;
    out << m_Layouts.size() << ' ' << m_Marches.size() << ' ' << m_Free.size();
    for (int id : m_Free) out << ' ' << id;
    out << '\n';
    for (const auto &layout : m_Layouts) {
        out << layout.size();
        for (const auto &[id, slot] : layout)
            out << ' ' << id << ' ' << Pack(slot);
        out << '\n';
    }
    for (const auto &[group, march] : m_Marches) {
        out << group << ' ' << march.goal.x << ' ' << march.goal.y << ' ' << march.direction << ' '
            << march.candidate_direction << ' ' << march.direction_ticks << ' ' << march.column_clear_ticks << ' '
            << march.facing << ' ' << march.column << ' ' << march.final_leg << ' ' << march.trail.size();
        for (const auto &point : march.trail)
            out << ' ' << point.x << ' ' << point.y;
        out << '\n';
    }
    return out.str();
}

std::optional<Formations> Formations::Load(std::string_view bytes, int last_sim_id) {
    std::istringstream input{std::string(bytes)};
    int layouts = 0, marches = 0;
    if (!(input >> layouts >> marches) || layouts < 0 || layouts > MAX_ROBOTS || marches < 0 || marches > MAX_LOGIC_GROUP)
        return std::nullopt;
    Formations formations;
    int free_count;
    if (!(input >> free_count) || free_count < 0 || free_count > MAX_ROBOTS) return std::nullopt;
    for (int i = 0; i < free_count; ++i) {
        int id;
        if (!(input >> id) || id <= 0 || id > last_sim_id || !formations.m_Free.insert(id).second)
            return std::nullopt;
    }
    std::set<int> unique;
    for (int i = 0; i < layouts; ++i) {
        int count = 0;
        if (!(input >> count) || count <= 0 || count > MAX_ROBOTS)
            return std::nullopt;
        auto &layout = formations.m_Layouts.emplace_back();
        for (int j = 0; j < count; ++j) {
            int id, packed;
            if (!(input >> id >> packed) || id <= 0 || id > last_sim_id || !unique.insert(id).second)
                return std::nullopt;
            const auto slot = Unpack(packed);
            if (!slot) return std::nullopt;
            layout.emplace(id, *slot);
        }
    }
    const auto inside = [](const CPoint &point) {
        return point.x >= 0 && point.x < g_MatrixMap->m_SizeMove.x && point.y >= 0 && point.y < g_MatrixMap->m_SizeMove.y;
    };
    for (int i = 0; i < marches; ++i) {
        int group, count;
        March march{};
        if (!(input >> group >> march.goal.x >> march.goal.y >> march.direction >> march.candidate_direction >>
              march.direction_ticks >> march.column_clear_ticks >> march.facing >> march.column >> march.final_leg >> count) ||
            group < 0 || group >= MAX_LOGIC_GROUP || formations.m_Marches.contains(group) || !inside(march.goal) ||
            march.facing < -1 || march.facing >= turns || march.direction < 0 || march.direction >= int(directions.size()) ||
            march.candidate_direction < 0 || march.candidate_direction >= int(directions.size()) ||
            march.direction_ticks < 0 || march.direction_ticks > 3 ||
            march.column_clear_ticks < 0 || march.column_clear_ticks > 3 || count < 0 || count > max_trail)
            return std::nullopt;
        for (int j = 0; j < count; ++j) {
            CPoint point;
            if (!(input >> point.x >> point.y) || !inside(point)) return std::nullopt;
            march.trail.push_back(point);
        }
        formations.m_Marches.emplace(group, std::move(march));
    }
    input >> std::ws;
    return input.eof() ? std::optional(std::move(formations)) : std::nullopt;
}
