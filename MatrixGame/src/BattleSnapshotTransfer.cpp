// MatrixGame - licensed under GPLv2 or any later version.
#include "BattleSnapshotTransfer.hpp"

#include "MapShare.hpp"
#include "NetLink.hpp"
#include "Lockstep.hpp"
#include "MatrixMap.hpp"

#include <algorithm>
#include <charconv>
#include <format>

namespace BattleSnapshot {
namespace {

constexpr std::string_view begin = "snapshot-begin ";
constexpr std::string_view chunk = "snapshot-data ";
constexpr std::string_view end = "snapshot-end";
constexpr auto send_queue = 2 * MapShare::chunk_size;

std::optional<std::size_t> number(std::string_view text) {
    std::size_t value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return std::nullopt;
    return value;
}

} // namespace

std::optional<SnapshotSender> SnapshotSender::prepare(const Snapshot &snapshot) {
    const auto envelope = encode(snapshot);
    if (!envelope) return std::nullopt;
    auto compressed = compress(*envelope);
    if (!compressed) return std::nullopt;
    return SnapshotSender(std::move(*compressed));
}

bool SnapshotSender::queue(NetLink::Connection &connection) {
    if (finished_) return true;
    if (!connection.open() || connection.queued() >= send_queue) return false;
    if (!started_) {
        connection.send_line(std::format("{}{}", begin, bytes_.size()));
        started_ = true;
    }
    const std::string_view bytes = bytes_;
    while (sent_ < bytes.size() && connection.queued() < send_queue) {
        const auto count = std::min(MapShare::chunk_size, bytes.size() - sent_);
        connection.send_line(std::format("{}{} {}", chunk, sent_, MapShare::to_base64(bytes.substr(sent_, count))));
        sent_ += count;
    }
    if (sent_ != bytes.size()) return false;
    connection.send_line(std::string(end));
    finished_ = true;
    return true;
}

TransferResult SnapshotReceiver::reject() {
    bytes_.clear();
    snapshot_.reset();
    failed_ = true;
    return TransferResult::invalid;
}

TransferResult SnapshotReceiver::consume(std::string_view line) {
    if (!line.starts_with("snapshot-")) return TransferResult::ignored;
    if (failed_ || finished_) return reject();
    if (line.starts_with(begin)) {
        const auto total = number(line.substr(begin.size()));
        if (size_ || !total || *total <= 4 || *total > max_bytes) return reject();
        size_ = *total;
        return TransferResult::waiting;
    }
    if (!size_) return reject();
    if (line.starts_with(chunk)) {
        const auto body = line.substr(chunk.size());
        const auto split = body.find(' ');
        if (split == std::string_view::npos) return reject();
        const auto offset = number(body.substr(0, split));
        if (!offset || *offset != bytes_.size() || bytes_.size() == size_) return reject();
        const auto encoded = body.substr(split + 1);
        const auto count = std::min(MapShare::chunk_size, size_ - bytes_.size());
        if (encoded.size() != ((count + 2) / 3) * 4) return reject();
        const auto decoded = MapShare::from_base64(encoded);
        if (!decoded || decoded->size() != count) return reject();
        bytes_.append(*decoded);
        return TransferResult::waiting;
    }
    if (line != end || bytes_.size() != size_) return reject();
    snapshot_ = decode_compressed(bytes_, expected_);
    if (!snapshot_) return reject();
    finished_ = true;
    bytes_.clear();
    return TransferResult::complete;
}

RejoinResult RejoinReceiver::consume(std::string &line, Lockstep::Session &session, const Lockstep::Config &config,
                                    CMatrixMap &map) {
    if (line == "snapshot-unavailable") return RejoinResult::replay;
    const auto result = transfer_.consume(line);
    if (result != TransferResult::ignored) {
        if (result == TransferResult::invalid) return RejoinResult::invalid;
        if (result == TransferResult::complete) snapshot_ = transfer_.take();
        return RejoinResult::waiting;
    }
    if (line.starts_with("C ") || line.starts_with("A ")) {
        if (!snapshot_ || line.size() >= max_bytes - history_bytes_) return RejoinResult::invalid;
        history_bytes_ += line.size() + 1;
        history_.push_back(std::move(line));
        return RejoinResult::waiting;
    }
    if (!line.starts_with("history ")) return RejoinResult::ignored;
    if (!snapshot_) return RejoinResult::invalid;

    const auto &snapshot = *snapshot_;
    const auto &boundary = snapshot.boundary;
    if (line != std::format("history {}", boundary.turn) || boundary.turn_ms != std::uint32_t(config.turn_ms) ||
        boundary.step_ms != std::uint32_t(config.step_ms))
        return RejoinResult::invalid;
    try {
        if (!session.install_snapshot_history(int(boundary.turn), int(boundary.time_ms), std::move(history_)) ||
            !map.RestoreBattleSnapshot(snapshot))
            return RejoinResult::invalid;
        const auto checked = map.CaptureBattleSnapshot(snapshot.identity, boundary);
        if (!checked || checked->next_sim_id != snapshot.next_sim_id || checked->rng.value != snapshot.rng.value ||
            checked->rng.mode != snapshot.rng.mode || checked->rng.draws != snapshot.rng.draws ||
            !std::ranges::equal(checked->sections, snapshot.sections, [](const auto &a, const auto &b) {
                return a.kind == b.kind && a.bytes == b.bytes;
            }))
            return RejoinResult::invalid;
    }
    catch (...) {
        return RejoinResult::invalid;
    }
    return RejoinResult::restored;
}

} // namespace BattleSnapshot
