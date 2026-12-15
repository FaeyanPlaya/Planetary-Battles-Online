// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include <functional>
#include <string>
#include <vector>

class CMatrixMapStatic;
struct SSpecialBot;

// Player commands: everything a person does to the battle, as data that does not
// depend on the camera, the window or the interface state. The interface issues
// commands; the simulation executes them at the start of a step. Replays and
// network peers feed the same commands, so every peer runs the same battle.
namespace Commands {

enum class Type : int {
    Stop = 1,
    Move,
    Attack,
    Capture,
    Patrol,
    Bomb,
    Repair,
    AutoAttack,
    AutoCapture,
    AutoDefence,
    BuildRobot,
    BuildTurret,
    CancelBuild,
    Maintenance,
    Surrender,  // params: 0 the person gave up, 1 left the battle, 2 lost the connection; the side plays on under the AI
    // Direct control of the robot or turret `target` (a person "in" it): params action (DriveAction), held keys
    // (DRIVE_* bits), the aim's z, then (a shared battle's) the aim's rate per ms in x and y (float bits);
    // x, y: the aim on the ground.
    Drive,
    // The side's person came back after losing the connection (NetBattle): people command it again.
    Rejoin,
    // The turrets `units` fire at the unit `target` while it is in their reach; target 0: they choose their
    // targets themselves again (TurretControl switch).
    TurretAttack,
    // The built turrets `units` are dismantled: their places free, half their price back times their hit points'
    // share (TurretControl switch).
    TurretDismantle,
    // The robots `units` set their bombs off as they die (params: 1) or not (0) (AutoBoom switch).
    AutoBoom,
    // The base `target` sends the robots it builds to the point x, y (params: 1) or to a free place near it as the
    // original did (params: 0) (RallyPoint switch).
    Rally,
    ReleasePilot,  // host-generated; optional departure reason when the side keeps playing
    Formation,     // selected robot IDs, a layout action and, when loaded from a template, one slot per ID
};

enum class DriveAction : int { Input = 0, Enter = 1, Leave = 2, Explode = 3 };
// AIMING: the cursor is over the battle, not the interface (the hull follows the aim).
constexpr int DRIVE_FORWARD = 1, DRIVE_BACKWARD = 2, DRIVE_LEFT = 4, DRIVE_RIGHT = 8, DRIVE_FIRE = 16, DRIVE_AIMING = 32;
// ManualExtras: going sideways, and the weapon slots turned off (DRIVE_SLOT_OFF << (slot - 1), constructor slots 1-5).
constexpr int DRIVE_STRAFE_LEFT = 64, DRIVE_STRAFE_RIGHT = 128, DRIVE_SLOT_OFF = 256;
// TurretAttack's first param: at the command's point of the ground instead of its target (TurretControl).
constexpr int TURRET_AT_POINT = 1;

// Units value meaning "every live robot and flyer of the side" (scripts and bots).
constexpr int ALL_UNITS = -1;

// What a command's line may hold at most (from_line refuses more: the line may be another PC's).
constexpr int max_side = 31, max_units = 1024, max_params = 64;

// Slot zero is the legacy one-person side. Shared sides use lobby roster positions, starting at one.
constexpr int max_pilot = 16;
int local_pilot();
void set_local_pilot(int pilot);

struct Command {
    int time = -1;           // game time (ms) of execution; -1 until scheduled
    int side = 0;
    Type type = Type::Stop;
    float x = 0, y = 0;      // world point of the order
    int target = 0;          // sim id of the target object; 0: none
    std::vector<int> units;  // sim ids of the ordered robots and flyers
    std::vector<int> params; // type-specific, see Commands.cpp
    int pilot = 0;           // authoritative participant slot in a shared battle
};

// Deferred: issued commands wait for the next simulation step (lab, network).
// Otherwise they run at once, as the classic single-player game did.
void set_deferred(bool deferred);
bool deferred();

// From the interface of this client's side.
void issue(Command command);
// Network battles: issued commands go to the peers (Lockstep), which schedule them; null: off.
void set_router(std::function<void(Command)> router);
// At a fixed game time (replays, scripts, peers).
void schedule(Command command);
// Runs every command due at the current game time; called at the start of a step.
void execute_due();
// Receives each command right before it is executed, with its time set.
void set_observer(std::function<void(const Command &)> observer);
// Forgets queued commands, the observer and the router (battle end).
void reset();
// True while the interface may change the battle only through commands.
bool interface_locked();
// False while the battle's commands come from elsewhere only (a lab command replay, a lab run without
// people): the interface then issues none, such as a robot's keys. reset() makes it true.
void set_interface_input(bool live);
bool interface_input();

std::string to_line(const Command &command);
bool from_line(const std::string &line, Command &command);
const char *type_name(Type type);

// Live logic object with this sim id, or nullptr.
CMatrixMapStatic *find(int sim_id);

// BuildRobot params: count, team, chassis, armor, head, then kind and mount of each weapon.
std::vector<int> design_params(const SSpecialBot &design, int count, int team);
bool design_from_params(const std::vector<int> &params, SSpecialBot &design, int &count, int &team);
// Whether a design from a command's numbers can be built: every part's kind is one the game has (they index its
// tables), each weapon's mount is a constructor slot, the team is one of the side's.
bool design_valid(const SSpecialBot &design, int team);

}  // namespace Commands
