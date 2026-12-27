// MatrixGame - licensed under GPLv2 or any later version.
#include "BattleSnapshot.hpp"
#include "BattleSnapshotAI.hpp"
#include "BattleSnapshotCombat.hpp"
#include "BattleSnapshotFlyer.hpp"
#include "BattleSnapshotProjectiles.hpp"
#include "BattleSnapshotRobot.hpp"
#include "BattleSnapshotScene.hpp"
#include "BattleSnapshotSpawners.hpp"
#include "BattleSnapshotWorld.hpp"
#include "BattleSnapshotWreck.hpp"
#include "MatrixObject.hpp"
#include "MatrixObjectCannon.hpp"
#include "Effects/MatrixEffectFlame.hpp"
#include "Effects/MatrixEffectRepair.hpp"

#include "CRC32.hpp"

#include <zlib.h>

#include <bit>
#include <cmath>
#include <limits>
#include <type_traits>
#include <unordered_set>

namespace BattleSnapshot {
namespace {

constexpr std::string_view magic = "PBOS";
constexpr std::uint32_t version = 3;
constexpr std::uint32_t max_identity_field = 128;
constexpr auto last_section = static_cast<std::uint32_t>(SectionKind::formations);
constexpr auto int_max = static_cast<std::uint32_t>(std::numeric_limits<int>::max());
constexpr std::size_t roster_header_bytes = 24;
constexpr std::size_t object_identity_bytes = 16;
constexpr std::size_t queue_header_bytes = 12;
constexpr std::size_t flame_puff_bytes = 14 * 4;

void write_int(std::string &out, std::uint64_t value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) {
        out.push_back(static_cast<char>(value & 0xff));
        value >>= 8;
    }
}

void write_bytes(std::string &out, std::string_view bytes) {
    write_int(out, bytes.size(), 4);
    out.append(bytes);
}

class Reader {
public:
    explicit Reader(std::string_view bytes) : bytes_(bytes) {}
    std::string_view take(std::size_t count) {
        if (count > bytes_.size()) {
            valid_ = false;
            return {};
        }
        const auto value = bytes_.substr(0, count);
        bytes_.remove_prefix(count);
        return value;
    }
    std::uint64_t integer(unsigned width) {
        std::uint64_t result = 0;
        unsigned shift = 0;
        for (unsigned char byte : take(width)) {
            result |= std::uint64_t{byte} << shift;
            shift += 8;
        }
        return result;
    }
    std::uint32_t u32() { return static_cast<std::uint32_t>(integer(4)); }
    std::string_view sized(std::uint32_t limit) {
        const auto size = u32();
        if (size > limit) {
            valid_ = false;
            return {};
        }
        return take(size);
    }
    bool done() const { return valid_ && bytes_.empty(); }
    std::size_t remaining() const { return bytes_.size(); }

private:
    std::string_view bytes_;
    bool valid_ = true;
};

void write_road_alternatives(std::string &bytes, std::span<const RoadAlternative> alternatives) {
    write_int(bytes, alternatives.size(), 4);
    for (const auto &alternative : alternatives) {
        write_int(bytes, std::bit_cast<std::uint32_t>(alternative.distance), 4);
        write_int(bytes, alternative.steps.size(), 4);
        for (const auto &step : alternative.steps) {
            write_int(bytes, std::bit_cast<std::uint32_t>(step.road), 4);
            write_int(bytes, std::bit_cast<std::uint32_t>(step.junction), 4);
        }
    }
}

bool read_road_alternatives(Reader &in, std::vector<RoadAlternative> &alternatives) {
    const auto count = in.u32();
    if (count > in.remaining() / 8) return false;
    alternatives.resize(count);
    for (auto &alternative : alternatives) {
        alternative.distance = std::bit_cast<int>(in.u32());
        const auto steps = in.u32();
        if (steps > in.remaining() / 8) return false;
        alternative.steps.resize(steps);
        for (auto &step : alternative.steps) {
            step.road = std::bit_cast<int>(in.u32());
            step.junction = std::bit_cast<int>(in.u32());
        }
    }
    return true;
}

std::uint32_t checksum(std::string_view bytes) {
    return Base::CalcCRC32(bytes.data(), static_cast<int>(bytes.size()));
}

bool valid_boundary(Boundary boundary) {
    return boundary.step_ms > 0 && boundary.step_ms <= boundary.turn_ms &&
           boundary.turn_ms % boundary.step_ms == 0 &&
           (std::uint64_t{boundary.turn} + 1) * boundary.turn_ms == std::uint64_t{boundary.time_ms} + boundary.step_ms &&
           boundary.time_ms <= int_max && boundary.turn_ms <= int_max;
}

bool valid_state(const Snapshot &snapshot) {
    const auto &rng = snapshot.rng;
    return valid_boundary(snapshot.boundary) && snapshot.next_sim_id <= int_max &&
           (rng.mode == random::Mode::LegacyCRT ||
            (rng.mode == random::Mode::ParkMiller && rng.value > 0 && rng.value < random::park_miller_modulus));
}

// Keep the fixed fields in the same order in both directions. The variable
// route and order arrays follow them so their lengths can be checked first.
template<class Motion, class Field>
void robot_motion_fields(Motion &m, Field field) {
    field(m.cell.x, m.cell.y, m.destination.x, m.destination.y,
          m.current_zone, m.destination_zone, m.next_zone_index, m.waypoint_index,
          m.path_length, m.path_progress, m.last_progress_position.x, m.last_progress_position.y,
          m.last_progress_time, m.position.x, m.position.y, m.forward.x, m.forward.y, m.forward.z,
          m.velocity.x, m.velocity.y, m.velocity.z, m.avoidance.x, m.avoidance.y, m.avoidance.z,
          m.speed, m.group_speed, m.collision_speed, m.step_scale,
          m.collisions, m.collision_weight, m.collision_weight_2);
}

template<class Assembly, class Field>
void robot_assembly_fields(Assembly &a, Field field) {
    field(a.side, a.team, a.logic_group, a.state, a.flags, a.hit_points, a.max_hit_points, a.self_repair,
          a.position.x, a.position.y, a.forward.x, a.forward.y, a.forward.z,
          a.hull_forward.x, a.hull_forward.y, a.hull_forward.z);
}

template<class Air, class Field>
void robot_air_fields(Air &air, Field field) {
    field(air.carrier, air.center.x, air.center.y, air.center.z, air.radius, air.falling_speed);
    for (auto &row : air.matrix.m)
        for (auto &value : row) field(value);
}

template<class Clock, class Field>
void map_clock_fields(Clock &c, Field field) {
    field(c.time_ms, c.next_side_tick, c.last_gather, c.status_check, c.remaining_objectives, c.flags, c.absent_sides,
          c.human_sides);
    for (auto &clock : c.maintenance) field(clock);
}

template<class Timing, class Field>
void weapon_timing_fields(Timing &w, Field field) {
    field(w.type, w.flags, w.skip_owner, w.shots, w.credited_side, w.time, w.cooldown, w.distance, w.coefficient,
          w.position.x, w.position.y, w.position.z, w.direction.x, w.direction.y, w.direction.z,
          w.velocity.x, w.velocity.y, w.velocity.z);
}

template<class Status, class Field>
void damage_status_fields(Status &s, Field field) {
    field(s.health, s.max_health, s.flags, s.ablaze_ms, s.shorted_ms, s.next_ablaze, s.next_shorted, s.credited_side);
}

template<class Weapon, class Field>
void bot_weapon_fields(Weapon &w, Field field) {
    weapon_timing_fields(w.timing, field);
    field(w.heat, w.heat_ms, w.cooling_ms, w.heat_gain, w.cooling_loss, w.enabled);
}

template<class State, class Field>
void robot_combat_fields(State &c, Field field) {
    damage_status_fields(c.damage, field);
    field(c.aim.x, c.aim.y, c.aim.z, c.strength, c.turn_sign, c.hull_turn_ticks);
}

template<class Environment, class Field>
void robot_environment_fields(Environment &e, Field field) {
    field(e.enemy_kind, e.order_no_break, e.target, e.attack_target, e.last_target, e.target_change,
          e.repair_change, e.target_angle, e.place, e.last_place_failure, e.extra_place.x, e.extra_place.y,
          e.last_fire, e.last_hit_target, e.last_hit_enemy, e.last_hit_friendly);
}

constexpr auto bad_place_slots = std::extent_v<decltype(CInfo::m_BadPlace)>;
constexpr auto bad_coordinate_slots = std::extent_v<decltype(CInfo::m_BadCoord)>;
constexpr auto ignored_slots = std::extent_v<decltype(CInfo::m_Ignore)>;
constexpr std::size_t environment_fixed_bytes = (16 + 4) * 4;
constexpr std::size_t environment_contact_bytes = 12;

template<class Source, class Field>
void projectile_source_fields(Source &source, Field field) {
    field(source.owner_id, source.weapon_slot, source.skip_owner, source.retired_side,
          source.retired_aim.x, source.retired_aim.y, source.retired_aim.z);
}

template<class State, class Field>
void plasma_fields(State &p, Field field) {
    projectile_source_fields(p.source, field);
    field(p.remaining, p.position.x, p.position.y, p.position.z, p.direction.x, p.direction.y, p.direction.z,
          p.end.x, p.end.y, p.end.z);
}

template<class State, class Field>
void shell_fields(State &p, Field field) {
    projectile_source_fields(p.source, field);
    field(p.weapon, p.side, p.time, p.distance, p.max_distance, p.retired_range,
          p.start.x, p.start.y, p.start.z, p.position.x, p.position.y, p.position.z,
          p.velocity.x, p.velocity.y, p.velocity.z, p.target.x, p.target.y, p.target.z);
}

template<class State, class Field>
void missile_fields(State &p, Field field) {
    projectile_source_fields(p.source, field);
    field(p.weapon, p.side, p.target_id, p.target_kind, p.burnt, p.time, p.seek_at, p.reach, p.retired_range,
          p.start.x, p.start.y, p.start.z, p.position.x, p.position.y, p.position.z,
          p.velocity.x, p.velocity.y, p.velocity.z, p.target.x, p.target.y, p.target.z);
}

template<class State, class Field>
void bomb_fields(State &p, Field field) {
    projectile_source_fields(p.source, field);
    field(p.side, p.point_count, p.time, p.progress, p.speed, p.next_smoke, p.position.x, p.position.y, p.position.z);
    for (auto &point : p.points) field(point.x, point.y, point.z);
}

template<class State, class Field>
void blast_fields(State &p, Field field) {
    field(p.owner_id, p.side, p.light, p.time_left, p.inverse_lifetime, p.radius,
          p.position.x, p.position.y, p.position.z, p.rotation.x, p.rotation.y, p.rotation.z);
}

template<class State, class Field>
void flame_fields(State &p, Field field) {
    projectile_source_fields(p.source, field);
    field(p.lifetime, p.emitting);
}

template<class Puff, class Field>
void flame_puff_fields(Puff &p, Field field) {
    field(p.time, p.seek_at, p.smoke_at, p.position.x, p.position.y, p.position.z,
          p.direction.x, p.direction.y, p.direction.z, p.velocity.x, p.velocity.y, p.velocity.z, p.broken, p.signs);
}

template<class State, class Field>
void repair_fields(State &s, Field field) {
    projectile_source_fields(s.source, field);
    field(s.target, s.flags, s.time, s.seek_at, s.spawn_at, s.radius, s.amplitude, s.transition,
          s.position.x, s.position.y, s.position.z, s.direction.x, s.direction.y, s.direction.z);
}

template<class Side, class Field>
void side_economy_fields(Side &s, Field field) {
    field(s.side, s.status, s.robots, s.income_multiplier, s.last_bomb_time,
          s.waiting_design, s.last_design, s.previous_design, s.third_design);
    for (auto &resource : s.resources) field(resource);
    for (auto &statistic : s.statistics) field(statistic);
}

template<class Pilot, class Field>
void pilot_input_fields(Pilot &p, Field field) {
    field(p.pilot, p.object, p.keys, p.aim_time, p.aim.x, p.aim.y, p.aim.z,
          p.aim_rate.x, p.aim_rate.y, p.robot_max_speed);
}

template<class Building, class Field>
void building_fields(Building &b, Field field) {
    field(b.kind, b.angle, b.side, b.state, b.position.x, b.position.y, b.floor, b.hit_points,
          b.max_hit_points, b.flags, b.capture_color, b.resource_elapsed, b.capture_left,
          b.capture_erase, b.capture_paint, b.capture_seek, b.capture_request, b.capturer_id,
          b.capture_points, b.color_ready, b.under_attack, b.rally_side, b.rally.x, b.rally.y, b.turret_count,
          b.next_explosion, b.next_explosion_sound, b.repair_idle);
}

template<class Cannon, class Field>
void queued_cannon_fields(Cannon &c, Field field) {
    field(c.model, c.side, c.place, c.next_think, c.position.x, c.position.y,
          c.angle, c.height_offset, c.hit_points, c.max_hit_points);
}

template<class Group, class Field>
void player_group_fields(Group &g, Field field) {
    field(g.index, g.order, g.robots, g.target, g.region, g.flags, g.from.x, g.from.y, g.to.x, g.to.y,
          g.route.start, g.route.end);
}

} // namespace

