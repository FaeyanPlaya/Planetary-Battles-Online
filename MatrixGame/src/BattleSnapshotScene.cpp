// MatrixGame - licensed under GPLv2 or any later version.
#include "MatrixMap.hpp"
#include "BattleSnapshotAI.hpp"
#include "BattleSnapshotCombat.hpp"
#include "BattleSnapshotFlyer.hpp"
#include "BattleSnapshotProjectiles.hpp"
#include "BattleSnapshotRobot.hpp"
#include "BattleSnapshotScene.hpp"
#include "BattleSnapshotSpawners.hpp"
#include "BattleSnapshotWorld.hpp"
#include "BattleSnapshotWreck.hpp"
#include "Commands.hpp"
#include "Effects/MatrixEffectMovingObject.hpp"
#include "MatrixObject.hpp"
#include "MatrixObjectBuilding.hpp"
#include "MatrixObjectCannon.hpp"
#include "Mods.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <stupid_logger.hpp>

namespace {

using namespace BattleSnapshot;

struct LiveRobot {
    RobotAssembly assembly;
    RobotRecord state;
    RobotCombat combat;
    RobotEnvironment environment;
    int base;
    RobotPose pose;
};

using SceneObject = std::variant<LiveRobot, RobotAssembly, BuildingState, CannonState, QueuedCannon, MapPropState,
                                 FlyerState, RobotWreck, CannonWreck>;

constexpr std::string_view wreck_marker = "wreck";

bool supported_effect(CMatrixEffect &effect) {
    if (effect.IsCosmetic() || effect.IsDIP() || effect.GetType() == EFFECT_FIRE_PLASMA ||
        effect.GetType() == EFFECT_BIG_BOOM || effect.GetType() == EFFECT_ELEVATORFIELD ||
        effect.GetType() == EFFECT_FLAME || effect.GetType() == EFFECT_REPAIR) return true;
    if (effect.GetType() != EFFECT_MOVING_OBJECT) return false;
    const auto &moving = static_cast<const CMatrixEffectMovingObject &>(effect);
    return moving.IsShell() || moving.IsMissile() || moving.IsBomb();
}

std::optional<std::string> capture_object(CMatrixMapStatic &object, bool detached) {
    if (object.GetObjectType() == OBJECT_TYPE_MAPOBJECT) {
        const auto state = static_cast<CMatrixMapObject &>(object).CaptureSnapshotState();
        return state ? encode_map_prop(*state) : std::nullopt;
    }
    if (object.IsBuilding()) {
        const auto state = object.AsBuilding()->CaptureSnapshotState();
        return state ? encode_building_state(*state) : std::nullopt;
    }
    if (object.IsCannon()) {
        auto *cannon = object.AsCannon();
        if (cannon->m_CurrState == CANNON_DIP) {
            const auto state = cannon->CaptureWreck();
            auto record = state ? encode_cannon_wreck(*state) : std::nullopt;
            if (record) record->insert(0, wreck_marker);
            return record;
        }
        if (cannon->m_CurrState == CANNON_UNDER_CONSTRUCTION) {
            const auto state = cannon->CaptureQueuedCannon();
            return state ? encode_queued_cannon(*state) : std::nullopt;
        }
        const auto state = cannon->CaptureSnapshotState();
        return state ? encode_cannon_state(*state) : std::nullopt;
    }
    if (object.IsFlyer()) {
        FlyerState state{};
        return static_cast<CMatrixFlyer &>(object).CaptureSnapshotState(state) ? encode_flyer(state) : std::nullopt;
    }
    if (!object.IsRobot()) return std::nullopt;
    auto &robot = *object.AsRobot();
    if (robot.m_CurrState == ROBOT_DIP && !detached) {
        const auto state = robot.CaptureWreck();
        if (!state) return std::nullopt;
        auto model = encode_robot_assembly(state->model);
        auto wreck = encode_wreck(state->wreck);
        if (!model || !wreck) return std::nullopt;
        auto record = encode_scene_records(std::array{std::move(*model), std::move(*wreck)});
        if (record) record->insert(0, wreck_marker);
        return record;
    }
    const auto assembly = robot.CaptureAssembly();
    if (!assembly) return std::nullopt;
    auto model = encode_robot_assembly(*assembly);
    if (!model || detached) return model;
    auto *base = robot.GetBase();
    const auto orders = robot.CaptureOrders();
    const auto combat = robot.CaptureCombat();
    const auto environment = capture_robot_environment(*robot.GetEnv());
    const auto pose = robot.CaptureSnapshotPose();
    if (!orders || !combat || !environment || !pose || (base && (!base->InLT() || base->GetSimId() <= 0))) {
        lgr.warning("Robot {} snapshot: orders={}, combat={}, awareness={}, pose={}")(robot.GetSimId(),
            orders.has_value(), combat.has_value(), environment.has_value(), pose.has_value());
        return std::nullopt;
    }
    RobotRecord record{robot.GetSimId(), robot.CaptureMotion(), *orders, {}};
    if (assembly->state == ROBOT_CARRYING || assembly->state == ROBOT_FALLING)
        if (!robot.CaptureAirState(record.air.emplace())) return std::nullopt;
    auto state = encode_robot(record);
    auto fight = encode_robot_combat(*combat);
    auto awareness = encode_robot_environment(*environment);
    auto encoded_pose = encode_robot_pose(*pose);
    if (!state || !fight || !awareness || !encoded_pose) {
        lgr.warning("Robot {} snapshot encoding: movement={}, combat={}, awareness={}, pose={}")(robot.GetSimId(),
            state.has_value(), fight.has_value(), awareness.has_value(), encoded_pose.has_value());
        return std::nullopt;
    }
    return encode_scene_records(std::array{std::move(*model), std::move(*state), std::move(*fight),
                                           std::move(*awareness), std::to_string(base ? base->GetSimId() : 0),
                                           std::move(*encoded_pose)});
}

std::optional<SceneObject> decode_object(std::string_view bytes, const ObjectIdentity &id,
                                         bool queued, int zone_count) {
    if (id.type == OBJECT_TYPE_MAPOBJECT) {
        if (const auto state = decode_map_prop(bytes)) return *state;
    }
    else if (id.type == OBJECT_TYPE_BUILDING) {
        auto state = decode_building_state(bytes);
        if (state) return std::move(*state);
    }
    else if (id.type == OBJECT_TYPE_CANNON) {
        if (queued) {
            auto state = decode_queued_cannon(bytes);
            if (state) return *state;
        }
        else if (bytes.starts_with(wreck_marker)) {
            if (auto state = decode_cannon_wreck(bytes.substr(wreck_marker.size()))) return std::move(*state);
        }
        else {
            auto state = decode_cannon_state(bytes);
            if (state) return std::move(*state);
        }
    }
    else if (id.type == OBJECT_TYPE_FLYER && !queued) {
        if (auto state = decode_flyer(bytes)) return std::move(*state);
    }
    else if (id.type == OBJECT_TYPE_ROBOTAI) {
        if (queued) {
            auto state = decode_robot_assembly(bytes);
            if (state && state->state != ROBOT_CARRYING && state->state != ROBOT_FALLING) return std::move(*state);
        }
        else if (bytes.starts_with(wreck_marker)) {
            if (const auto records = decode_scene_records(bytes.substr(wreck_marker.size()), 2)) {
                auto model = decode_robot_assembly((*records)[0]);
                auto wreck = decode_wreck((*records)[1], MR_MAXUNIT);
                if (model && wreck && model->state == ROBOT_FALLING && model->hit_points == 0 &&
                    model->parts.size() == wreck->fragments.size())
                    return RobotWreck{std::move(*model), std::move(*wreck)};
            }
        }
        else if (const auto records = decode_scene_records(bytes, 6)) {
            auto model = decode_robot_assembly((*records)[0]);
            auto state = decode_robot((*records)[1], zone_count);
            auto combat = decode_robot_combat((*records)[2]);
            auto environment = decode_robot_environment((*records)[3]);
            const auto reference = (*records)[4];
            auto pose = decode_robot_pose((*records)[5]);
            int base = 0;
            const auto converted = std::from_chars(reference.data(), reference.data() + reference.size(), base);
            if (model && state) {
                const bool carried = model->state == ROBOT_CARRYING;
                const bool airborne = carried || model->state == ROBOT_FALLING;
                if (state->air.has_value() != airborne ||
                    (state->air && (carried != (state->air->carrier > 0) || base != 0))) return std::nullopt;
            }
            if (model && state && combat && environment && pose && pose->units.size() == model->parts.size() &&
                id.sim_id == std::uint32_t(state->sim_id) &&
                model->position == state->motion.position && model->forward == state->motion.forward &&
                converted.ec == std::errc{} && converted.ptr == reference.data() + reference.size() && base >= 0)
                return LiveRobot{std::move(*model), std::move(*state), std::move(*combat), std::move(*environment),
                                 base, std::move(*pose)};
        }
    }
    return std::nullopt;
}

void delete_staged(CMatrixMapStatic *object) {
    if (object->IsRobot()) {
        HDelete(CMatrixRobotAI, object->AsRobot(), g_MatrixHeap);
    }
    else if (object->GetObjectType() == OBJECT_TYPE_MAPOBJECT) {
        HDelete(CMatrixMapObject, static_cast<CMatrixMapObject *>(object), g_MatrixHeap);
    }
    else if (object->IsFlyer()) {
        HDelete(CMatrixFlyer, static_cast<CMatrixFlyer *>(object), g_MatrixHeap);
    }
    else {
        HDelete(CMatrixCannon, object->AsCannon(), g_MatrixHeap);
    }
}

} // namespace

