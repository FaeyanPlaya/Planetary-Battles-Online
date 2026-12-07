// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "BattleSnapshot.hpp"

#include <utility>

namespace NetLink { class Connection; }
namespace Lockstep { class Session; struct Config; }
class CMatrixMap;

namespace BattleSnapshot {

// The reconnect handshake owns authentication, the paused boundary and the
// deadline. These objects own a single bounded transfer on that connection.
class SnapshotSender {
public:
    static std::optional<SnapshotSender> prepare(const Snapshot &snapshot);
    std::size_t compressed_size() const { return bytes_.size(); }
    // Queue more chunks only when the connection's send buffer has room.
    // The caller pumps the connection and monitors its own deadline.
    bool queue(NetLink::Connection &connection);

private:
    explicit SnapshotSender(std::string bytes) : bytes_(std::move(bytes)) {}
    std::string bytes_;
    std::size_t sent_ = 0;
    bool started_ = false, finished_ = false;
};

enum class TransferResult { ignored, waiting, complete, invalid };

class SnapshotReceiver {
public:
    explicit SnapshotReceiver(Identity expected) : expected_(std::move(expected)) {}
    TransferResult consume(std::string_view line);
    std::optional<Snapshot> take() { return std::exchange(snapshot_, std::nullopt); }

private:
    Identity expected_;
    std::string bytes_;
    std::size_t size_ = 0;
    std::optional<Snapshot> snapshot_;
    bool finished_ = false;
    bool failed_ = false;
    TransferResult reject();
};

enum class RejoinResult { ignored, waiting, replay, restored, invalid };

// Reads the snapshot and the archive that follows it before any replay commands run.
class RejoinReceiver {
public:
    explicit RejoinReceiver(Identity expected) : transfer_(std::move(expected)) {}
    RejoinResult consume(std::string &line, Lockstep::Session &session, const Lockstep::Config &config, CMatrixMap &map);

private:
    SnapshotReceiver transfer_;
    std::optional<Snapshot> snapshot_;
    std::vector<std::string> history_;
    std::size_t history_bytes_ = 0;
};

} // namespace BattleSnapshot