bool valid_object_roster(const ObjectRoster &roster) {
    // Keep the 4.0 acceptance range and room for the next robot in the eight-byte field.
    if (roster.last_sim_id >= int_max || roster.last_collision_id >= std::numeric_limits<std::uint32_t>::max() ||
        roster.objects.size() > (max_bytes - roster_header_bytes) / object_identity_bytes ||
        roster.map_object_count > roster.objects.size() || roster.logic_order.size() > roster.map_object_count ||
        roster.production.size() > roster.map_object_count ||
        roster.logic_order.size() > (max_bytes - roster_header_bytes - roster.objects.size() * object_identity_bytes) / 4)
        return false;

    std::unordered_set<std::uint32_t> sim_ids;
    std::unordered_set<std::uint64_t> collision_ids;
    for (const auto &object : roster.objects) {
        if (object.type < OBJECT_TYPE_MAPOBJECT || object.type > OBJECT_TYPE_FLYER ||
            object.sim_id > roster.last_sim_id || object.collision_id > roster.last_collision_id ||
            (object.sim_id != 0 && !sim_ids.insert(object.sim_id).second))
            return false;
        if (object.type == OBJECT_TYPE_ROBOTAI) {
            if (object.collision_id == 0 || !collision_ids.insert(object.collision_id).second)
                return false;
        }
        else if (object.collision_id != 0) return false;
    }

    std::vector<bool> in_logic(roster.map_object_count);
    for (const auto slot : roster.logic_order) {
        if (slot >= roster.map_object_count || in_logic[slot] || roster.objects[slot].sim_id == 0)
            return false;
        in_logic[slot] = true;
    }

    std::size_t remaining = max_bytes - roster_header_bytes - roster.objects.size() * object_identity_bytes -
                            roster.logic_order.size() * 4;
    std::vector<bool> queued_cannons(roster.map_object_count);
    std::uint32_t previous_owner = 0;
    std::uint32_t next_detached = roster.map_object_count;
    for (const auto &queue : roster.production) {
        if (queue.building_slot < previous_owner || queue.building_slot >= roster.map_object_count ||
            roster.objects[queue.building_slot].type != OBJECT_TYPE_BUILDING || queue.elapsed_ms > int_max ||
            queue.items.size() > MAX_STACK_UNITS || (queue.items.empty() && queue.elapsed_ms == 0) ||
            remaining < queue_header_bytes + queue.items.size() * 4)
            return false;
        previous_owner = queue.building_slot + 1;
        remaining -= queue_header_bytes + queue.items.size() * 4;
        for (const auto slot : queue.items) {
            if (slot >= roster.objects.size()) return false;
            const auto &item = roster.objects[slot];
            if (slot < roster.map_object_count) {
                if (item.type != OBJECT_TYPE_CANNON || queued_cannons[slot]) return false;
                queued_cannons[slot] = true;
            }
            else if (slot != next_detached++ || item.type != OBJECT_TYPE_ROBOTAI || item.sim_id != 0)
                return false;
        }
    }
    return next_detached == roster.objects.size();
}

std::optional<std::string> encode_object_roster(const ObjectRoster &roster) {
    if (!valid_object_roster(roster)) return std::nullopt;
    std::string bytes;
    bytes.reserve(roster_header_bytes + roster.objects.size() * object_identity_bytes + roster.logic_order.size() * 4);
    write_int(bytes, roster.last_collision_id, 8);
    write_int(bytes, roster.map_object_count, 4);
    write_int(bytes, roster.objects.size(), 4);
    write_int(bytes, roster.logic_order.size(), 4);
    write_int(bytes, roster.production.size(), 4);
    for (const auto &object : roster.objects) {
        write_int(bytes, object.type, 4);
        write_int(bytes, object.sim_id, 4);
        write_int(bytes, object.collision_id, 8);
    }
    for (const auto slot : roster.logic_order) write_int(bytes, slot, 4);
    for (const auto &queue : roster.production) {
        write_int(bytes, queue.building_slot, 4);
        write_int(bytes, queue.elapsed_ms, 4);
        write_int(bytes, queue.items.size(), 4);
        for (const auto slot : queue.items) write_int(bytes, slot, 4);
    }
    return bytes;
}

std::optional<ObjectRoster> decode_object_roster(std::string_view bytes, std::uint32_t last_sim_id) {
    if (bytes.size() < roster_header_bytes || bytes.size() > max_bytes) return std::nullopt;
    Reader in(bytes);
    ObjectRoster roster{last_sim_id, in.integer(8), in.u32(), {}, {}, {}};
    const auto objects = in.u32();
    const auto logic = in.u32();
    const auto queues = in.u32();
    if (objects > in.remaining() / object_identity_bytes || roster.map_object_count > objects ||
        logic > roster.map_object_count || queues > roster.map_object_count ||
        logic > (in.remaining() - objects * object_identity_bytes) / 4)
        return std::nullopt;
    roster.objects.reserve(objects);
    for (std::uint32_t i = 0; i < objects; ++i)
        roster.objects.push_back({in.u32(), in.u32(), in.integer(8)});
    roster.logic_order.reserve(logic);
    for (std::uint32_t i = 0; i < logic; ++i)
        roster.logic_order.push_back(in.u32());
    if (queues > in.remaining() / queue_header_bytes) return std::nullopt;
    roster.production.reserve(queues);
    for (std::uint32_t i = 0; i < queues; ++i) {
        ProductionQueue queue{in.u32(), in.u32(), {}};
        const auto count = in.u32();
        if (count > MAX_STACK_UNITS || count > in.remaining() / 4) return std::nullopt;
        queue.items.reserve(count);
        for (std::uint32_t j = 0; j < count; ++j) queue.items.push_back(in.u32());
        roster.production.push_back(std::move(queue));
    }
    if (!in.done() || !valid_object_roster(roster)) return std::nullopt;
    return roster;
}

bool valid_robot_assembly(const RobotAssembly &a) {
    if (a.side < 0 || a.side >= 32 || a.team < -1 || a.team >= MAX_TEAM_CNT ||
        a.logic_group < -1 || a.logic_group >= MAX_LOGIC_GROUP ||
        (a.state != ROBOT_IN_SPAWN && a.state != ROBOT_BASE_MOVEOUT &&
         a.state != ROBOT_SUCCESSFULLY_BUILD && a.state != ROBOT_BASE_CAPTURE &&
         a.state != ROBOT_CARRYING && a.state != ROBOT_FALLING) ||
        (a.flags & ~robot_assembly_flags) != 0 ||
        a.hit_points < 0 || a.max_hit_points <= 0 || a.hit_points > a.max_hit_points || a.self_repair < 0 ||
        a.parts.empty() || a.parts.size() > 2 + MAX_WEAPON_CNT + 1 || a.parts.front().type != MRT_CHASSIS)
        return false;
    bool finite = true;
    robot_assembly_fields(a, [&](auto... values) {
        finite = (std::isfinite(values) && ...);
    });
    if (!finite) return false;

    bool armored = false, headed = false;
    unsigned weapons = 0;
    for (std::size_t i = 0; i < a.parts.size(); ++i) {
        const auto &part = a.parts[i];
        if (part.kind == 0) return false;
        if (part.type != MRT_WEAPON && (part.slot || part.mount || part.inverted)) return false;
        switch (part.type) {
        case MRT_CHASSIS:
            if (i != 0 || part.kind > ROBOT_CHASSIS_CNT) return false;
            break;
        case MRT_ARMOR:
            if (i != 1 || part.kind > ROBOT_ARMOR_CNT) return false;
            armored = true;
            break;
        case MRT_HEAD:
            if (!armored || i + 1 != a.parts.size() || part.kind > ROBOT_HEAD_CNT) return false;
            headed = true;
            break;
        case MRT_WEAPON:
            if (!armored || headed || ++weapons > MAX_WEAPON_CNT || part.kind > ROBOT_WEAPON_CNT ||
                part.slot < 0 || part.slot > MAX_WEAPON_CNT || part.mount <= 0 || part.inverted > 1)
                return false;
            break;
        default:
            return false;
        }
    }
    return true;
}