BattleSnapshot::WreckFragment BattleSnapshot::capture_fragment(const CVectorObjectAnim &graph,
                                                               const D3DXMATRIX &matrix, float ttl) {
    const auto playback = graph.GetState();
    const D3DXVECTOR3 zero(0, 0, 0);
    return {matrix, zero, zero, zero, std::max(ttl, 0.0f), playback.time, playback.time_next,
            playback.frame, playback.vo_frame, playback.anim, playback.anim_looped};
}

bool BattleSnapshot::valid_fragment_model(const WreckFragment &f, CVectorObjectAnim &graph) {
    auto *model = graph.VO();
    return model && f.animation >= 0 && f.animation < model->GetAnimCount() && f.frame >= 0 &&
           f.frame < model->GetAnimFramesCount(f.animation) && f.model_frame >= 0 &&
           f.model_frame < model->GetFramesCnt() && f.model_frame == model->GetAnimFrameIndex(f.animation, f.frame);
}

void BattleSnapshot::restore_fragment_model(const WreckFragment &f, CVectorObjectAnim &graph, D3DXMATRIX &matrix) {
    graph.SetState({f.time, f.time_next, f.frame, f.model_frame, f.animation, f.looped});
    matrix = f.matrix;
}

std::optional<std::string> CMatrixMap::CaptureEffectSpawners() const {
    std::unordered_map<const CMatrixMapStatic *, int> objects;
    std::unordered_map<const SpawnEffectProps *, int> properties;
    if (m_EffectSpawnersCnt) {
        for (std::size_t i = 0; i < m_AllObjects.size(); ++i) objects.emplace(m_AllObjects[i], int(i));
        for (int i = 0; i < m_EffectSpawnersCnt; ++i) properties.emplace(m_EffectSpawners[i].m_Props, i);
    }
    std::vector<EffectSpawnerState> states;
    states.reserve(m_EffectSpawnersCnt);
    for (int i = 0; i < m_EffectSpawnersCnt; ++i) {
        const auto &spawner = m_EffectSpawners[i];
        const auto *props = spawner.m_Props;
        EffectSpawnerState state{spawner.m_MIN_period, spawner.m_MAX_period, spawner.m_NextTime,
                                 spawner.m_TTL, -1, props->m_Pos, {}};
        if (spawner.m_Under == TRACE_STOP_LANDSCAPE) state.under = -2;
        else if (spawner.m_Under != TRACE_STOP_NONE) {
            const auto found = objects.find(spawner.m_Under);
            if (found == objects.end()) return std::nullopt;
            state.under = found->second;
        }
        switch (props->m_Type) {
        case EFFECT_SMOKE: {
            const auto &e = *static_cast<const SpawnEffectSmoke *>(props);
            state.effect = SpawnerSmoke{e.m_ttl, e.m_puffttl, e.m_spawntime, e.m_speed, e.m_color, e.m_intense};
            break;
        }
        case EFFECT_FIRE: {
            const auto &e = *static_cast<const SpawnEffectFire *>(props);
            state.effect = SpawnerFire{e.m_ttl, e.m_puffttl, e.m_spawntime, e.m_speed, e.m_dispfactor, e.m_intense};
            break;
        }
        case EFFECT_UNDEFINED: {
            const auto &e = *static_cast<const SpawnEffectSound *>(props);
            const auto end = std::find(std::begin(e.m_name), std::end(e.m_name), L'\0');
            if (end == std::end(e.m_name)) return std::nullopt;
            state.effect = SpawnerSound{e.m_pan0, e.m_pan1, e.m_vol0, e.m_vol1, e.m_attn, {e.m_name, end}};
            break;
        }
        case EFFECT_LIGHTENING: {
            const auto &e = *static_cast<const SpawnEffectLightening *>(props);
            if (e.m_Width <= 0) return std::nullopt;
            int pair = -1;
            if (e.m_Pair) {
                const auto found = properties.find(e.m_Pair);
                if (found == properties.end()) return std::nullopt;
                pair = found->second;
            }
            state.effect = SpawnerLightning{e.m_ttl, e.m_Width, e.m_Dispers, e.m_Color, pair};
            break;
        }
        default: return std::nullopt;
        }
        states.push_back(std::move(state));
    }
    return encode_effect_spawners(states, m_AllObjects.size());
}

