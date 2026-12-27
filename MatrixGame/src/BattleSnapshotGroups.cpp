// MatrixGame - licensed under GPLv2 or any later version.
#include "BattleSnapshotWorld.hpp"

#include "Commands.hpp"

#include <algorithm>
#include <memory>

namespace BattleSnapshot {
namespace {

// The pathfinder's FindIndex arrays are scratch buffers. The map's linked
// order is the stable index for both ends of a snapshot.
struct RoadIndex {
    std::vector<CMatrixRoad *> roads;
    std::vector<CMatrixCrotch *> junctions;

    explicit RoadIndex(const CMatrixRoadNetwork &map) {
        roads.reserve(map.m_RoadCnt);
        junctions.reserve(map.m_CrotchCnt);
        for (auto *road = map.m_RoadFirst; road; road = road->m_Next) roads.push_back(road);
        for (auto *junction = map.m_CrotchFirst; junction; junction = junction->m_Next)
            junctions.push_back(junction);
    }

    template<class T>
    static int index(const std::vector<T *> &entries, const T *value) {
        if (!value) return -1;
        const auto found = std::find(entries.begin(), entries.end(), value);
        return found == entries.end() ? -2 : static_cast<int>(found - entries.begin());
    }
};

std::optional<RoadRoute> capture_route(const CMatrixRoadRoute &route, const RoadIndex &index) {
    RoadRoute saved{RoadIndex::index(index.junctions, route.m_Start),
                    RoadIndex::index(index.junctions, route.m_End), {}};
    if (route.m_ListCnt < 0 || route.m_ListCnt > route.m_ListCntMax || saved.start < -1 || saved.end < -1)
        return std::nullopt;
    saved.alternatives.reserve(route.m_ListCnt);
    const int stride = route.m_Parent->m_CrotchCnt;
    for (int i = 0; i < route.m_ListCnt; ++i) {
        const auto &header = route.m_Header[i];
        if (header.m_Cnt < 0 || header.m_Cnt > stride) return std::nullopt;
        auto &alternative = saved.alternatives.emplace_back(RoadAlternative{header.m_Dist, {}});
        for (int step = 0; step < header.m_Cnt; ++step) {
            const auto &unit = route.m_Units[i * stride + step];
            alternative.steps.push_back({RoadIndex::index(index.roads, unit.m_Road),
                                         RoadIndex::index(index.junctions, unit.m_Crotch)});
        }
    }
    return saved;
}

// Each group or team batch has its own native allocation budget. A sparse
// wire route still needs a header and a full row of pointers per alternative.
constexpr std::size_t route_storage_bytes = 32u << 20;

constexpr bool charge_route(std::size_t lists, std::size_t junctions, std::size_t &remaining) {
    if (!lists) return true;
    if (!junctions || junctions > remaining / sizeof(SMatrixRoadRouteUnit)) return false;
    const auto row = sizeof(SMatrixRoadRouteHeader) + junctions * sizeof(SMatrixRoadRouteUnit);
    if (lists > remaining / row) return false;
    remaining -= lists * row;
    return true;
}

static_assert([] {
    auto remaining = 2 * (sizeof(SMatrixRoadRouteHeader) + 3 * sizeof(SMatrixRoadRouteUnit));
    return charge_route(1, 3, remaining) && !charge_route(2, 3, remaining) &&
           charge_route(1, 3, remaining) && remaining == 0 && !charge_route(1, 1, remaining);
}());

bool valid_route(const RoadRoute &route, const RoadIndex &index, std::size_t &remaining_bytes) {
    const int road_count = static_cast<int>(index.roads.size());
    const int junction_count = static_cast<int>(index.junctions.size());
    if (route.start < -1 || route.end < -1 || route.start >= junction_count || route.end >= junction_count ||
        !charge_route(route.alternatives.size(), index.junctions.size(), remaining_bytes))
        return false;
    for (const auto &alternative : route.alternatives) {
        if (alternative.steps.size() > index.junctions.size()) return false;
        const CMatrixCrotch *previous = nullptr;
        for (const auto &step : alternative.steps) {
            if (step.road < -1 || step.road >= road_count || step.junction < 0 || step.junction >= junction_count)
                return false;
            const auto *junction = index.junctions[step.junction];
            if (step.road >= 0) {
                const auto *road = index.roads[step.road];
                if ((road->m_Start != junction && road->m_End != junction) ||
                    (previous && road->m_Start != previous && road->m_End != previous))
                    return false;
            }
            else if (previous) return false;
            previous = junction;
        }
    }
    return true;
}

void restore_route(CMatrixRoadRoute &route, const RoadRoute &saved, const RoadIndex &index) {
    route.m_Start = saved.start == -1 ? nullptr : index.junctions[saved.start];
    route.m_End = saved.end == -1 ? nullptr : index.junctions[saved.end];
    route.NeedEmpty(static_cast<int>(saved.alternatives.size()));
    for (const auto &alternative : saved.alternatives) {
        const auto list = route.AddList();
        route.m_Header[list].m_Dist = alternative.distance;
        for (const auto &step : alternative.steps) {
            route.AddUnit(list, step.road == -1 ? nullptr : index.roads[step.road], index.junctions[step.junction]);
        }
    }
}

} // namespace

std::optional<std::vector<PlayerGroup>> capture_player_groups(const CMatrixSideUnit &side) {
    const auto &topology = g_MatrixMap->m_RN;
    const RoadIndex index(topology);
    std::vector<PlayerGroup> groups;
    for (int i = 0; i < MAX_LOGIC_GROUP; ++i) {
        const auto &group = side.m_PlayerGroup[i];
        if (group.m_RobotCnt <= 0) continue;
        if (!group.m_RoadPath || group.m_RoadPath->m_Parent != &topology ||
            group.m_RegionPathCnt < 0 || group.m_RegionPathCnt > REGION_PATH_MAX_CNT)
            return std::nullopt;
        int target = 0;
        if (group.m_Obj) {
            for (auto *obj = CMatrixMapStatic::GetFirstLogic(); obj; obj = obj->GetNextLogic()) {
                if (obj == group.m_Obj) {
                    target = obj->GetSimId();
                    break;
                }
            }
            if (target == 0) return std::nullopt;
        }
        auto route = capture_route(*group.m_RoadPath, index);
        if (!route) return std::nullopt;
        const std::uint32_t flags = (group.IsWar() ? 1u : 0u) | (group.IsShowPlace() ? 2u : 0u) |
                                    (group.IsPatrolReturn() ? 4u : 0u);
        groups.push_back({i, group.Order(), group.m_RobotCnt, target, group.m_Region, flags, group.m_From, group.m_To,
                          {group.m_RegionPath, group.m_RegionPath + group.m_RegionPathCnt}, std::move(*route)});
    }
    if (!valid_player_groups(groups)) return std::nullopt;
    return groups;
}

bool restore_player_groups(CMatrixSideUnit &side, std::span<const PlayerGroup> groups) {
    if (!valid_player_groups(groups)) return false;
    const auto &topology = g_MatrixMap->m_RN;
    const RoadIndex index(topology);
    auto remaining_bytes = route_storage_bytes;
    std::array<CMatrixMapStatic *, MAX_LOGIC_GROUP> targets{};
    for (const auto &group : side.m_PlayerGroup) {
        if (!group.m_RoadPath || group.m_RoadPath->m_Parent != &topology) return false;
    }
    for (const auto &saved : groups) {
        if (saved.target != 0 && !(targets[saved.index] = Commands::find(saved.target))) return false;
        if (saved.region >= topology.m_RegionCnt ||
            !std::all_of(saved.regions.begin(), saved.regions.end(), [&](int region) {
                return region >= 0 && region < topology.m_RegionCnt;
            }) || !valid_route(saved.route, index, remaining_bytes))
            return false;
    }

    std::array<std::unique_ptr<CMatrixRoadRoute>, MAX_LOGIC_GROUP> routes;
    for (const auto &saved : groups) {
        auto *parent = side.m_PlayerGroup[saved.index].m_RoadPath->m_Parent;
        auto &route = routes[saved.index];
        route = std::make_unique<CMatrixRoadRoute>(parent);
        restore_route(*route, saved.route, index);
    }

    for (auto &group : side.m_PlayerGroup) {
        auto *route = group.m_RoadPath;
        route->Clear();
        group = {};
        group.m_RoadPath = route;
    }
    for (const auto &saved : groups) {
        auto &group = side.m_PlayerGroup[saved.index];
        group.Order(static_cast<EMatrixPlayerOrder>(saved.order));
        group.SetWar((saved.flags & 1u) != 0);
        group.SetShowPlace((saved.flags & 2u) != 0);
        group.SetPatrolReturn((saved.flags & 4u) != 0);
        group.m_RobotCnt = saved.robots;
        group.m_Obj = targets[saved.index];
        group.m_Region = saved.region;
        group.m_From = saved.from;
        group.m_To = saved.to;
        group.m_RegionPathCnt = static_cast<int>(saved.regions.size());
        std::copy(saved.regions.begin(), saved.regions.end(), group.m_RegionPath);
        auto &staged = *routes[saved.index];
        auto &route = *group.m_RoadPath;
        std::swap(route.m_Start, staged.m_Start);
        std::swap(route.m_End, staged.m_End);
        std::swap(route.m_ListCnt, staged.m_ListCnt);
        std::swap(route.m_ListCntMax, staged.m_ListCntMax);
        std::swap(route.m_Header, staged.m_Header);
        std::swap(route.m_Units, staged.m_Units);
    }
    return true;
}

} // namespace BattleSnapshot