std::optional<std::string> encode_robot_assembly(const RobotAssembly &assembly) {
    if (!valid_robot_assembly(assembly)) return std::nullopt;
    std::string bytes;
    const auto field = [&](auto... values) {
        (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
    };
    robot_assembly_fields(assembly, field);
    write_int(bytes, assembly.parts.size(), 4);
    for (const auto &part : assembly.parts) field(part.type, part.kind, part.slot, part.mount, part.inverted);
    return bytes;
}

std::optional<RobotAssembly> decode_robot_assembly(std::string_view bytes) {
    Reader in(bytes);
    const auto field = [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    };
    RobotAssembly assembly{};
    robot_assembly_fields(assembly, field);
    const auto count = in.u32();
    if (count > MR_MAXUNIT || in.remaining() != count * 20) return std::nullopt;
    assembly.parts.resize(count);
    for (auto &part : assembly.parts) field(part.type, part.kind, part.slot, part.mount, part.inverted);
    if (!in.done() || !valid_robot_assembly(assembly)) return std::nullopt;
    return assembly;
}

std::optional<std::string> encode_robot(const RobotRecord &robot) {
    const auto &motion = robot.motion;
    if (robot.sim_id <= 0 || motion.zones.size() > max_bytes / 4 ||
        motion.waypoints.size() > MatrixPathMoveMax || robot.orders.size() > MAX_ORDERS ||
        (robot.air && !valid_robot_air(*robot.air)))
        return std::nullopt;
    std::string bytes;
    const auto field = [&](auto... values) {
        (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
    };
    field(robot.sim_id);
    robot_motion_fields(motion, field);
    write_int(bytes, motion.zones.size(), 4);
    for (const int zone : motion.zones) field(zone);
    write_int(bytes, motion.waypoints.size(), 4);
    for (const auto &point : motion.waypoints) field(point.x, point.y);
    write_int(bytes, robot.orders.size(), 4);
    for (const auto &order : robot.orders) {
        field(static_cast<int>(order.type), static_cast<int>(order.phase), order.x, order.y,
              order.z, order.extra, order.target_sim_id);
    }
    field(int(robot.air.has_value()));
    if (robot.air) robot_air_fields(*robot.air, field);
    if (bytes.size() > max_bytes) return std::nullopt;
    return bytes;
}

std::optional<RobotRecord> decode_robot(std::string_view bytes, int zone_count) {
    if (bytes.size() > max_bytes || zone_count < 0) return std::nullopt;
    Reader in(bytes);
    const auto field = [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    };
    RobotRecord robot{};
    field(robot.sim_id);
    if (robot.sim_id <= 0) return std::nullopt;
    auto &motion = robot.motion;
    robot_motion_fields(motion, field);
    const auto zones = in.u32();
    if (zones > static_cast<unsigned>(zone_count) || zones > in.remaining() / 4) return std::nullopt;
    motion.zones.resize(zones);
    for (auto &zone : motion.zones) field(zone);
    const auto points = in.u32();
    if (points > MatrixPathMoveMax || points > in.remaining() / 8) return std::nullopt;
    motion.waypoints.resize(points);
    for (auto &point : motion.waypoints) field(point.x, point.y);
    const auto orders = in.u32();
    if (orders > MAX_ORDERS || orders > in.remaining() / 28) return std::nullopt;
    robot.orders.resize(orders);
    for (auto &order : robot.orders) {
        int type, phase;
        field(type, phase, order.x, order.y, order.z, order.extra, order.target_sim_id);
        if (type < ROT_EMPTY_ORDER || type > ROT_STOP_CAPTURE || phase < ROP_EMPTY_PHASE || phase > ROP_GETING_LOST)
            return std::nullopt;
        order.type = static_cast<OrderType>(type);
        order.phase = static_cast<OrderPhase>(phase);
    }
    const auto airborne = in.u32();
    if (airborne > 1) return std::nullopt;
    if (airborne) {
        robot.air.emplace();
        robot_air_fields(*robot.air, field);
        if (!valid_robot_air(*robot.air)) return std::nullopt;
    }
    return in.done() ? std::optional(std::move(robot)) : std::nullopt;
}

bool valid_robot_air(const RobotAirState &s) {
    if (s.carrier < 0 || !std::isfinite(s.radius) || s.radius < 0 || !std::isfinite(s.falling_speed) ||
        s.falling_speed < 0 || s.matrix._14 != 0 || s.matrix._24 != 0 || s.matrix._34 != 0 || s.matrix._44 != 1)
        return false;
    for (float value : {s.center.x, s.center.y, s.center.z})
        if (!std::isfinite(value) || std::abs(value) > 1000000) return false;
    for (const auto &row : s.matrix.m)
        for (float value : row)
            if (!std::isfinite(value) || std::abs(value) > 1000000) return false;
    return true;
}

bool valid_weapon_timing(const WeaponTiming &w) {
    return Weap2Index(static_cast<EWeapon>(w.type)) >= 0 &&
           (w.flags & ~weapon_timing_flags) == 0 && w.skip_owner <= 1 &&
           (!w.skip_owner || (w.flags & WEAPFLAGS_FIRE)) && w.shots >= 0 &&
           w.credited_side >= 0 && w.credited_side < 32 &&
           std::isfinite(w.time) && w.time <= 0 && std::isfinite(w.cooldown) && w.cooldown > 0 &&
           std::isfinite(w.distance) && w.distance >= 0 &&
           (w.coefficient == DEFBOT_WEAPON_COEFF || w.coefficient == ARCADEBOT_WEAPON_COEFF) &&
           std::isfinite(w.position.x) && std::isfinite(w.position.y) && std::isfinite(w.position.z) &&
           std::isfinite(w.direction.x) && std::isfinite(w.direction.y) && std::isfinite(w.direction.z) &&
           std::isfinite(w.velocity.x) && std::isfinite(w.velocity.y) && std::isfinite(w.velocity.z);
}

bool valid_damage_status(const DamageStatus &s) {
    static_assert(damage_status_flags == (OBJECT_STATE_ABLAZE | OBJECT_STATE_SHORTED));
    return std::isfinite(s.health) && std::isfinite(s.max_health) && s.health > 0 && s.max_health >= s.health &&
           (s.flags & ~damage_status_flags) == 0 && s.ablaze_ms >= 0 && s.shorted_ms >= 0 &&
           s.next_ablaze >= 0 && s.next_shorted >= 0 && s.credited_side >= 0 && s.credited_side < 32 &&
           ((s.flags & OBJECT_STATE_ABLAZE) || (!s.ablaze_ms && !s.next_ablaze)) &&
           ((s.flags & OBJECT_STATE_SHORTED) || (!s.shorted_ms && !s.next_shorted));
}

bool valid_robot_combat(const RobotCombat &c) {
    if (!valid_damage_status(c.damage) || !std::isfinite(c.aim.x) || !std::isfinite(c.aim.y) ||
        !std::isfinite(c.aim.z) || !std::isfinite(c.strength) || c.turn_sign < 0 || c.turn_sign > 1 || c.hull_turn_ticks < 0 ||
        c.weapons.size() > MAX_WEAPON_CNT || c.capture_candidates.size() > MAX_CAPTURE_CANDIDATES)
        return false;
    for (const auto &candidate : c.capture_candidates)
        if (candidate.building < 0 || candidate.time_left > 5000) return false;
    for (const auto &w : c.weapons) {
        if (!valid_weapon_timing(w.timing) || w.heat < 0 || w.heat > WEAPON_MAX_HEAT ||
            w.heat_ms < 0 || w.cooling_ms < 0 || w.heat_gain < 0 || w.cooling_loss < 0 || w.enabled > 1)
            return false;
    }
    return true;
}

std::optional<std::string> encode_robot_combat(const RobotCombat &state) {
    if (!valid_robot_combat(state)) return std::nullopt;
    std::string bytes;
    const auto field = [&](auto... values) {
        (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
    };
    robot_combat_fields(state, field);
    write_int(bytes, state.weapons.size(), 4);
    for (const auto &weapon : state.weapons) bot_weapon_fields(weapon, field);
    write_int(bytes, state.capture_candidates.size(), 4);
    for (const auto &candidate : state.capture_candidates) field(candidate.building, candidate.time_left);
    return bytes;
}

std::optional<RobotCombat> decode_robot_combat(std::string_view bytes) {
    Reader in(bytes);
    RobotCombat state{};
    const auto field = [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    };
    robot_combat_fields(state, field);
    const auto count = in.u32();
    if (count > MAX_WEAPON_CNT || in.remaining() < count * (18 + 6) * 4 + 4) return std::nullopt;
    state.weapons.resize(count);
    for (auto &weapon : state.weapons) bot_weapon_fields(weapon, field);
    const auto candidates = in.u32();
    if (candidates > MAX_CAPTURE_CANDIDATES || in.remaining() != candidates * 8) return std::nullopt;
    state.capture_candidates.resize(candidates);
    for (auto &candidate : state.capture_candidates) field(candidate.building, candidate.time_left);
    if (!in.done() || !valid_robot_combat(state)) return std::nullopt;
    return state;
}

bool valid_robot_environment(const RobotEnvironment &e) {
    if (e.order_no_break > 1 || e.target < 0 || e.attack_target < 0 || e.last_target < 0 || e.place < -1 ||
        !std::isfinite(e.target_angle) || e.bad_places.size() > bad_place_slots ||
        e.bad_coordinates.size() > bad_coordinate_slots || e.ignored.size() > ignored_slots ||
        (e.extra_place != Base::CPoint(-1, -1) && (e.extra_place.x < 0 || e.extra_place.y < 0)))
        return false;
    const auto fixed_bytes = environment_fixed_bytes + e.bad_places.size() * 4 +
                             (e.bad_coordinates.size() + e.ignored.size()) * 8;
    if (e.enemies.size() > (max_bytes - fixed_bytes) / environment_contact_bytes) return false;
    for (const int place : e.bad_places)
        if (place < -1) return false;
    for (const auto &contact : e.ignored)
        if (contact.object < 0 || contact.time < 0) return false;
    for (const auto &contact : e.enemies)
        if (contact.object <= 0 || contact.losing_ticks < 0 || contact.losing_ticks > 2) return false;
    return true;
}

std::optional<std::string> encode_robot_environment(const RobotEnvironment &state) {
    if (!valid_robot_environment(state)) return std::nullopt;
    std::string bytes;
    const auto field = [&](auto... values) {
        (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
    };
    robot_environment_fields(state, field);
    write_int(bytes, state.bad_places.size(), 4);
    for (const int place : state.bad_places) field(place);
    write_int(bytes, state.bad_coordinates.size(), 4);
    for (const auto &point : state.bad_coordinates) field(point.x, point.y);
    write_int(bytes, state.ignored.size(), 4);
    for (const auto &contact : state.ignored) field(contact.object, contact.time);
    write_int(bytes, state.enemies.size(), 4);
    for (const auto &contact : state.enemies) field(contact.object, contact.losing_ticks, contact.kind);
    return bytes;
}

std::optional<RobotEnvironment> decode_robot_environment(std::string_view bytes) {
    if (bytes.size() > max_bytes || bytes.size() < environment_fixed_bytes) return std::nullopt;
    Reader in(bytes);
    RobotEnvironment state{};
    const auto field = [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    };
    robot_environment_fields(state, field);
    const auto places = in.u32();
    if (places > bad_place_slots || places > in.remaining() / 4) return std::nullopt;
    state.bad_places.resize(places);
    for (auto &place : state.bad_places) field(place);
    const auto coordinates = in.u32();
    if (coordinates > bad_coordinate_slots || coordinates > in.remaining() / 8) return std::nullopt;
    state.bad_coordinates.resize(coordinates);
    for (auto &point : state.bad_coordinates) field(point.x, point.y);
    const auto ignored = in.u32();
    if (ignored > ignored_slots || ignored > in.remaining() / 8) return std::nullopt;
    state.ignored.resize(ignored);
    for (auto &contact : state.ignored) field(contact.object, contact.time);
    const auto count = in.u32();
    if (in.remaining() != std::size_t(count) * std::uint64_t(environment_contact_bytes)) return std::nullopt;
    state.enemies.resize(count);
    for (auto &contact : state.enemies) field(contact.object, contact.losing_ticks, contact.kind);
    if (!in.done() || !valid_robot_environment(state)) return std::nullopt;
    return state;
}

namespace {

bool finite_vector(const D3DXVECTOR3 &v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

template<class S, class Field>
void flyer_fields(S &s, Field field) {
    field(s.kind, s.side, s.team, s.group, s.air_slot, s.cargo, s.exact_path, s.near_bases, s.flags,
          s.radius, s.health, s.max_health, s.angle, s.angle_sin, s.angle_cos, s.speed, s.yaw, s.pitch,
          s.engine_target, s.yaw_target, s.pitch_target, s.path_progress, s.path_length, s.path_inverse_length,
          s.path_bearing, s.cargo_angle, s.cargo_mass, s.target.x, s.target.y);
    const auto vector = [&](auto &v) { field(v.x, v.y, v.z); };
    vector(s.position);
    vector(s.center);
    vector(s.fire_target);
    for (auto &point : s.path) vector(point);
    vector(s.cargo_forward);
    vector(s.cargo_up);
    vector(s.cargo_up_back);
}

template<class U, class Field>
void flyer_unit_fields(U &u, Field field) {
    field(u.type, u.spinup, u.angle, u.pitch, u.time, u.time_next, u.frame, u.model_frame, u.animation, u.looped);
}

template<class S, class Field>
void spawner_schedule_fields(S &s, Field field) {
    field(s.min_period, s.max_period, s.next, s.expires, s.under, s.position.x, s.position.y, s.position.z);
}

template<class T, class Field>
void spawner_effect_fields(T &e, Field field) {
    using Effect = std::remove_cvref_t<T>;
    if constexpr (std::is_same_v<Effect, SpawnerSmoke>)
        field(e.ttl, e.puff_ttl, e.spawn_time, e.speed, e.color, e.intense);
    else if constexpr (std::is_same_v<Effect, SpawnerFire>)
        field(e.ttl, e.puff_ttl, e.spawn_time, e.speed, e.dispersion, e.intense);
    else if constexpr (std::is_same_v<Effect, SpawnerSound>)
        field(e.pan_left, e.pan_right, e.volume_near, e.volume_far, e.attenuation);
    else
        field(e.ttl, e.width, e.dispersion, e.color, e.pair);
}

bool valid_effect_spawners(std::span<const EffectSpawnerState> states, std::size_t map_objects) {
    const auto finite = [](auto... values) { return (std::isfinite(values) && ...); };
    for (std::size_t i = 0; i < states.size(); ++i) {
        const auto &s = states[i];
        if (s.min_period < 0 || s.min_period > s.max_period || s.next < 0 || s.expires < 0 ||
            s.under < -2 || (s.under >= 0 && std::size_t(s.under) >= map_objects) || !finite_vector(s.position))
            return false;
        const bool valid = std::visit([&](const auto &e) {
            using Effect = std::remove_cvref_t<decltype(e)>;
            if constexpr (std::is_same_v<Effect, SpawnerSmoke> || std::is_same_v<Effect, SpawnerFire>) {
                if constexpr (std::is_same_v<Effect, SpawnerFire>)
                    if (!std::isfinite(e.dispersion)) return false;
                return finite(e.ttl, e.puff_ttl, e.spawn_time, e.speed) && e.ttl >= 0 && e.puff_ttl >= 0 &&
                       e.spawn_time > 0 && (e.intense == 0 || e.intense == 1);
            }
            else if constexpr (std::is_same_v<Effect, SpawnerSound>) {
                return finite(e.pan_left, e.pan_right, e.volume_near, e.volume_far, e.attenuation) &&
                       e.name.size() < 32 && e.name.find(u'\0') == std::u16string::npos;
            }
            else {
                if (!finite(e.ttl, e.width, e.dispersion) || e.ttl < 0 || e.width <= 0) return false;
                if (e.pair == -1) return true;
                if (e.pair < 0 || std::size_t(e.pair) >= states.size() || std::size_t(e.pair) == i) return false;
                const auto *other = std::get_if<SpawnerLightning>(&states[e.pair].effect);
                return other && other->pair == int(i) && (other->dispersion < 0) != (e.dispersion < 0);
            }
        }, s.effect);
        if (!valid) return false;
    }
    return true;
}

template<class State, class Field>
void cannon_fields(State &c, Field field) {
    field(c.model, c.side, c.place, c.parent, c.target, c.order_target, c.driver, c.pilot,
          c.next_think, c.null_target_time, c.time_from_fire, c.under_attack, c.flags, c.order_at_point,
          c.position.x, c.position.y, c.angle, c.pitch, c.height_offset, c.radius, c.retired_target_radius,
          c.center.x, c.center.y, c.center.z, c.fire_center.x, c.fire_center.y, c.fire_center.z,
          c.target_dispersion.x, c.target_dispersion.y, c.target_dispersion.z, c.order_point.x, c.order_point.y,
          c.order_point.z, c.retired_target_center.x, c.retired_target_center.y, c.retired_target_center.z);
    damage_status_fields(c.damage, field);
}

template<class Unit, class Field>
void cannon_unit_fields(Unit &unit, Field field) {
    field(unit.angle);
    for (auto &row : unit.matrix.m)
        for (auto &value : row) field(value);
    field(unit.time, unit.time_next, unit.frame, unit.model_frame, unit.animation, unit.looped);
}

template<class Weapon, class Field>
void cannon_weapon_fields(Weapon &weapon, Field field) {
    weapon_timing_fields(weapon.timing, field);
    field(weapon.muzzle.x, weapon.muzzle.y, weapon.muzzle.z, weapon.direction.x, weapon.direction.y, weapon.direction.z);
}

bool valid_projectile_source(const ProjectileSource &s) {
    const bool live = s.owner_id > 0 && s.weapon_slot >= 0 && s.weapon_slot < MAX_WEAPON_CNT &&
                      s.skip_owner >= 0 && s.skip_owner <= 1 && s.retired_side == 0 &&
                      s.retired_aim == D3DXVECTOR3(0, 0, 0);
    const bool retired = s.owner_id >= 0 && s.weapon_slot == -1 &&
                         (s.skip_owner == 0 || (s.skip_owner == 1 && s.owner_id > 0)) &&
                         s.retired_side >= 0 && s.retired_side < 32 && finite_vector(s.retired_aim);
    return live || retired;
}

} // namespace

bool valid_flyer(const FlyerState &s) {
    if (s.kind < FLYER_SPEED || s.kind > FLYER_BOMB || s.side < 0 || s.side >= 32 || s.team < -1 ||
        s.team >= MAX_TEAM_CNT || s.group < -1 || s.group >= MAX_LOGIC_GROUP || s.air_slot < 0 ||
        s.air_slot >= MAX_ALWAYS_DRAW_OBJ || s.cargo < 0 || s.exact_path < 0 || s.exact_path > 1 ||
        (s.flags & ~flyer_snapshot_flags) || s.radius < 0 || s.health < 0 || s.max_health <= 0 ||
        s.health > s.max_health || s.path_progress < 0 || s.path_progress > 0.98f ||
        s.path_length <= 0 || s.path_inverse_length <= 0 || s.cargo_mass != (s.cargo ? 1 : 0) ||
        s.units.empty() || s.units.size() > 128 || s.units.front().type != FLYER_UNIT_BODY ||
        s.spatial_groups.size() > MAX_GROUPS_PER_OBJECT || s.near_bases < 0 || s.near_bases > MAX_GROUPS_PER_OBJECT)
        return false;
    std::unordered_set<int> spatial;
    for (const int group : s.spatial_groups)
        if (group < 0 || !spatial.insert(group).second) return false;
    bool finite = true;
    flyer_fields(s, [&](auto... values) {
        const auto check = [](auto value) {
            if constexpr (std::is_floating_point_v<decltype(value)>) return std::isfinite(value) && std::abs(value) <= 1000000;
            return true;
        };
        finite = (check(values) && ...);
    });
    if (!finite) return false;
    for (const auto &unit : s.units) {
        const bool armed = unit.type == FLYER_UNIT_WEAPON || unit.type == FLYER_UNIT_WEAPON_HOLLOW;
        if (unit.type < FLYER_UNIT_BODY || unit.type > FLYER_UNIT_WEAPON_HOLLOW ||
            unit.spinup < 0 || unit.spinup > FLYER_SPINUP_TIME || !std::isfinite(unit.angle) ||
            !std::isfinite(unit.pitch) || unit.time < 0 || unit.time_next < 0 || unit.frame < 0 ||
            unit.model_frame < 0 || unit.animation < (unit.type == FLYER_UNIT_WEAPON_HOLLOW ? -1 : 0) ||
            unit.looped < 0 || unit.looped > 1 || armed != unit.weapon.has_value() ||
            (unit.weapon && !valid_weapon_timing(*unit.weapon))) return false;
    }
    return true;
}

std::optional<std::string> encode_flyer(const FlyerState &state) {
    if (!valid_flyer(state)) return std::nullopt;
    std::string bytes;
    const auto field = [&](auto... values) { (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...); };
    flyer_fields(state, field);
    write_int(bytes, state.units.size(), 4);
    for (const auto &unit : state.units) {
        flyer_unit_fields(unit, field);
        if (unit.weapon) weapon_timing_fields(*unit.weapon, field);
    }
    write_int(bytes, state.spatial_groups.size(), 4);
    for (const int group : state.spatial_groups) field(group);
    return bytes;
}

std::optional<FlyerState> decode_flyer(std::string_view bytes) {
    Reader in(bytes);
    const auto field = [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    };
    FlyerState state{};
    flyer_fields(state, field);
    const auto count = in.u32();
    if (count > 128 || count > in.remaining() / 40) return std::nullopt;
    state.units.resize(count);
    for (auto &unit : state.units) {
        flyer_unit_fields(unit, field);
        if (unit.type == FLYER_UNIT_WEAPON || unit.type == FLYER_UNIT_WEAPON_HOLLOW)
            weapon_timing_fields(unit.weapon.emplace(), field);
    }
    const auto groups = in.u32();
    if (groups > MAX_GROUPS_PER_OBJECT || in.remaining() != groups * 4) return std::nullopt;
    state.spatial_groups.resize(groups);
    for (auto &group : state.spatial_groups) field(group);
    return in.done() && valid_flyer(state) ? std::optional(std::move(state)) : std::nullopt;
}

std::optional<std::string> encode_effect_spawners(std::span<const EffectSpawnerState> states,
                                                  std::size_t map_objects) {
    constexpr std::size_t min_record = 14 * 4;
    if (states.size() > (max_bytes - 4) / min_record || !valid_effect_spawners(states, map_objects))
        return std::nullopt;
    std::string bytes;
    write_int(bytes, states.size(), 4);
    const auto field = [&](auto... values) { (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...); };
    for (const auto &s : states) {
        write_int(bytes, s.effect.index(), 4);
        spawner_schedule_fields(s, field);
        std::visit([&](const auto &e) {
            spawner_effect_fields(e, field);
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(e)>, SpawnerSound>) {
                write_int(bytes, e.name.size(), 4);
                for (auto unit : e.name) write_int(bytes, unit, 2);
            }
        }, s.effect);
        if (bytes.size() > max_bytes) return std::nullopt;
    }
    return bytes;
}

std::optional<std::vector<EffectSpawnerState>> decode_effect_spawners(std::string_view bytes,
                                                                      std::size_t map_objects) {
    constexpr std::size_t min_record = 14 * 4;
    if (bytes.size() > max_bytes) return std::nullopt;
    Reader in(bytes);
    const auto count = in.u32();
    if (count > in.remaining() / min_record) return std::nullopt;
    const auto field = [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    };
    std::vector<EffectSpawnerState> states;
    states.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        EffectSpawnerState state{};
        const auto tag = in.u32();
        spawner_schedule_fields(state, field);
        switch (tag) {
        case 0: spawner_effect_fields(state.effect.emplace<SpawnerSmoke>(), field); break;
        case 1: spawner_effect_fields(state.effect.emplace<SpawnerFire>(), field); break;
        case 2: {
            auto &sound = state.effect.emplace<SpawnerSound>();
            spawner_effect_fields(sound, field);
            const auto length = in.u32();
            if (length >= 32 || length > in.remaining() / 2) return std::nullopt;
            for (std::uint32_t n = 0; n < length; ++n) sound.name.push_back(char16_t(in.integer(2)));
            break;
        }
        case 3: spawner_effect_fields(state.effect.emplace<SpawnerLightning>(), field); break;
        default: return std::nullopt;
        }
        states.push_back(std::move(state));
    }
    if (!in.done() || !valid_effect_spawners(states, map_objects)) return std::nullopt;
    return states;
}

bool valid_projectile(const PlasmaProjectile &p) {
    return valid_projectile_source(p.source) && std::isfinite(p.remaining) && p.remaining >= 0 &&
           finite_vector(p.position) && finite_vector(p.direction) && finite_vector(p.end);
}

bool valid_projectile(const ShellProjectile &p) {
    if (p.weapon != WEAPON_GUN && p.weapon != WEAPON_CANNON0 && p.weapon != WEAPON_CANNON1) return false;
    const float speed = D3DXVec3Length(&p.velocity);
    return valid_projectile_source(p.source) && p.side >= 0 && p.side < 32 &&
           std::isfinite(p.time) && p.time >= 0 && std::isfinite(p.distance) && p.distance >= 0 &&
           std::isfinite(p.max_distance) && p.distance <= p.max_distance &&
           std::isfinite(p.retired_range) && p.retired_range >= 0 &&
           (p.source.weapon_slot == -1 || p.retired_range == 0) &&
           std::isfinite(speed) && speed > 0 &&
           finite_vector(p.start) && finite_vector(p.position) && finite_vector(p.target);
}

bool valid_projectile(const MissileProjectile &p) {
    const bool target_kind = p.target_kind == OBJECT_TYPE_ROBOTAI || p.target_kind == OBJECT_TYPE_CANNON ||
                             p.target_kind == OBJECT_TYPE_BUILDING || p.target_kind == OBJECT_TYPE_FLYER;
    const float speed = D3DXVec3Length(&p.velocity);
    return (p.weapon == WEAPON_HOMING_MISSILE || p.weapon == WEAPON_CANNON3) && valid_projectile_source(p.source) &&
           p.side >= 0 && p.side < 32 && p.target_id >= 0 &&
           (target_kind || (p.target_id == 0 && p.target_kind == 0)) &&
           (p.burnt == 0 || (p.burnt == 1 && p.target_kind == 0)) &&
           std::isfinite(p.time) && p.time >= 0 && std::isfinite(p.seek_at) && p.seek_at >= 0 &&
           std::isfinite(p.reach) && p.reach >= 0 && std::isfinite(p.retired_range) && p.retired_range >= 0 &&
           (p.source.weapon_slot == -1 || p.retired_range == 0) && std::isfinite(speed) && speed > 0 &&
           finite_vector(p.start) && finite_vector(p.position) && finite_vector(p.target);
}

bool valid_projectile(const BombProjectile &p) {
    return valid_projectile_source(p.source) && p.side >= 0 && p.side < 32 &&
           (p.point_count == 5 || (p.point_count == 4 && p.points.back() == D3DXVECTOR3(0, 0, 0))) &&
           std::isfinite(p.time) && p.time >= 0 && std::isfinite(p.progress) && p.progress >= 0 && p.progress < 1 &&
           (p.speed == 0.0005f || p.speed == 0.0006f) && std::isfinite(p.next_smoke) && p.next_smoke >= p.time &&
           finite_vector(p.position) &&
           std::all_of(p.points.begin(), p.points.end(), finite_vector);
}

bool valid_projectile(const BlastProjectile &p) {
    return p.owner_id >= 0 && p.side >= -1 && p.side < 32 && (p.side >= 0 || p.owner_id == 0) &&
           std::isfinite(p.time_left) && p.time_left >= 0 && std::isfinite(p.inverse_lifetime) &&
           p.inverse_lifetime > 0 && p.time_left * p.inverse_lifetime <= 1.000001f &&
           std::isfinite(p.radius) && p.radius >= 0 && finite_vector(p.position) && finite_vector(p.rotation);
}

bool valid_projectile(const FlameProjectile &p) {
    if (!valid_projectile_source(p.source) || !std::isfinite(p.lifetime) || p.lifetime <= 0 ||
        (p.emitting != 0 && (p.emitting != 1 || p.puffs.empty())) || p.puffs.size() > max_bytes / flame_puff_bytes)
        return false;
    return std::all_of(p.puffs.begin(), p.puffs.end(), [&](const auto &puff) {
        return std::isfinite(puff.time) && puff.time >= 0 && puff.time <= p.lifetime &&
               std::isfinite(puff.seek_at) && puff.seek_at >= 0 && std::isfinite(puff.smoke_at) && puff.smoke_at >= 0 &&
               finite_vector(puff.position) && finite_vector(puff.direction) && finite_vector(puff.velocity) &&
               (puff.broken == 0 || puff.broken == 1) && puff.signs < (1u << FLAME_NUM_BILLS);
    });
}

bool valid_projectile(const RepairProjectile &p) {
    constexpr auto mask = ERF_LOST_TARGET | ERF_OFF_TARGET | ERF_FOUND_TARGET | ERF_WITH_TARGET | ERF_MAX_AMP;
    const bool acquiring = (p.flags & (ERF_FOUND_TARGET | ERF_WITH_TARGET)) != 0;
    if (!valid_projectile_source(p.source) || p.source.weapon_slot < 0 || !p.source.skip_owner || p.target < -1 ||
        (p.flags & ~mask) || acquiring != (p.target != 0) ||
        !std::isfinite(p.time) || p.time < 0 || !std::isfinite(p.seek_at) || p.seek_at < p.time ||
        !std::isfinite(p.spawn_at) || p.spawn_at < p.time || !std::isfinite(p.radius) || p.radius < 0 ||
        !std::isfinite(p.amplitude) || p.amplitude < 0 || !std::isfinite(p.transition) || p.transition < 0 ||
        p.transition > REPAIR_CHANGE_TIME || !finite_vector(p.position) || !finite_vector(p.direction) ||
        (p.target_curve.size() != 9 && (!p.target_curve.empty() || acquiring || (p.flags & ERF_LOST_TARGET))) ||
        p.particles.size() > REPAIR_BB_CNT || !std::all_of(p.target_curve.begin(), p.target_curve.end(), finite_vector))
        return false;
    return std::all_of(p.particles.begin(), p.particles.end(), [](const auto &particle) {
        return std::isfinite(particle.time) && particle.time >= 0 && particle.time <= 1 &&
               std::isfinite(particle.step) && particle.step > 0 && particle.step <= 1;
    });
}

std::optional<std::string> encode_projectiles(std::span<const Projectile> projectiles) {
    if (projectiles.size() > MAX_EFFECTS_COUNT) return std::nullopt;
    std::string bytes;
    write_int(bytes, projectiles.size(), 4);
    const auto field = [&](auto... values) {
        (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
    };
    for (const auto &projectile : projectiles) {
        const bool encoded = std::visit([&](const auto &state) {
            if (!valid_projectile(state)) return false;
            if constexpr (std::is_same_v<std::decay_t<decltype(state)>, ShellProjectile>) {
                write_int(bytes, 2, 4);
                shell_fields(state, field);
            }
            else if constexpr (std::is_same_v<std::decay_t<decltype(state)>, MissileProjectile>) {
                write_int(bytes, 3, 4);
                missile_fields(state, field);
            }
            else if constexpr (std::is_same_v<std::decay_t<decltype(state)>, BombProjectile>) {
                write_int(bytes, 4, 4);
                bomb_fields(state, field);
            }
            else if constexpr (std::is_same_v<std::decay_t<decltype(state)>, BlastProjectile>) {
                write_int(bytes, 5, 4);
                blast_fields(state, field);
            }
            else if constexpr (std::is_same_v<std::decay_t<decltype(state)>, FlameProjectile>) {
                write_int(bytes, 6, 4);
                flame_fields(state, field);
                write_int(bytes, state.puffs.size(), 4);
                for (const auto &puff : state.puffs) flame_puff_fields(puff, field);
            }
            else if constexpr (std::is_same_v<std::decay_t<decltype(state)>, RepairProjectile>) {
                write_int(bytes, 7, 4);
                repair_fields(state, field);
                write_int(bytes, state.target_curve.size(), 4);
                for (const auto &point : state.target_curve) field(point.x, point.y, point.z);
                write_int(bytes, state.particles.size(), 4);
                for (const auto &particle : state.particles) field(particle.time, particle.step);
            }
            else {
                write_int(bytes, 1, 4);
                plasma_fields(state, field);
            }
            return true;
        }, projectile);
        if (!encoded || bytes.size() > max_bytes) return std::nullopt;
    }
    return bytes;
}

std::optional<std::vector<Projectile>> decode_projectiles(std::string_view bytes) {
    if (bytes.size() > max_bytes) return std::nullopt;
    Reader in(bytes);
    const auto count = in.u32();
    if (count > MAX_EFFECTS_COUNT || in.remaining() < count * 11 * 4) return std::nullopt;
    const auto field = [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    };
    std::vector<Projectile> projectiles;
    projectiles.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        switch (in.u32()) {
        case 1: {
            PlasmaProjectile state{};
            plasma_fields(state, field);
            if (!valid_projectile(state)) return std::nullopt;
            projectiles.push_back(state);
            break;
        }
        case 2: {
            ShellProjectile state{};
            shell_fields(state, field);
            if (!valid_projectile(state)) return std::nullopt;
            projectiles.push_back(state);
            break;
        }
        case 3: {
            MissileProjectile state{};
            missile_fields(state, field);
            if (!valid_projectile(state)) return std::nullopt;
            projectiles.push_back(state);
            break;
        }
        case 4: {
            BombProjectile state{};
            bomb_fields(state, field);
            if (!valid_projectile(state)) return std::nullopt;
            projectiles.push_back(state);
            break;
        }
        case 5: {
            BlastProjectile state{};
            blast_fields(state, field);
            if (!valid_projectile(state)) return std::nullopt;
            projectiles.push_back(state);
            break;
        }
        case 6: {
            FlameProjectile state{};
            flame_fields(state, field);
            const auto puffs = in.u32();
            if (puffs > in.remaining() / flame_puff_bytes) return std::nullopt;
            state.puffs.resize(puffs);
            for (auto &puff : state.puffs) flame_puff_fields(puff, field);
            if (!valid_projectile(state)) return std::nullopt;
            projectiles.push_back(std::move(state));
            break;
        }
        case 7: {
            RepairProjectile state{};
            repair_fields(state, field);
            const auto points = in.u32();
            if (points != 0 && points != 9) return std::nullopt;
            state.target_curve.resize(points);
            for (auto &point : state.target_curve) field(point.x, point.y, point.z);
            const auto particles = in.u32();
            if (particles > REPAIR_BB_CNT || particles > in.remaining() / 8) return std::nullopt;
            state.particles.resize(particles);
            for (auto &particle : state.particles) field(particle.time, particle.step);
            if (!valid_projectile(state)) return std::nullopt;
            projectiles.push_back(std::move(state));
            break;
        }
        default: return std::nullopt;
        }
    }
    if (!in.done()) return std::nullopt;
    return projectiles;
}

bool valid_map_clock(const MapClock &c) {
    const auto finisher = (c.flags & terron_side_mask) >> 29;
    if (finisher && ((finisher >= CMatrixMap::SIDE_SLOTS && finisher != terron_uncredited) || !(c.flags & MMFLAG_TERRON_DEAD))) return false;
    return c.time_ms >= 0 && c.next_side_tick >= 0 &&
           c.next_side_tick - c.time_ms < LOGIC_TAKT_PERIOD &&
           c.last_gather >= 0 && c.last_gather <= c.time_ms &&
           c.status_check >= -1500 && c.status_check - std::int64_t(c.time_ms) <= 1001 &&
           (c.flags & ~map_simulation_flags) == 0 && (c.human_sides & 1) == 0 &&
           (c.absent_sides & ~c.human_sides) == 0 && c.under_fire.size() <= max_bytes / 2;
}

bool valid_side_economy(std::span<const SideEconomy> sides) {
    std::uint32_t seen = 0;
    std::unordered_set<int> driven;
    for (const auto &s : sides) {
        if (s.side < 0 || s.side >= 32 || (seen & (1u << s.side)) ||
            s.status < SS_NONE || s.status > SS_JUST_WIN || s.robots < 0 || s.last_bomb_time < 0 ||
            s.waiting_design < -1 || s.last_design < -1 || s.previous_design < -1 || s.third_design < -1)
            return false;
        seen |= 1u << s.side;
        int previous = -1;
        for (const auto &pilot : s.pilots) {
            if (s.side == 0 || pilot.pilot <= previous || pilot.pilot > Commands::max_pilot || pilot.object <= 0 ||
                pilot.aim_time < 0 || !driven.insert(pilot.object).second || pilot.robot_max_speed < 0) return false;
            for (float value : {pilot.aim.x, pilot.aim.y, pilot.aim.z, pilot.aim_rate.x, pilot.aim_rate.y,
                                pilot.robot_max_speed})
                if (!std::isfinite(value)) return false;
            previous = pilot.pilot;
        }
    }
    return !sides.empty();
}

std::optional<std::string> encode_map_clock(const MapClock &clock) {
    if (!valid_map_clock(clock)) return std::nullopt;
    std::string bytes;
    map_clock_fields(clock, [&](auto... values) {
        (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
    });
    write_int(bytes, clock.under_fire.size(), 4);
    if (!clock.under_fire.empty())
        bytes.append(reinterpret_cast<const char *>(clock.under_fire.data()), clock.under_fire.size());
    return bytes;
}

std::optional<MapClock> decode_map_clock(std::string_view bytes) {
    Reader in(bytes);
    MapClock clock{};
    map_clock_fields(clock, [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    });
    const auto places = in.u32();
    if (places > max_bytes / 2 || places != in.remaining()) return std::nullopt;
    const auto under_fire = in.take(places);
    clock.under_fire.assign(under_fire.begin(), under_fire.end());
    if (!in.done() || !valid_map_clock(clock)) return std::nullopt;
    return clock;
}

std::optional<std::string> encode_side_economy(std::span<const SideEconomy> sides) {
    if (!valid_side_economy(sides)) return std::nullopt;
    std::string bytes;
    write_int(bytes, sides.size(), 4);
    for (const auto &side : sides) {
        side_economy_fields(side, [&](auto... values) {
            (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
        });
        write_int(bytes, side.pilots.size(), 4);
        for (const auto &pilot : side.pilots)
            pilot_input_fields(pilot, [&](auto... values) {
                (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
            });
    }
    return bytes;
}

std::optional<std::vector<SideEconomy>> decode_side_economy(std::string_view bytes) {
    Reader in(bytes);
    const auto count = in.u32();
    if (count > 32 || in.remaining() < count * (10 + MAX_RESOURCES + MAX_STATISTICS) * 4)
        return std::nullopt;
    std::vector<SideEconomy> sides(count);
    for (auto &side : sides) {
        side_economy_fields(side, [&](auto &...values) {
            ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
        });
        const auto pilots = in.u32();
        if (pilots > Commands::max_pilot + 1 || pilots > in.remaining() / (10 * 4)) return std::nullopt;
        side.pilots.resize(pilots);
        for (auto &pilot : side.pilots)
            pilot_input_fields(pilot, [&](auto &...values) {
                ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
            });
    }
    if (!in.done() || !valid_side_economy(sides)) return std::nullopt;
    return sides;
}

bool valid_building_state(const BuildingState &b) {
    for (float value : {b.position.x, b.position.y, b.floor, b.hit_points, b.max_hit_points, b.rally.x, b.rally.y})
        if (!std::isfinite(value)) return false;
    if (b.turret_count < 0 || b.turret_count > MAX_PLACES || b.turret_slots.size() > MAX_PLACES)
        return false;
    for (const int model : b.turret_slots)
        if (model != -1 && (model < 1 || model > CANNON_TYPE_CNT)) return false;
    const bool dying = b.state == BUILDING_DIP || b.state == BUILDING_DIP_EXPLODED;
    if (b.repair_idle < 0 || (b.kind != BUILDING_REPAIR && b.repair_idle != 0)) return false;
    for (const auto &weapon : b.repair_weapons)
        if (weapon && (dying || b.kind != BUILDING_REPAIR || weapon->type != WEAPON_REPAIR || !valid_weapon_timing(*weapon)))
            return false;
    if (dying) {
        if (b.hit_points >= 0 || b.resource_elapsed != 0 || b.next_explosion < 0 || b.next_explosion_sound < 0 ||
            (b.state == BUILDING_DIP_EXPLODED && b.kind != BUILDING_BASE)) return false;
    }
    else if (b.state < BASE_CLOSED || b.state > BASE_CLOSING || b.hit_points < 0 ||
             b.next_explosion != 0 || b.next_explosion_sound != 0) return false;
    return b.kind >= BUILDING_BASE && b.kind <= BUILDING_REPAIR && b.angle >= 0 && b.angle < 4 &&
           b.side >= 0 && b.side < 32 &&
           (b.flags & ~building_snapshot_flags) == 0 &&
           b.floor >= 0 && b.floor <= 1 && b.max_hit_points > 0 &&
           b.hit_points <= b.max_hit_points && b.resource_elapsed >= 0 && b.capture_left >= 0 &&
           b.capture_points >= 0 && b.capture_points <= MAX_ZAHVAT_POINTS &&
           b.color_ready >= 0 && b.color_ready <= 1 && b.capturer_id >= 0 &&
           ((b.flags & BUILDING_CAPTURE_IN_PROGRESS) != 0) == (b.capturer_id != 0) &&
           (b.rally_side == 0 || (b.kind == BUILDING_BASE && b.rally_side == b.side));
}

std::optional<std::string> encode_building_state(const BuildingState &building) {
    if (!valid_building_state(building)) return std::nullopt;
    std::string bytes;
    const auto field = [&](auto... values) {
        (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
    };
    building_fields(building, field);
    write_int(bytes, building.turret_slots.size(), 4);
    for (const int model : building.turret_slots) field(model);
    for (const auto &weapon : building.repair_weapons) {
        field(int(weapon.has_value()));
        if (weapon) weapon_timing_fields(*weapon, field);
    }
    return bytes;
}

std::optional<BuildingState> decode_building_state(std::string_view bytes) {
    Reader in(bytes);
    BuildingState building{};
    const auto field = [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    };
    building_fields(building, field);
    const auto slots = in.u32();
    if (slots > MAX_PLACES || in.remaining() < slots * 4 + 8) return std::nullopt;
    building.turret_slots.resize(slots);
    for (auto &model : building.turret_slots) field(model);
    for (auto &weapon : building.repair_weapons) {
        const auto present = in.u32();
        if (present > 1) return std::nullopt;
        if (present) weapon_timing_fields(weapon.emplace(), field);
    }
    if (!in.done() || !valid_building_state(building)) return std::nullopt;
    return building;
}

namespace {

template<class State, class Field>
void map_prop_fields(State &p, Field field) {
    field(p.uid, p.model, p.behavior, p.ruin_kind, p.ruin_angle, p.ruin_overlay,
          p.flags, p.position.x, p.position.y, p.position.z,
          p.angles.x, p.angles.y, p.angles.z, p.scale, p.ablaze_ms, p.next_effect, p.next_sound,
          p.burn_time, p.burn_opacity, p.health, p.max_health, p.animation_state,
          p.nearby_state, p.spawned_robot, p.photo, p.photo_time, p.seek_radius,
          p.time, p.time_next, p.frame, p.model_frame, p.animation, p.looped);
}

} // namespace

bool valid_map_prop(const MapPropState &p) {
    const bool ruin = p.model == -1 && p.uid == -1 && p.behavior == BEHF_STATIC && p.scale == 1 &&
                      p.ruin_kind >= BUILDING_BASE && p.ruin_kind <= BUILDING_REPAIR &&
                      p.ruin_angle >= 0 && p.ruin_angle < 4 &&
                      (p.ruin_overlay == 0 || (p.ruin_overlay == 1 && p.ruin_kind != BUILDING_BASE)) &&
                      p.angles == D3DXVECTOR3(0, 0, float(p.ruin_angle * GRAD2RAD(90)));
    const bool prop = p.model >= 0 && p.ruin_kind == -1 && p.ruin_angle == 0 && p.ruin_overlay == 0;
    return p.uid >= -1 && (prop || ruin) &&
           p.behavior >= BEHF_STATIC && p.behavior <= BEHF_PORTRET && !(p.flags & ~map_prop_flags) &&
           finite_vector(p.position) && finite_vector(p.angles) && std::isfinite(p.scale) && p.scale > 0 &&
           p.ablaze_ms >= 0 && p.next_effect >= 0 && p.next_sound >= 0 && p.burn_time >= 0 &&
           p.burn_opacity >= 0 && p.burn_opacity <= 255 && p.max_health >= 0 && p.health <= p.max_health &&
           p.nearby_state >= -1 && p.nearby_state <= 3 && p.spawned_robot >= -1 &&
           (p.behavior == BEHF_SPAWNER || p.spawned_robot == 0) &&
           p.photo >= 0 && std::isfinite(p.seek_radius) && p.seek_radius >= 0 &&
           p.time >= 0 && p.time_next >= 0 && p.frame >= 0 && p.model_frame >= 0 && p.animation >= 0 &&
           p.looped >= 0 && p.looped <= 1;
}

std::optional<std::string> encode_map_prop(const MapPropState &p) {
    if (!valid_map_prop(p)) return std::nullopt;
    std::string bytes;
    map_prop_fields(p, [&](auto... values) {
        (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
    });
    return bytes;
}

std::optional<MapPropState> decode_map_prop(std::string_view bytes) {
    Reader in(bytes);
    MapPropState p{};
    map_prop_fields(p, [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    });
    if (!in.done() || !valid_map_prop(p)) return std::nullopt;
    return p;
}

namespace {

template<class Pose, class Field>
void robot_pose_fields(Pose &p, Field field) {
    field(p.center.x, p.center.y, p.center.z, p.bounds_min.x, p.bounds_min.y, p.bounds_min.z,
          p.bounds_max.x, p.bounds_max.y, p.bounds_max.z, p.linked_foot.x, p.linked_foot.y, p.radius, p.max_speed,
          p.animation, p.bounds_time, p.linked_frame, p.base_time, p.dirty_transform, p.flags);
    for (auto *matrix : {&p.matrix, &p.inverse})
        for (auto &row : matrix->m)
            for (auto &value : row) field(value);
}

template<class PoseUnit, class Field>
void robot_pose_unit_fields(PoseUnit &part, Field field) {
    field(part.animation.time, part.animation.time_next, part.animation.frame, part.animation.vo_frame,
          part.animation.anim, part.animation.anim_looped, part.angle, part.next_animation_time);
    for (auto *matrix : {&part.matrix, &part.inverse})
        for (auto &row : matrix->m)
            for (auto &value : row) field(value);
}

} // namespace

bool valid_robot_pose(const RobotPose &pose) {
    if (pose.animation < ANIMATION_OFF || pose.animation > ANIMATION_ENDMOVE_BACK || pose.bounds_time < -1 ||
        pose.radius < 0 || pose.max_speed < 0 || pose.linked_frame < 0 || pose.base_time < 0 ||
        (pose.dirty_transform & ~robot_pose_dirty) || (pose.flags & ~robot_pose_flags) ||
        pose.units.empty() || pose.units.size() > MR_MAXUNIT)
        return false;
    bool finite = true;
    const auto fields = [&](auto... values) { finite = finite && (std::isfinite(values) && ...); };
    robot_pose_fields(pose, fields);
    for (const auto &part : pose.units) {
        const auto &a = part.animation;
        if (a.anim < 0 || a.frame < 0 || a.vo_frame < 0 || a.anim_looped < 0 || a.anim_looped > 1)
            return false;
        robot_pose_unit_fields(part, fields);
    }
    return finite;
}

std::optional<std::string> encode_robot_pose(const RobotPose &pose) {
    if (!valid_robot_pose(pose)) return std::nullopt;
    std::string bytes;
    const auto field = [&](auto... values) { (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...); };
    robot_pose_fields(pose, field);
    write_int(bytes, pose.units.size(), 4);
    for (const auto &part : pose.units) robot_pose_unit_fields(part, field);
    return bytes;
}

std::optional<RobotPose> decode_robot_pose(std::string_view bytes) {
    Reader in(bytes);
    RobotPose pose{};
    const auto field = [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    };
    robot_pose_fields(pose, field);
    const auto count = in.u32();
    if (count > MR_MAXUNIT || in.remaining() != count * std::size_t(40 * 4)) return std::nullopt;
    pose.units.resize(count);
    for (auto &part : pose.units) robot_pose_unit_fields(part, field);
    if (!in.done() || !valid_robot_pose(pose)) return std::nullopt;
    return pose;
}

namespace {

template<class Wreck, class Field>
void wreck_fields(Wreck &w, Field field) {
    field(w.parent, w.base_time, w.flags, w.ablaze_ms, w.shorted_ms, w.health, w.max_health, w.radius,
          w.center.x, w.center.y, w.center.z);
    for (auto &row : w.matrix.m)
        for (auto &value : row) field(value);
}

template<class Fragment, class Field>
void fragment_fields(Fragment &f, Field field) {
    field(f.ttl, f.position.x, f.position.y, f.position.z, f.velocity.x, f.velocity.y, f.velocity.z,
          f.rotation.x, f.rotation.y, f.rotation.z, f.time, f.time_next, f.frame, f.model_frame, f.animation, f.looped);
    for (auto &row : f.matrix.m)
        for (auto &value : row) field(value);
}

template<class Cannon, class Field>
void cannon_wreck_fields(Cannon &c, Field field) {
    field(c.model, c.side, c.place, c.dismantled, c.position.x, c.position.y, c.angle, c.height_offset);
}

} // namespace

bool valid_wreck(const WreckState &wreck, std::size_t max_fragments) {
    if (wreck.parent < 0 || wreck.base_time < 0 || (!wreck.parent && wreck.base_time) ||
        (wreck.flags & ~wreck_flags) || wreck.ablaze_ms < 0 || wreck.shorted_ms < 0 ||
        wreck.max_health <= 0 || wreck.health > wreck.max_health || wreck.radius < 0 ||
        wreck.fragments.empty() || wreck.fragments.size() > max_fragments) return false;
    bool finite = true;
    const auto valid_fields = [&](auto... values) { finite = finite && (std::isfinite(values) && ...); };
    wreck_fields(wreck, valid_fields);
    for (const auto &fragment : wreck.fragments) {
        if (fragment.ttl < 0 || fragment.time < 0 || fragment.time_next < 0 || fragment.frame < 0 ||
            fragment.model_frame < 0 || fragment.animation < 0 || fragment.looped < 0 || fragment.looped > 1)
            return false;
        fragment_fields(fragment, valid_fields);
    }
    return finite;
}

std::optional<std::string> encode_wreck(const WreckState &wreck) {
    if (!valid_wreck(wreck, std::max(MR_MAXUNIT, MR_MAXCANNONUNIT))) return std::nullopt;
    std::string bytes;
    const auto field = [&](auto... values) { (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...); };
    wreck_fields(wreck, field);
    write_int(bytes, wreck.fragments.size(), 4);
    for (const auto &fragment : wreck.fragments) fragment_fields(fragment, field);
    return bytes;
}

std::optional<WreckState> decode_wreck(std::string_view bytes, std::size_t max_fragments) {
    Reader in(bytes);
    const auto field = [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    };
    WreckState wreck{};
    wreck_fields(wreck, field);
    const auto count = in.u32();
    if (count > max_fragments || in.remaining() != count * std::size_t(32 * 4)) return std::nullopt;
    wreck.fragments.resize(count);
    for (auto &fragment : wreck.fragments) fragment_fields(fragment, field);
    if (!in.done() || !valid_wreck(wreck, max_fragments)) return std::nullopt;
    return wreck;
}

bool valid_cannon_wreck(const CannonWreck &cannon) {
    return cannon.model > 0 && cannon.model <= CANNON_TYPE_CNT && cannon.side >= 0 && cannon.side < 32 &&
           cannon.place >= -1 && (cannon.dismantled == 0 || cannon.dismantled == 1) &&
           (!cannon.dismantled || cannon.wreck.parent == 0) && cannon.wreck.base_time == 0 &&
           std::isfinite(cannon.position.x) &&
           std::isfinite(cannon.position.y) && std::isfinite(cannon.angle) && std::isfinite(cannon.height_offset) &&
           valid_wreck(cannon.wreck, MR_MAXCANNONUNIT);
}

std::optional<std::string> encode_cannon_wreck(const CannonWreck &cannon) {
    if (!valid_cannon_wreck(cannon)) return std::nullopt;
    auto encoded = encode_wreck(cannon.wreck);
    if (!encoded) return std::nullopt;
    std::string bytes;
    cannon_wreck_fields(cannon, [&](auto... values) {
        (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
    });
    bytes += *encoded;
    return bytes;
}

std::optional<CannonWreck> decode_cannon_wreck(std::string_view bytes) {
    Reader in(bytes);
    CannonWreck cannon{};
    cannon_wreck_fields(cannon, [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    });
    auto wreck = decode_wreck(in.take(in.remaining()), MR_MAXCANNONUNIT);
    if (!in.done() || !wreck) return std::nullopt;
    cannon.wreck = std::move(*wreck);
    if (!valid_cannon_wreck(cannon)) return std::nullopt;
    return cannon;
}

bool valid_queued_cannon(const QueuedCannon &c) {
    for (float value : {c.position.x, c.position.y, c.angle, c.height_offset, c.hit_points, c.max_hit_points})
        if (!std::isfinite(value)) return false;
    return c.model > 0 && c.model <= CANNON_TYPE_CNT && c.side > 0 && c.side < 32 &&
           c.place >= -1 && c.next_think >= 0 && c.hit_points >= 0 &&
           c.max_hit_points > 0 && c.hit_points <= c.max_hit_points;
}

std::optional<std::string> encode_queued_cannon(const QueuedCannon &cannon) {
    if (!valid_queued_cannon(cannon)) return std::nullopt;
    std::string bytes;
    queued_cannon_fields(cannon, [&](auto... values) {
        (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
    });
    return bytes;
}

std::optional<QueuedCannon> decode_queued_cannon(std::string_view bytes) {
    Reader in(bytes);
    QueuedCannon cannon{};
    queued_cannon_fields(cannon, [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    });
    if (!in.done() || !valid_queued_cannon(cannon)) return std::nullopt;
    return cannon;
}

bool valid_cannon_state(const CannonState &c) {
    if (c.model <= 0 || c.model > CANNON_TYPE_CNT || c.side < 0 || c.side >= 32 || c.place < -1 ||
        c.parent < 0 || c.target < -1 || c.order_target < 0 || c.driver < -1 || c.driver >= 32 || c.pilot < -1 ||
        ((c.driver == -1) != (c.pilot == -1)) || c.next_think < 0 || c.null_target_time < 0 ||
        c.time_from_fire < 0 || c.under_attack < 0 || (c.flags & ~cannon_state_flags) ||
        c.order_at_point > 1 || (c.order_at_point && c.order_target) || !valid_damage_status(c.damage) ||
        c.units.empty() || c.units.size() > MR_MAXCANNONUNIT || c.weapons.empty() || c.weapons.size() > 2)
        return false;
    for (float value : {c.position.x, c.position.y, c.angle, c.pitch, c.height_offset, c.radius, c.retired_target_radius})
        if (!std::isfinite(value)) return false;
    if (!finite_vector(c.center) || !finite_vector(c.fire_center) || !finite_vector(c.target_dispersion) ||
        !finite_vector(c.order_point) || !finite_vector(c.retired_target_center) || c.radius <= 0 ||
        c.retired_target_radius < 0 || (c.target != -1 &&
        (c.retired_target_radius != 0 || c.retired_target_center != D3DXVECTOR3(0, 0, 0))))
        return false;
    for (const auto &unit : c.units) {
        if (!std::isfinite(unit.angle) || unit.time < 0 || unit.time_next < 0 || unit.frame < 0 ||
            unit.model_frame < 0 || unit.animation < 0 || unit.looped < 0 || unit.looped > 1)
            return false;
        for (const auto &row : unit.matrix.m)
            for (float value : row)
                if (!std::isfinite(value)) return false;
    }
    for (const auto &weapon : c.weapons)
        if (!valid_weapon_timing(weapon.timing) || !finite_vector(weapon.muzzle) || !finite_vector(weapon.direction))
            return false;
    return true;
}

std::optional<std::string> encode_cannon_state(const CannonState &c) {
    if (!valid_cannon_state(c)) return std::nullopt;
    std::string bytes;
    const auto field = [&](auto... values) {
        (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
    };
    cannon_fields(c, field);
    write_int(bytes, c.units.size(), 4);
    for (const auto &unit : c.units) cannon_unit_fields(unit, field);
    write_int(bytes, c.weapons.size(), 4);
    for (const auto &weapon : c.weapons) cannon_weapon_fields(weapon, field);
    return bytes;
}

std::optional<CannonState> decode_cannon_state(std::string_view bytes) {
    Reader in(bytes);
    CannonState c{};
    const auto field = [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    };
    cannon_fields(c, field);
    const auto units = in.u32();
    if (units > MR_MAXCANNONUNIT || in.remaining() < units * 23 * 4 + 4) return std::nullopt;
    c.units.resize(units);
    for (auto &unit : c.units) cannon_unit_fields(unit, field);
    const auto weapons = in.u32();
    if (weapons > 2 || in.remaining() != weapons * 24 * 4) return std::nullopt;
    c.weapons.resize(weapons);
    for (auto &weapon : c.weapons) cannon_weapon_fields(weapon, field);
    if (!in.done() || !valid_cannon_state(c)) return std::nullopt;
    return c;
}

namespace {

template<class Side, class Field>
void tactics_fields(Side &s, Field field) {
    field(s.last_high_level, s.last_tactical, s.last_regroup, s.last_under_fire, s.next_opponent, s.opponent, s.strength);
}

template<class Team, class Field>
void tactics_team_fields(Team &t, Field field) {
    field(t.m_RobotCnt, t.m_GroupCnt, t.m_WaitUnionLast, t.m_Strength, t.m_TargetRegion, t.m_TargetRegionGoal,
          t.m_CenterMass.x, t.m_CenterMass.y, t.m_RadiusMass, t.m_Rect.left, t.m_Rect.top, t.m_Rect.right,
          t.m_Rect.bottom, t.m_Center.x, t.m_Center.y, t.m_Radius, t.m_RegionMassPrev, t.m_RegionMass,
          t.m_RegionNearDanger, t.m_RegionFarDanger, t.m_RegionNearEnemy, t.m_RegionNearRetreat,
          t.m_RegionNearForward, t.m_RegionNerestBase, t.m_Brave, t.m_BraveStrangeCancel, t.m_ActionTime,
          t.m_RegionNext);
}

template<class Region, class Field>
void tactics_region_fields(Region &r, Field field) {
    field(r.m_WarEnemyRobotCnt, r.m_WarEnemyCannonCnt, r.m_WarEnemyBuildingCnt, r.m_WarEnemyBaseCnt,
          r.m_EnemyRobotCnt, r.m_EnemyCannonCnt, r.m_EnemyBuildingCnt, r.m_EnemyBaseCnt, r.m_Danger, r.m_DangerAdd,
          r.m_NeutralCannonCnt, r.m_NeutralBuildingCnt, r.m_NeutralBaseCnt, r.m_OurRobotCnt, r.m_OurCannonCnt,
          r.m_OurBuildingCnt, r.m_OurBaseCnt, r.m_EnemyRobotDist, r.m_EnemyBuildingDist, r.m_OurBaseDist, r.m_Data);
}

bool valid_tactics(const SideTactics &s, int region_count) {
    if (region_count < 0 || s.groups.size() != MAX_LOGIC_GROUP ||
        (!s.regions.empty() && s.regions.size() != std::size_t(region_count)) ||
        !std::isfinite(s.strength) || s.opponent < -1 || s.opponent > Commands::max_side)
        return false;
    const auto region = [region_count](int id) { return id >= -1 && id < std::max(1, region_count); };
    const auto action = [&](const SMatrixLogicAction &a) {
        return a.m_Type >= mlat_None && a.m_Type <= mlat_Intercept && region(a.m_Region) &&
               a.m_RegionPathCnt >= 0 && a.m_RegionPathCnt <= REGION_PATH_MAX_CNT &&
               std::all_of(a.m_RegionPath, a.m_RegionPath + a.m_RegionPathCnt,
                           [region_count](int id) { return id >= 0 && id < region_count; });
    };
    for (const auto &g : s.groups) {
        if (g.m_Team < -1 || g.m_Team >= MAX_TEAM_CNT || !std::isfinite(g.m_Strength) || !action(g.m_Action))
            return false;
    }
    for (const auto &entry : s.teams) {
        const auto &t = entry.team;
        if (t.m_ActionCnt < 0 || t.m_ActionCnt > int(std::size(t.m_ActionList)) || t.m_RegionListCnt < 0 ||
            t.m_RegionListCnt > MAX_ROBOTS || !std::isfinite(t.m_Strength) || !std::isfinite(t.m_BraveStrangeCancel) ||
            !action(t.m_Action) || !action(t.m_ActionPrev) ||
            !std::all_of(t.m_ActionList, t.m_ActionList + t.m_ActionCnt, action))
            return false;
        for (int id : {t.m_TargetRegion, t.m_TargetRegionGoal, t.m_RegionMassPrev, t.m_RegionMass, t.m_RegionNearDanger,
                       t.m_RegionFarDanger, t.m_RegionNearEnemy, t.m_RegionNearRetreat, t.m_RegionNearForward,
                       t.m_RegionNerestBase, t.m_RegionNext})
            if (!region(id)) return false;
        for (int i = 0; i < t.m_RegionListCnt; ++i)
            if (t.m_RegionList[i] < 0 || t.m_RegionList[i] >= region_count || t.m_RegionListRobots[i] <= 0) return false;
        if (entry.route.start < -1 || entry.route.end < -1) return false;
        for (const auto &alternative : entry.route.alternatives) {
            if (alternative.distance < 0) return false;
            for (const auto &step : alternative.steps)
                if (step.road < -1 || step.junction < 0) return false;
        }
    }
    return std::all_of(s.regions.begin(), s.regions.end(), [](const auto &r) {
        return std::isfinite(r.m_Danger) && std::isfinite(r.m_DangerAdd);
    });
}

} // namespace

std::optional<std::string> encode_side_tactics(const SideTactics &state, int region_count) {
    if (!valid_tactics(state, region_count)) return std::nullopt;
    std::string bytes;
    const auto field = [&](auto... values) { (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...); };
    const auto action = [&](const SMatrixLogicAction &a) {
        field(a.m_Type, a.m_Region, a.m_RegionPathCnt);
        for (int i = 0; i < a.m_RegionPathCnt; ++i) field(a.m_RegionPath[i]);
    };
    tactics_fields(state, field);
    for (const auto &g : state.groups) {
        field(g.RobotsCnt(), int(g.IsWar()), g.m_Team, g.m_Strength);
        action(g.m_Action);
    }
    for (const auto &entry : state.teams) {
        const auto &t = entry.team;
        const auto flags = (t.IsWar() ? 1u : 0u) | (t.IsStay() ? 2u : 0u) | (t.IsWaitUnion() ? 4u : 0u) |
                           (t.IsRobotInDesRegion() ? 8u : 0u) | (t.IsRegroupOnlyAfterWar() ? 16u : 0u) |
                           (t.IslOk() ? 32u : 0u);
        field(unsigned(t.Move()), flags);
        tactics_team_fields(t, field);
        action(t.m_Action);
        action(t.m_ActionPrev);
        field(t.m_ActionCnt);
        for (int i = 0; i < t.m_ActionCnt; ++i) action(t.m_ActionList[i]);
        field(t.m_RegionListCnt);
        for (int i = 0; i < t.m_RegionListCnt; ++i) field(t.m_RegionList[i], t.m_RegionListRobots[i]);
        const auto &route = entry.route;
        field(route.start, route.end);
        write_road_alternatives(bytes, route.alternatives);
    }
    write_int(bytes, state.regions.size(), 4);
    for (const auto &region : state.regions) tactics_region_fields(region, field);
    if (bytes.size() > max_bytes) return std::nullopt;
    return bytes;
}

std::optional<SideTactics> decode_side_tactics(std::string_view bytes, int region_count) {
    if (bytes.size() > max_bytes || region_count < 0) return std::nullopt;
    Reader in(bytes);
    const auto field = [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    };
    const auto action = [&](SMatrixLogicAction &a) {
        int type = 0;
        field(type, a.m_Region, a.m_RegionPathCnt);
        if (type < mlat_None || type > mlat_Intercept || a.m_RegionPathCnt < 0 ||
            a.m_RegionPathCnt > REGION_PATH_MAX_CNT) return false;
        a.m_Type = static_cast<EMatrixLogicActionType>(type);
        for (int i = 0; i < a.m_RegionPathCnt; ++i) field(a.m_RegionPath[i]);
        return true;
    };
    SideTactics state{};
    tactics_fields(state, field);
    state.groups.resize(MAX_LOGIC_GROUP);
    for (auto &g : state.groups) {
        int robots = 0, war = 0;
        field(robots, war, g.m_Team, g.m_Strength);
        if (robots < 0 || robots > 0xffff || (war != 0 && war != 1) || !action(g.m_Action)) return std::nullopt;
        g.RobotsCnt(robots);
        g.SetWar(war != 0);
    }
    for (auto &entry : state.teams) {
        auto &t = entry.team;
        const auto move = in.u32();
        const auto flags = in.u32();
        if (move > 255 || flags > 63) return std::nullopt;
        t.Move(BYTE(move));
        t.SetWar((flags & 1u) != 0);
        t.SetStay((flags & 2u) != 0);
        t.SetWaitUnion((flags & 4u) != 0);
        t.SetRobotInDesRegion((flags & 8u) != 0);
        t.SetRegroupOnlyAfterWar((flags & 16u) != 0);
        t.SetlOk((flags & 32u) != 0);
        tactics_team_fields(t, field);
        if (!action(t.m_Action) || !action(t.m_ActionPrev)) return std::nullopt;
        field(t.m_ActionCnt);
        if (t.m_ActionCnt < 0 || t.m_ActionCnt > int(std::size(t.m_ActionList))) return std::nullopt;
        for (int i = 0; i < t.m_ActionCnt; ++i)
            if (!action(t.m_ActionList[i])) return std::nullopt;
        field(t.m_RegionListCnt);
        if (t.m_RegionListCnt < 0 || t.m_RegionListCnt > MAX_ROBOTS) return std::nullopt;
        for (int i = 0; i < t.m_RegionListCnt; ++i) field(t.m_RegionList[i], t.m_RegionListRobots[i]);
        auto &route = entry.route;
        field(route.start, route.end);
        if (!read_road_alternatives(in, route.alternatives)) return std::nullopt;
    }
    const auto regions = in.u32();
    if ((regions != 0 && regions != std::uint32_t(region_count)) || regions > in.remaining() / (21 * 4))
        return std::nullopt;
    state.regions.resize(regions);
    for (auto &region : state.regions) tactics_region_fields(region, field);
    if (!in.done() || !valid_tactics(state, region_count)) return std::nullopt;
    return state;
}

bool valid_player_groups(std::span<const PlayerGroup> groups) {
    int next = 0;
    std::size_t remaining = max_bytes - 4;
    for (const auto &g : groups) {
        if (g.index < next || g.index >= MAX_LOGIC_GROUP || g.order < mpo_Stop || g.order > mpo_AutoDefence ||
            g.robots <= 0 || g.target < 0 || g.region < -1 || (g.flags & ~player_group_flags) ||
            g.regions.size() > REGION_PATH_MAX_CNT || g.route.start < -1 || g.route.end < -1 ||
            remaining < 56 + g.regions.size() * 4)
            return false;
        next = g.index + 1;
        remaining -= 56 + g.regions.size() * 4;
        for (const auto &alternative : g.route.alternatives) {
            if (alternative.distance < 0 || remaining < 8 || alternative.steps.size() > (remaining - 8) / 8)
                return false;
            remaining -= 8 + alternative.steps.size() * 8;
            for (const auto &step : alternative.steps)
                if (step.road < -1 || step.junction < 0) return false;
        }
    }
    return true;
}

std::optional<std::string> encode_player_groups(std::span<const PlayerGroup> groups) {
    if (!valid_player_groups(groups)) return std::nullopt;
    std::string bytes;
    write_int(bytes, groups.size(), 4);
    const auto field = [&](auto... values) {
        (write_int(bytes, std::bit_cast<std::uint32_t>(values), 4), ...);
    };
    for (const auto &g : groups) {
        player_group_fields(g, field);
        write_int(bytes, g.regions.size(), 4);
        for (const int region : g.regions) field(region);
        write_road_alternatives(bytes, g.route.alternatives);
    }
    return bytes;
}

std::optional<std::vector<PlayerGroup>> decode_player_groups(std::string_view bytes) {
    if (bytes.size() > max_bytes) return std::nullopt;
    Reader in(bytes);
    const auto field = [&](auto &...values) {
        ((values = std::bit_cast<std::remove_reference_t<decltype(values)>>(in.u32())), ...);
    };
    const auto count = in.u32();
    if (count > MAX_LOGIC_GROUP || count > in.remaining() / 56) return std::nullopt;
    std::vector<PlayerGroup> groups(count);
    for (auto &g : groups) {
        player_group_fields(g, field);
        const auto regions = in.u32();
        if (regions > REGION_PATH_MAX_CNT || regions > in.remaining() / 4) return std::nullopt;
        g.regions.resize(regions);
        for (auto &region : g.regions) field(region);
        if (!read_road_alternatives(in, g.route.alternatives)) return std::nullopt;
    }
    if (!in.done() || !valid_player_groups(groups)) return std::nullopt;
    return groups;
}

std::optional<std::string> encode_scene_records(std::span<const std::string> records) {
    std::string bytes;
    for (const auto &record : records) {
        if (record.empty() || bytes.size() > max_bytes - 4 || record.size() > max_bytes - bytes.size() - 4)
            return std::nullopt;
        write_bytes(bytes, record);
    }
    return bytes;
}

std::optional<std::vector<std::string_view>> decode_scene_records(std::string_view bytes, std::size_t count) {
    if (bytes.size() > max_bytes || count > bytes.size() / 5) return std::nullopt;
    Reader in(bytes);
    std::vector<std::string_view> records;
    records.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto record = in.sized(max_bytes);
        if (record.empty()) return std::nullopt;
        records.push_back(record);
    }
    if (!in.done()) return std::nullopt;
    return records;
}

std::optional<std::string> encode(const Snapshot &snapshot) {
    if (!valid_state(snapshot) || snapshot.sections.empty() || snapshot.sections.size() > last_section)
        return std::nullopt;
    std::string out(magic);
    write_int(out, version, 4);
    for (const auto *field : {&snapshot.identity.battle, &snapshot.identity.build, &snapshot.identity.data, &snapshot.identity.map}) {
        if (field->empty() || field->size() > max_identity_field) return std::nullopt;
        write_bytes(out, *field);
    }
    const auto &boundary = snapshot.boundary;
    for (const auto value : {boundary.turn, boundary.time_ms, boundary.turn_ms, boundary.step_ms, snapshot.rng.value})
        write_int(out, value, 4);
    write_int(out, snapshot.rng.draws, 8);
    write_int(out, static_cast<std::uint32_t>(snapshot.rng.mode), 4);
    write_int(out, snapshot.next_sim_id, 4);
    write_int(out, snapshot.sections.size(), 4);

    std::uint32_t previous = 0;
    for (const auto &section : snapshot.sections) {
        const auto kind = static_cast<std::uint32_t>(section.kind);
        if (kind <= previous || kind > last_section || out.size() > max_bytes - 12 ||
            section.bytes.size() > max_bytes - out.size() - 12)
            return std::nullopt;
        write_int(out, kind, 4);
        write_bytes(out, section.bytes);
        previous = kind;
    }
    write_int(out, checksum(out), 4);
    return out;
}

std::optional<Snapshot> decode(std::string_view bytes, const Identity &expected) {
    if (bytes.size() > max_bytes || bytes.size() < magic.size() + 8) return std::nullopt;
    const auto payload = bytes.substr(0, bytes.size() - 4);
    if (Reader(bytes.substr(payload.size())).u32() != checksum(payload)) return std::nullopt;

    Reader in(payload);
    if (in.take(magic.size()) != magic || in.u32() != version) return std::nullopt;
    for (const auto *field : {&expected.battle, &expected.build, &expected.data, &expected.map}) {
        if (field->empty() || *field != in.sized(max_identity_field)) return std::nullopt;
    }
    Snapshot snapshot{expected, {in.u32(), in.u32(), in.u32(), in.u32()}, {in.u32(), in.integer(8), static_cast<random::Mode>(in.u32())}, in.u32(), {}};
    const auto count = in.u32();
    if (!valid_state(snapshot) || count == 0 || count > last_section) return std::nullopt;

    std::uint32_t previous = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto kind = in.u32();
        if (kind <= previous || kind > last_section) return std::nullopt;
        snapshot.sections.push_back({static_cast<SectionKind>(kind), std::string(in.sized(max_bytes))});
        previous = kind;
    }
    if (!in.done()) return std::nullopt;
    return snapshot;
}

std::optional<std::string> compress(std::string_view envelope) {
    if (envelope.empty() || envelope.size() > max_bytes) return std::nullopt;
    std::string bytes;
    write_int(bytes, envelope.size(), 4);
    uLongf compressed = compressBound(static_cast<uLong>(envelope.size()));
    bytes.resize(4 + compressed);
    if (compress2(reinterpret_cast<Bytef *>(bytes.data() + 4), &compressed,
                  reinterpret_cast<const Bytef *>(envelope.data()), static_cast<uLong>(envelope.size()), Z_BEST_SPEED) != Z_OK ||
        compressed > max_bytes - 4)
        return std::nullopt;
    bytes.resize(4 + compressed);
    return bytes;
}

std::optional<Snapshot> decode_compressed(std::string_view bytes, const Identity &expected) {
    if (bytes.size() <= 4 || bytes.size() > max_bytes) return std::nullopt;
    const auto size = Reader(bytes).u32();
    if (size == 0 || size > max_bytes) return std::nullopt;
    bytes.remove_prefix(4);
    std::string envelope(size, '\0');
    uLongf decoded = size;
    uLong consumed = static_cast<uLong>(bytes.size());
    if (uncompress2(reinterpret_cast<Bytef *>(envelope.data()), &decoded,
                    reinterpret_cast<const Bytef *>(bytes.data()), &consumed) != Z_OK ||
        decoded != size || consumed != bytes.size())
        return std::nullopt;
    return decode(envelope, expected);
}

namespace {

bool valid_spatial_state(const SpatialState &state, std::size_t group_count) {
    std::vector<std::uint32_t> last_group(state.near_bases.size(), UINT32_MAX);
    std::vector<unsigned char> occurrences(state.near_bases.size());
    for (std::size_t i = 0; i < state.groups.size(); ++i) {
        const auto &group = state.groups[i];
        if (group.index >= group_count || (i && group.index <= state.groups[i - 1].index) ||
            !std::isfinite(group.max_object_z) || !std::isfinite(group.max_robot_z)) return false;
        for (auto slot : group.members) {
            if (slot >= occurrences.size() || last_group[slot] == group.index ||
                ++occurrences[slot] > MAX_GROUPS_PER_OBJECT) return false;
            last_group[slot] = group.index;
        }
    }
    return true;
}

} // namespace

std::optional<std::string> encode_spatial_state(const SpatialState &state, std::size_t group_count) {
    constexpr std::size_t header = 5 * 4;
    std::size_t size = (1 + state.near_bases.size()) * 4;
    if (size > max_bytes || !valid_spatial_state(state, group_count)) return std::nullopt;
    for (const auto &group : state.groups) {
        size += header + group.members.size() * 4;
        if (size > max_bytes) return std::nullopt;
    }
    std::string bytes;
    bytes.reserve(size);
    write_int(bytes, state.groups.size(), 4);
    for (auto count : state.near_bases) write_int(bytes, std::bit_cast<std::uint32_t>(count), 4);
    for (const auto &group : state.groups) {
        write_int(bytes, group.index, 4);
        write_int(bytes, std::bit_cast<std::uint32_t>(group.max_object_z), 4);
        write_int(bytes, std::bit_cast<std::uint32_t>(group.max_robot_z), 4);
        write_int(bytes, group.has_base, 4);
        write_int(bytes, group.members.size(), 4);
        for (auto slot : group.members) write_int(bytes, slot, 4);
    }
    return bytes;
}

std::optional<SpatialState> decode_spatial_state(std::string_view bytes, std::size_t group_count,
                                                 std::size_t object_count) {
    if (bytes.size() > max_bytes) return std::nullopt;
    Reader in(bytes);
    const auto count = in.u32();
    if (count > group_count || object_count > in.remaining() / 4) return std::nullopt;
    SpatialState state;
    state.near_bases.reserve(object_count);
    for (std::size_t i = 0; i < object_count; ++i)
        state.near_bases.push_back(std::bit_cast<std::int32_t>(in.u32()));
    if (count > in.remaining() / (5 * 4)) return std::nullopt;
    state.groups.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto index = in.u32();
        const auto max_object_z = std::bit_cast<float>(in.u32());
        const auto max_robot_z = std::bit_cast<float>(in.u32());
        const auto has_base = in.u32();
        const auto members = in.u32();
        if (has_base > 1 || members > object_count || members > in.remaining() / 4) return std::nullopt;
        auto &group = state.groups.emplace_back(SpatialGroup{index, max_object_z, max_robot_z, has_base != 0, {}});
        group.members.reserve(members);
        for (std::uint32_t j = 0; j < members; ++j) group.members.push_back(in.u32());
    }
    if (!in.done() || !valid_spatial_state(state, group_count)) return std::nullopt;
    return state;
}

} // namespace BattleSnapshot