void CMatrixMap::RestoreEffectSpawners(std::span<const EffectSpawnerState> states) {
    if (m_EffectSpawners) {
        for (int i = 0; i < m_EffectSpawnersCnt; ++i) m_EffectSpawners[i].~CEffectSpawner();
        HFree(m_EffectSpawners, g_MatrixHeap);
        m_EffectSpawners = nullptr;
    }
    m_EffectSpawnersCnt = 0;
    if (states.empty()) return;
    m_EffectSpawners = static_cast<CEffectSpawner *>(HAlloc(states.size() * sizeof(CEffectSpawner), g_MatrixHeap));
    for (const auto &s : states) {
        auto *under = s.under >= 0 ? m_AllObjects[s.under] :
            s.under == -2 ? TRACE_STOP_LANDSCAPE : TRACE_STOP_NONE;
        const auto add = [&](SpawnEffectProps &props, EEffectType type) {
            props.m_Type = type;
            props.m_Pos = s.position;
            new (&m_EffectSpawners[m_EffectSpawnersCnt])
                CEffectSpawner(s.min_period, s.max_period, s.next, s.expires, under, &props);
            ++m_EffectSpawnersCnt;
        };
        std::visit([&](const auto &e) {
            using Effect = std::remove_cvref_t<decltype(e)>;
            if constexpr (std::is_same_v<Effect, SpawnerSmoke>) {
                SpawnEffectSmoke props;
                props.m_ttl = e.ttl;
                props.m_puffttl = e.puff_ttl;
                props.m_spawntime = e.spawn_time;
                props.m_speed = e.speed;
                props.m_color = e.color;
                props.m_intense = e.intense != 0;
                add(props, EFFECT_SMOKE);
            }
            else if constexpr (std::is_same_v<Effect, SpawnerFire>) {
                SpawnEffectFire props;
                props.m_ttl = e.ttl;
                props.m_puffttl = e.puff_ttl;
                props.m_spawntime = e.spawn_time;
                props.m_speed = e.speed;
                props.m_dispfactor = e.dispersion;
                props.m_intense = e.intense != 0;
                add(props, EFFECT_FIRE);
            }
            else if constexpr (std::is_same_v<Effect, SpawnerSound>) {
                SpawnEffectSound props;
                props.m_pan0 = e.pan_left;
                props.m_pan1 = e.pan_right;
                props.m_vol0 = e.volume_near;
                props.m_vol1 = e.volume_far;
                props.m_attn = e.attenuation;
                std::copy(e.name.begin(), e.name.end(), props.m_name);
                add(props, EFFECT_UNDEFINED);
            }
            else {
                SpawnEffectLightening props;
                props.m_ttl = e.ttl;
                props.m_Width = e.width;
                props.m_Dispers = e.dispersion;
                props.m_Color = e.color;
                add(props, EFFECT_LIGHTENING);
            }
        }, s.effect);
    }
    for (std::size_t i = 0; i < states.size(); ++i) {
        const auto *lightning = std::get_if<SpawnerLightning>(&states[i].effect);
        if (lightning && lightning->pair >= 0)
            static_cast<SpawnEffectLightening *>(m_EffectSpawners[i].m_Props)->m_Pair =
                static_cast<SpawnEffectLightening *>(m_EffectSpawners[lightning->pair].m_Props);
    }
}

