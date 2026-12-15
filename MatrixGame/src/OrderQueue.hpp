// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "Commands.hpp"

#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>

class CMatrixSideUnit;
class CMatrixRobotAI;

// Each order is a barrier for its recipients. Orders for disjoint squads run
// independently, and replacing part of a squad removes only those recipients.
class OrderQueue {
public:
    static constexpr int append_param = 1;
    static bool IsManual(Commands::Type type);
    static bool IsAutomatic(Commands::Type type);

    void ReplaceRecipients(std::span<const int> units);
    void Submit(Commands::Command command, CMatrixSideUnit &side);
    void Advance(CMatrixSideUnit &side);
    void Clear() { m_Orders.clear(); }
    void Suspend();
    void Resume();
    bool Empty() const { return m_Orders.empty(); }

    std::string Save() const;
    static std::optional<OrderQueue> Load(std::string_view bytes, int side, int last_sim_id);

private:
    static constexpr std::size_t max_orders = 1024;
    struct Recipient {
        int id;
        std::uint64_t fire_count = std::numeric_limits<std::uint64_t>::max();
    };
    struct Entry {
        Commands::Command command;
        bool started = false;
        std::vector<Recipient> recipients;
    };

    std::vector<Entry> m_Orders;

    void StartReady(CMatrixSideUnit &side);
    static CMatrixRobotAI *FindRobot(int side, int id);
    static bool Finished(const Entry &entry);
    static void FireAtPoint(Entry &entry);
};
