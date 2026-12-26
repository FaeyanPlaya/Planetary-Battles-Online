// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "Commands.hpp"
#include "BaseDef.hpp"

#include <map>
#include <set>
#include <optional>
#include <span>
#include <string_view>

class CMatrixSideUnit;
class CMatrixRobotAI;

class Formations {
public:
    enum Rows { Mixed, ByRole, ByChassis };
    enum class Action { Remember, Reset, Apply, Line, Column, Wedge, Free, Hold };

    void Execute(CMatrixSideUnit &side, const Commands::Command &command);
    static std::vector<CMatrixRobotAI *> Selection(CMatrixSideUnit &side);
    static bool Issue(CMatrixSideUnit &side, Action action);
    std::vector<CPoint> Preview(CMatrixSideUnit &side, std::vector<CMatrixRobotAI *> robots,
                                const Commands::Command &order) const;
    static Commands::Command Drag(CMatrixSideUnit &side, float x, float y, float end_x, float end_y, bool append);
    bool BeginMove(CMatrixSideUnit &side, int group, const CPoint &goal, const Commands::Command *order);
    void Update(CMatrixSideUnit &side);
    void FaceFront(const CMatrixSideUnit &side, CMatrixRobotAI &robot) const;
    bool Active(int group) const { return m_Marches.contains(group); }
    bool IsAtFinalLeg(int group) const;

    bool Empty() const { return m_Layouts.empty() && m_Marches.empty() && m_Free.empty(); }
    std::string Save() const;
    static std::optional<Formations> Load(std::string_view bytes, int last_sim_id);

private:
    struct Slot {
        int forward;
        int lateral;
        int role;
    };
    using Layout = std::map<int, Slot>;
    struct March {
        CPoint goal;
        int direction;
        int candidate_direction;
        int direction_ticks;
        int column_clear_ticks;
        bool column;
        bool final_leg;
        std::vector<CPoint> trail;
        int facing = -1;
    };
    std::vector<Layout> m_Layouts;
    std::map<int, March> m_Marches;
    std::set<int> m_Free;
    static int Role(CMatrixRobotAI &robot);
    static std::vector<Slot> Capture(std::span<CMatrixRobotAI *const> robots);
    static int Pack(const Slot &slot);
    static std::optional<Slot> Unpack(int value);
    static std::vector<CMatrixRobotAI *> GroupRobots(CMatrixSideUnit &side, int group);
    std::vector<Slot> Slots(std::vector<CMatrixRobotAI *> &robots, int width = 0, int rows = Mixed) const;
    bool Assign(CMatrixSideUnit &side, int group, March &march, std::vector<CMatrixRobotAI *> &robots,
                const std::vector<Slot> &slots, const CPoint &anchor, bool column, std::vector<CPoint> *preview = nullptr) const;
};