std::optional<BattleSnapshot::Snapshot> CMatrixMap::CaptureBattleSnapshot(const BattleSnapshot::Identity &identity,
                                                                        BattleSnapshot::Boundary boundary) const {
    const auto unavailable = [](std::string_view reason) -> std::optional<BattleSnapshot::Snapshot> {
        lgr.warning("Snapshot capture unavailable: {}")(reason);
        return std::nullopt;
    };
    if (this != g_MatrixMap) return unavailable("inactive map");
    auto roster = CaptureObjectRoster();
    auto rng = random::capture_simulation();
    const auto clock = g_MatrixMap->CaptureClock();
    if (!roster) return unavailable("object roster");
    if (!rng || std::uint32_t(clock.time_ms) != boundary.time_ms) return unavailable("simulation clock or RNG");
    for (auto *effect = m_EffectsFirst; effect; effect = effect->m_Next)
        if (!supported_effect(*effect)) return unavailable(std::format("effect type {}", int(effect->GetType())));

    auto objects = m_AllObjects;
    objects.resize(roster->objects.size(), nullptr);
    for (const auto &queue : roster->production) {
        auto *item = objects[queue.building_slot]->AsBuilding()->m_BS.m_Top;
        for (auto slot : queue.items) {
            if (slot >= roster->map_object_count) objects[slot] = item;
            item = item->m_NextStackItem;
        }
    }
    std::vector<std::string> object_records;
    object_records.reserve(objects.size());
    for (std::size_t slot = 0; slot < objects.size(); ++slot) {
        if (!objects[slot]) return unavailable(std::format("unbound object slot {}", slot));
        auto record = capture_object(*objects[slot], slot >= roster->map_object_count);
        if (!record)
            return unavailable(std::format("object type {}, ID {}, slot {}", int(objects[slot]->GetObjectType()),
                                           objects[slot]->GetSimId(), slot));
        object_records.push_back(std::move(*record));
    }

    std::vector<std::string> group_records;
    std::vector<std::string> tactics_records;
    for (const auto &side : std::span(m_Side, m_SideCnt)) {
        const auto groups = capture_player_groups(side);
        auto encoded = groups ? encode_player_groups(*groups) : std::nullopt;
        auto tactics = g_MatrixMap->CaptureSideTactics(side);
        if (!encoded || !tactics)
            return unavailable(std::format("side {} {}", side.m_Id, !encoded ? "player groups" : "tactics"));
        group_records.push_back(std::move(*encoded));
        tactics_records.push_back(std::move(*tactics));
    }
    auto effects = capture_projectiles();
    auto map_record = encode_map_clock(clock);
    auto side_records = encode_side_economy(g_MatrixMap->CaptureSideEconomy());
    auto object_section = encode_scene_records(object_records);
    auto effect_section = effects ? encode_projectiles(*effects) : std::nullopt;
    auto roster_record = encode_object_roster(*roster);
    auto group_section = encode_scene_records(group_records);
    auto tactics_section = encode_scene_records(tactics_records);
    auto spawn_section = CaptureEffectSpawners();
    SpatialState spatial;
    std::unordered_map<const CMatrixMapStatic *, std::uint32_t> object_slots;
    object_slots.reserve(roster->map_object_count);
    for (std::uint32_t slot = 0; slot < roster->map_object_count; ++slot) {
        object_slots.emplace(objects[slot], slot);
        spatial.near_bases.push_back(objects[slot]->m_NearBaseCnt);
    }
    std::vector<int> memberships(roster->map_object_count);
    // JoinToGroup stores each object's groups in this same traversal order.
    for (int x = 0; x < m_GroupSize.x; ++x) {
        for (int y = 0; y < m_GroupSize.y; ++y) {
            const auto *group = m_Group[x + y * m_GroupSize.x];
            if (!group) continue;
            auto &state = spatial.groups.emplace_back(SpatialGroup{std::uint32_t(x * m_GroupSize.y + y),
                group->GetMaxZObj(), group->GetMaxZObjRobots(), group->IsBaseOn(), {}});
            for (int i = 0; i < group->ObjectsCnt(); ++i) {
                const auto *object = group->GetObject(i);
                const auto found = object_slots.find(object);
                if (found == object_slots.end()) return unavailable("unbound spatial group member");
                auto &index = memberships[found->second];
                if (index >= object->m_InCnt || object->m_InGroups[index++] != group)
                    return unavailable(std::format("spatial groups for object slot {}", found->second));
                state.members.push_back(found->second);
            }
        }
    }
    for (std::uint32_t slot = 0; slot < roster->map_object_count; ++slot)
        if (memberships[slot] != objects[slot]->m_InCnt)
            return unavailable(std::format("spatial membership count for object slot {}", slot));
    auto spatial_section = encode_spatial_state(spatial, std::size_t(m_GroupSize.x) * m_GroupSize.y);
    if (!map_record || !side_records) return unavailable("map clock or side economy");
    if (!effect_section || !spawn_section) return unavailable(!effect_section ? "projectiles" : "effect spawners");
    if (!object_section || !roster_record || !group_section || !spatial_section || !tactics_section)
        return unavailable("world section encoding");
    Snapshot snapshot{identity, boundary, *rng, roster->last_sim_id,
                    {{SectionKind::map, std::move(*map_record)}, {SectionKind::sides, std::move(*side_records)},
                     {SectionKind::objects, std::move(*object_section)}, {SectionKind::effects, std::move(*effect_section)},
                     {SectionKind::object_roster, std::move(*roster_record)},
                     {SectionKind::player_groups, std::move(*group_section)},
                     {SectionKind::effect_spawners, std::move(*spawn_section)},
                     {SectionKind::spatial_groups, std::move(*spatial_section)},
                     {SectionKind::side_tactics, std::move(*tactics_section)}}};
    if (Mods::switches().order_queue) {
        std::vector<std::string> queues;
        for (const auto &side : std::span(m_Side, m_SideCnt))
            queues.push_back(side.QueuedOrders().Save());
        auto section = encode_scene_records(queues);
        if (!section)
            return unavailable("order queues");
        snapshot.sections.push_back({SectionKind::order_queues, std::move(*section)});
    }
    if (Mods::switches().formations) {
        std::vector<std::string> formations;
        for (const auto &side : std::span(m_Side, m_SideCnt))
            formations.push_back(side.FormationState().Save());
        auto section = encode_scene_records(formations);
        if (!section)
            return unavailable("formations");
        snapshot.sections.push_back({SectionKind::formations, std::move(*section)});
    }
    return snapshot;
}