std::optional<std::string> CMatrixMapLogic::CaptureSideTactics(const CMatrixSideUnit &side) const {
    using namespace BattleSnapshot;
    const RoadIndex index(m_RN);
    SideTactics state{side.m_LastTaktHL, side.m_LastTaktTL, side.m_LastTeamChange, side.m_LastTaktUnderfire,
                      side.m_NextWarSideCalcTime, side.m_WarSide, side.m_Strength,
                      {std::begin(side.m_LogicGroup), std::end(side.m_LogicGroup)}, {}, {}};
    if (side.m_Region) state.regions.assign(side.m_Region, side.m_Region + m_RN.m_RegionCnt);
    for (std::size_t i = 0; i < state.teams.size(); ++i) {
        const auto &team = side.m_Team[i];
        if (!team.m_RoadPath || team.m_RoadPath->m_Parent != &m_RN) return std::nullopt;
        auto route = capture_route(*team.m_RoadPath, index);
        if (!route) return std::nullopt;
        state.teams[i] = {team, std::move(*route)};
        state.teams[i].team.m_RoadPath = nullptr;
    }
    return encode_side_tactics(state, m_RN.m_RegionCnt);
}

bool CMatrixMapLogic::RestoreSideTactics(CMatrixSideUnit &side, const BattleSnapshot::SideTactics &state) {
    using namespace BattleSnapshot;
    if (state.groups.size() != MAX_LOGIC_GROUP ||
        (!state.regions.empty() && state.regions.size() != std::size_t(m_RN.m_RegionCnt)) ||
        state.last_high_level < 0 || state.last_high_level > m_Time ||
        state.last_tactical < 0 || state.last_tactical > m_Time ||
        state.last_regroup < 0 || state.last_regroup > m_Time ||
        state.last_under_fire < 0 || state.last_under_fire > m_Time)
        return false;
    const RoadIndex index(m_RN);
    auto remaining_bytes = route_storage_bytes;
    for (std::size_t i = 0; i < state.teams.size(); ++i) {
        auto *route = side.m_Team[i].m_RoadPath;
        if (!route || route->m_Parent != &m_RN || !valid_route(state.teams[i].route, index, remaining_bytes))
            return false;
    }

    side.m_LastTaktHL = state.last_high_level;
    side.m_LastTaktTL = state.last_tactical;
    side.m_LastTeamChange = state.last_regroup;
    side.m_LastTaktUnderfire = state.last_under_fire;
    side.m_NextWarSideCalcTime = state.next_opponent;
    side.m_WarSide = state.opponent;
    side.m_Strength = state.strength;
    std::copy(state.groups.begin(), state.groups.end(), side.m_LogicGroup);
    if (state.regions.empty()) {
        if (side.m_Region) HFree(side.m_Region, g_MatrixHeap);
        if (side.m_RegionIndex) HFree(side.m_RegionIndex, g_MatrixHeap);
        side.m_Region = nullptr;
        side.m_RegionIndex = nullptr;
    }
    else {
        if (!side.m_Region)
            side.m_Region = static_cast<SMatrixLogicRegion *>(HAlloc(sizeof(SMatrixLogicRegion) * m_RN.m_RegionCnt,
                                                                   g_MatrixHeap));
        if (!side.m_RegionIndex)
            side.m_RegionIndex = static_cast<int *>(HAllocClear(sizeof(int) * m_RN.m_RegionCnt, g_MatrixHeap));
        std::copy(state.regions.begin(), state.regions.end(), side.m_Region);
    }
    for (std::size_t i = 0; i < state.teams.size(); ++i) {
        auto &team = side.m_Team[i];
        auto *route = team.m_RoadPath;
        // NeedEmpty adds the requested capacity to any retained allocation.
        route->Clear();
        restore_route(*route, state.teams[i].route, index);
        team = state.teams[i].team;
        team.m_RoadPath = route;
    }
    return true;
}