bool CMatrixMap::RestoreBattleSnapshot(const BattleSnapshot::Snapshot &snapshot) {
    constexpr std::array kinds{SectionKind::map, SectionKind::sides, SectionKind::objects, SectionKind::effects,
                               SectionKind::object_roster, SectionKind::player_groups, SectionKind::effect_spawners,
                               SectionKind::spatial_groups, SectionKind::side_tactics};
    const bool queued_orders = Mods::switches().order_queue;
    const bool formations_enabled = Mods::switches().formations;
    if (this != g_MatrixMap || m_NextLogicObject || m_EffectsInTakt ||
        snapshot.sections.size() != kinds.size() + std::size_t(queued_orders) + std::size_t(formations_enabled))
        return false;
    for (std::size_t i = 0; i < kinds.size(); ++i)
        if (snapshot.sections[i].kind != kinds[i]) return false;
    for (auto *effect = m_EffectsFirst; effect; effect = effect->m_Next)
        if (!effect->IsCosmetic()) return false;

    auto clock = decode_map_clock(snapshot.sections[0].bytes);
    auto sides = decode_side_economy(snapshot.sections[1].bytes);
    auto effects = decode_projectiles(snapshot.sections[3].bytes);
    auto roster = decode_object_roster(snapshot.sections[4].bytes, snapshot.next_sim_id);
    auto group_records = decode_scene_records(snapshot.sections[5].bytes, m_SideCnt);
    if (!clock || !sides || !effects || !roster || !group_records || std::uint32_t(clock->time_ms) != snapshot.boundary.time_ms)
        return false;
    auto records = decode_scene_records(snapshot.sections[2].bytes, roster->objects.size());
    auto spawners = decode_effect_spawners(snapshot.sections[6].bytes, roster->map_object_count);
    auto spatial = decode_spatial_state(snapshot.sections[7].bytes, std::size_t(m_GroupSize.x) * m_GroupSize.y,
                                        roster->map_object_count);
    auto tactics_records = decode_scene_records(snapshot.sections[8].bytes, m_SideCnt);
    if (!records || !spatial || !spawners || !tactics_records) return false;
    std::vector<OrderQueue> queues;
    if (queued_orders) {
        const auto &section = snapshot.sections[kinds.size()];
        if (section.kind != SectionKind::order_queues) return false;
        const auto encoded = decode_scene_records(section.bytes, m_SideCnt);
        if (!encoded) return false;
        for (int i = 0; i < m_SideCnt; ++i) {
            auto queue = OrderQueue::Load((*encoded)[i], m_Side[i].m_Id, roster->last_sim_id);
            if (!queue) return false;
            queues.push_back(std::move(*queue));
        }
    }
    std::vector<Formations> formations;
    if (formations_enabled) {
        const auto &section = snapshot.sections.back();
        if (section.kind != SectionKind::formations) return false;
        const auto encoded = decode_scene_records(section.bytes, m_SideCnt);
        if (!encoded) return false;
        for (const auto bytes : *encoded) {
            auto state = Formations::Load(bytes, roster->last_sim_id);
            if (!state) return false;
            formations.push_back(std::move(*state));
        }
    }
    std::vector<SideTactics> tactics;
    for (const auto bytes : *tactics_records) {
        auto side = decode_side_tactics(bytes, m_RN.m_RegionCnt);
        if (!side) return false;
        tactics.push_back(std::move(*side));
    }
    std::vector<CMatrixMapGroup *> spatial_groups;
    for (int x = 0; x < m_GroupSize.x; ++x) {
        for (int y = 0; y < m_GroupSize.y; ++y) {
            auto *group = GetGroupByIndex(x, y);
            if (!group) continue;
            const auto index = spatial_groups.size();
            if (index >= spatial->groups.size() || spatial->groups[index].index != std::uint32_t(x * m_GroupSize.y + y))
                return false;
            spatial_groups.push_back(group);
        }
    }
    if (spatial_groups.size() != spatial->groups.size()) return false;
    for (const auto &s : *spawners) {
        if (s.under < 0) continue;
        const auto type = roster->objects[s.under].type;
        if (type != OBJECT_TYPE_BUILDING && type != OBJECT_TYPE_MAPOBJECT) return false;
    }
    std::vector<std::vector<PlayerGroup>> groups;
    for (const auto bytes : *group_records) {
        auto side = decode_player_groups(bytes);
        if (!side) return false;
        groups.push_back(std::move(*side));
    }

    std::vector<bool> queued(roster->objects.size(), false);
    for (const auto &queue : roster->production)
        for (auto slot : queue.items) queued[slot] = true;
    std::vector<SceneObject> objects;
    objects.reserve(records->size());
    for (std::size_t i = 0; i < records->size(); ++i) {
        auto object = decode_object((*records)[i], roster->objects[i], queued[i], m_RN.m_ZoneCnt);
        if (!object) return false;
        objects.push_back(std::move(*object));
    }
    const auto unknown = objects.size();
    std::array<std::size_t, MAX_ALWAYS_DRAW_OBJ> aircraft;
    aircraft.fill(unknown);
    std::size_t aircraft_count = 0;
    std::unordered_map<int, std::size_t> slots_by_id;
    for (std::size_t i = 0; i < roster->map_object_count; ++i)
        if (roster->objects[i].sim_id) slots_by_id.emplace(int(roster->objects[i].sim_id), i);
    for (std::size_t i = 0; i < objects.size(); ++i) {
        if (const auto *flyer = std::get_if<FlyerState>(&objects[i])) {
            if (roster->objects[i].sim_id == 0 || aircraft[flyer->air_slot] != unknown) return false;
            aircraft[flyer->air_slot] = i;
            ++aircraft_count;
            if (flyer->cargo) {
                const auto cargo = slots_by_id.find(flyer->cargo);
                if (cargo == slots_by_id.end()) return false;
                const auto *robot = std::get_if<LiveRobot>(&objects[cargo->second]);
                if (!robot || !robot->state.air || robot->state.air->carrier != int(roster->objects[i].sim_id)) return false;
            }
        }
        else if (const auto *robot = std::get_if<LiveRobot>(&objects[i]); robot && robot->state.air && robot->state.air->carrier) {
            const auto carrier = slots_by_id.find(robot->state.air->carrier);
            if (carrier == slots_by_id.end()) return false;
            const auto *flyer = std::get_if<FlyerState>(&objects[carrier->second]);
            if (!flyer || flyer->cargo != int(roster->objects[i].sim_id)) return false;
        }
    }
    for (std::size_t i = 0; i < aircraft_count; ++i)
        if (aircraft[i] == unknown) return false;

    std::vector<CMatrixMapStatic *> replace;
    std::vector<CMatrixMapStatic *> replace_aircraft;
    std::vector<CMatrixBuilding *> buildings;
    std::vector<CMatrixMapObject *> scenery;
    std::unordered_map<int, CMatrixMapObject *> scenery_by_uid;
    for (auto *object : m_AllObjects) {
        if (object->IsBuilding() && object->AsBuilding()->m_BS.GetItemsCnt() == 0)
            buildings.push_back(object->AsBuilding());
        else if (object->IsRobot() || object->IsCannon())
            replace.push_back(object);
        else if (object->IsFlyer())
            replace_aircraft.push_back(object);
        else if (object->GetObjectType() == OBJECT_TYPE_MAPOBJECT) {
            auto *prop = static_cast<CMatrixMapObject *>(object);
            scenery.push_back(prop);
            if (prop->m_UID >= 0 && !scenery_by_uid.emplace(prop->m_UID, prop).second) return false;
        }
        else return false;
    }
    std::vector<CMatrixMapStatic *> bindings(objects.size(), nullptr);
    for (std::size_t i = 0; i < objects.size(); ++i) {
        const auto *state = std::get_if<BuildingState>(&objects[i]);
        if (!state) continue;
        const auto building = std::find_if(buildings.begin(), buildings.end(), [&](const auto *b) {
            return b->m_Kind == state->kind && b->m_Angle == state->angle && b->m_Pos == state->position;
        });
        if (building == buildings.end()) return false;
        bindings[i] = *building;
        buildings.erase(building);
    }
    const auto unbound_slot = objects.size();
    std::vector<std::array<std::size_t, 2>> demolition_slots(buildings.size(), {unbound_slot, unbound_slot});
    std::unordered_set<CMatrixMapObject *> matched_scenery;
    for (std::size_t i = 0; i < objects.size(); ++i) {
        const auto *prop = std::get_if<MapPropState>(&objects[i]);
        if (!prop || prop->uid < 0) continue;
        const auto match = scenery_by_uid.find(prop->uid);
        if (match == scenery_by_uid.end() || !match->second->MatchesSnapshotPlacement(*prop) ||
            !matched_scenery.insert(match->second).second)
            return false;
        bindings[i] = match->second;
    }
    for (std::size_t i = 0; i < objects.size(); ++i) {
        const auto *prop = std::get_if<MapPropState>(&objects[i]);
        if (!prop || prop->uid >= 0) continue;
        CMatrixMapObject *match = nullptr;
        for (auto *candidate : scenery) {
            if (matched_scenery.contains(candidate) || !candidate->MatchesSnapshotPlacement(*prop)) continue;
            if (match) return false;
            match = candidate;
        }
        if (match) {
            bindings[i] = match;
            matched_scenery.insert(match);
            continue;
        }
        if (prop->ruin_kind < 0 || i >= roster->map_object_count) return false;
        const D3DXVECTOR2 position(prop->position.x, prop->position.y);
        const auto building = std::find_if(buildings.begin(), buildings.end(), [&](const auto *b) {
            return b->m_Kind == prop->ruin_kind && b->m_Angle == prop->ruin_angle && b->m_Pos == position;
        });
        if (building == buildings.end() || prop->position.z != GetZ(position.x, position.y)) return false;
        auto &slot = demolition_slots[building - buildings.begin()][prop->ruin_overlay];
        if (slot != unbound_slot) return false;
        slot = i;
    }
    if (matched_scenery.size() != scenery.size()) return false;
    for (std::size_t i = 0; i < buildings.size(); ++i) {
        const auto &slots = demolition_slots[i];
        if (slots[0] == unbound_slot || (buildings[i]->m_Kind != BUILDING_BASE && slots[1] == unbound_slot))
            return false;
    }

    using Staged = std::unique_ptr<CMatrixMapStatic, decltype(&delete_staged)>;
    std::vector<Staged> staged;
    staged.reserve(objects.size());
    for (std::size_t i = 0; i < objects.size(); ++i) {
        const bool map_owned = bindings[i] != nullptr;
        if (const auto *robot = std::get_if<LiveRobot>(&objects[i]))
            bindings[i] = CMatrixRobotAI::RecreateAssembly(robot->assembly);
        else if (const auto *assembly = std::get_if<RobotAssembly>(&objects[i])) {
            auto *robot = CMatrixRobotAI::RecreateAssembly(*assembly);
            // Queued robots have no navigation cell until deployment. Using the
            // factory's cell early changes the AI's region and place assignments.
            if (robot) robot->m_MapX = robot->m_MapY = 0;
            bindings[i] = robot;
        }
        else if (const auto *cannon = std::get_if<CannonState>(&objects[i]))
            bindings[i] = CMatrixCannon::RecreateDeployedCannon(*cannon);
        else if (const auto *pending = std::get_if<QueuedCannon>(&objects[i]))
            bindings[i] = CMatrixCannon::RecreateQueuedCannon(*pending);
        else if (const auto *wreck = std::get_if<RobotWreck>(&objects[i]))
            bindings[i] = CMatrixRobotAI::RecreateWreck(*wreck);
        else if (const auto *wreck = std::get_if<CannonWreck>(&objects[i]))
            bindings[i] = CMatrixCannon::RecreateWreck(*wreck);
        else if (const auto *state = std::get_if<FlyerState>(&objects[i])) {
            Staged flyer(HNew(g_MatrixHeap) CMatrixFlyer, delete_staged);
            if (!static_cast<CMatrixFlyer *>(flyer.get())->RestoreSnapshotState(*state)) return false;
            bindings[i] = flyer.release();
        }
        else if (!map_owned && std::holds_alternative<MapPropState>(objects[i]))
            bindings[i] = HNew(g_MatrixHeap) CMatrixMapObject;
        if (!bindings[i]) return false;
        staged.emplace_back(map_owned ? nullptr : bindings[i], delete_staged);
    }

    // Load the primary mesh before the overlay, as demolition does in a running battle.
    for (const auto &slots : demolition_slots) {
        for (const auto slot : slots) {
            if (slot == unbound_slot) continue;
            const auto &prop = std::get<MapPropState>(objects[slot]);
            static_cast<CMatrixMapObject *>(bindings[slot])->InitAsBaseRuins(
                D3DXVECTOR2(prop.position.x, prop.position.y), prop.ruin_angle, prop.ruin_kind, prop.ruin_overlay != 0);
        }
    }

    for (std::size_t i = 0; i < objects.size(); ++i)
        if (const auto *prop = std::get_if<MapPropState>(&objects[i]))
            if (!static_cast<CMatrixMapObject *>(bindings[i])->PrepareSnapshotModel(*prop)) return false;
    for (auto *object : replace_aircraft) StaticDelete(object);
    for (auto *object : replace) StaticDelete(object);
    for (auto *building : buildings) StaticDelete(building);
    // Production belongs to the owner at the snapshot boundary. A captured
    // factory can already be building turrets for its new side.
    for (const auto &queue : roster->production) {
        const auto slot = queue.building_slot;
        const auto *state = std::get_if<BuildingState>(&objects[slot]);
        if (!state || !bindings[slot]->IsBuilding()) return false;
        bindings[slot]->AsBuilding()->m_Side = state->side;
    }
    for (std::size_t i = 0; i < roster->map_object_count; ++i) {
        if (!staged[i]) continue;
        AddObject(staged[i].get(), false);
        staged[i].release();
    }
    if (!RestoreObjectRoster(*roster, bindings)) return false;
    for (auto &object : staged) object.release();
    if (!g_MatrixMap->RestoreClockAndEconomy(*clock, *sides)) return false;

    m_AD_Obj_cnt = int(aircraft_count);
    for (std::size_t i = 0; i < aircraft_count; ++i) {
        const auto slot = aircraft[i];
        auto *flyer = static_cast<CMatrixFlyer *>(bindings[slot]);
        auto &state = std::get<FlyerState>(objects[slot]);
        m_AD_Obj[i] = flyer;
        flyer->RestoreCargo(state, state.cargo ? bindings[slots_by_id.at(state.cargo)]->AsRobot() : nullptr);
    }

    for (std::size_t i = 0; i < objects.size(); ++i) {
        auto *object = bindings[i];
        if (const auto *robot = std::get_if<LiveRobot>(&objects[i])) {
            auto *base = Commands::find(robot->base);
            if (robot->base && (!base || !base->IsBuilding())) return false;
            auto *unit = object->AsRobot();
            unit->SetBase(base ? base->AsBuilding() : nullptr);
            if (!unit->RestoreMotion(robot->state.motion)) return false;
            if (robot->state.air) {
                const auto &air = *robot->state.air;
                auto *carrier = air.carrier ? static_cast<CMatrixFlyer *>(bindings[slots_by_id.at(air.carrier)]) : nullptr;
                if (!unit->RestoreAirState(air, carrier)) return false;
            }
            if (!unit->RestoreOrders(robot->state.orders) || !unit->RestoreCombat(robot->combat) ||
                !restore_robot_environment(*unit->GetEnv(), robot->environment) || !unit->RestoreSnapshotPose(robot->pose))
                return false;
        }
        else if (const auto *building = std::get_if<BuildingState>(&objects[i])) {
            if (!object->AsBuilding()->RestoreSnapshotState(*building)) return false;
        }
        else if (const auto *cannon = std::get_if<CannonState>(&objects[i])) {
            if (!object->AsCannon()->RestoreSnapshotState(*cannon)) return false;
        }
        else if (const auto *wreck = std::get_if<RobotWreck>(&objects[i])) {
            auto *base = Commands::find(wreck->wreck.parent);
            if (wreck->wreck.parent && (!base || !base->IsBuilding())) return false;
            object->AsRobot()->SetBase(base ? base->AsBuilding() : nullptr);
            object->AsRobot()->m_TimeWithBase = wreck->wreck.base_time;
        }
        else if (const auto *wreck = std::get_if<CannonWreck>(&objects[i])) {
            auto *base = Commands::find(wreck->wreck.parent);
            if (wreck->wreck.parent && (!base || !base->IsBuilding())) return false;
            object->AsCannon()->m_ParentBuilding = base ? base->AsBuilding() : nullptr;
        }
        else if (std::holds_alternative<QueuedCannon>(objects[i])) {
            object->JoinToGroup();
        }
        else if (const auto *prop = std::get_if<MapPropState>(&objects[i])) {
            if (!static_cast<CMatrixMapObject *>(object)->RestoreSnapshotState(*prop)) return false;
        }
    }
    for (std::size_t i = 0; i < groups.size(); ++i)
        if (!restore_player_groups(m_Side[i], groups[i]) || !g_MatrixMap->RestoreSideTactics(m_Side[i], tactics[i]))
            return false;
    for (std::size_t i = 0; i < queues.size(); ++i)
        m_Side[i].RestoreQueuedOrders(std::move(queues[i]));
    for (std::size_t i = 0; i < formations.size(); ++i)
        m_Side[i].RestoreFormations(std::move(formations[i]));
    // Keep the host's query order and cached height limits after object geometry is restored.
    for (std::size_t i = 0; i < roster->map_object_count; ++i) {
        bindings[i]->m_InCnt = 0;
        bindings[i]->m_NearBaseCnt = spatial->near_bases[i];
    }
    for (std::size_t i = 0; i < spatial_groups.size(); ++i) {
        auto &group = *spatial_groups[i];
        const auto &state = spatial->groups[i];
        group.m_ObjectsContained = 0;
        for (auto slot : state.members) {
            auto *object = bindings[slot];
            group.AddObject(object);
            object->m_InGroups[object->m_InCnt++] = &group;
        }
        group.m_maxz_obj = state.max_object_z;
        group.m_maxz_obj_robots = state.max_robot_z;
        INITFLAG(group.m_Flags, GRPFLAG_HASBASE, state.has_base);
    }
    RestoreEffectSpawners(*spawners);
    return restore_projectiles(*effects) && random::restore_simulation(snapshot.rng);
}
