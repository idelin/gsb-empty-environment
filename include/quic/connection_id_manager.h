#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace quic {

enum class ConnectionIdError : std::uint8_t {
  kNone = 0,
  kFrameEncodingError,
  kProtocolViolation,
  kConnectionIdLimitError,
};

using ErrorCode = ConnectionIdError;
using TransportError = ConnectionIdError;

const char* ToString(ConnectionIdError error) noexcept;

struct NewConnectionIdFrame {
  std::uint64_t sequence_number = 0;
  std::uint64_t retire_prior_to = 0;
  std::vector<std::uint8_t> connection_id;
  std::array<std::uint8_t, 16> stateless_reset_token{};
};

struct RetireConnectionIdFrame {
  std::uint64_t sequence_number = 0;
};

struct NewConnectionIdResult {
  ConnectionIdError error = ConnectionIdError::kNone;
  bool duplicate = false;
  bool retired_any = false;
  std::size_t retired_count = 0;

  bool ok() const noexcept {
    return error == ConnectionIdError::kNone;
  }
};

struct RetireConnectionIdResult {
  ConnectionIdError error = ConnectionIdError::kNone;
  bool duplicate = false;

  // Set when the caller should send a NEW_CONNECTION_ID frame for the
  // returned sequence number. The sequence number has already been allocated.
  std::optional<std::uint64_t> replacement_sequence;

  bool ok() const noexcept {
    return error == ConnectionIdError::kNone;
  }

  bool replacement_requested() const noexcept {
    return replacement_sequence.has_value();
  }
};

struct ConnectionIdManagerConfig {
  // Local transport parameter. The limit includes all peer-provided
  // connection IDs that are still usable, but does not include retired IDs.
  std::uint64_t active_connection_id_limit = 2;

  // A value of zero models a connection whose peer uses zero-length source
  // connection IDs. Such a connection must not receive NEW_CONNECTION_ID.
  std::size_t peer_connection_id_length = 8;

  // Optional peer connection ID used during the handshake. If supplied, it
  // occupies sequence number zero and counts toward the active limit.
  std::vector<std::uint8_t> initial_peer_connection_id;
  std::array<std::uint8_t, 16> initial_peer_stateless_reset_token{};
  bool has_initial_peer_connection_id = false;

  // QUIC connections normally have a source connection ID at sequence zero.
  // Set this to zero only if the endpoint has not issued any local CID yet.
  std::uint64_t initial_local_connection_id_count = 1;
};

class ConnectionIdManager {
 public:
  explicit ConnectionIdManager(std::uint64_t active_connection_id_limit);

  ConnectionIdManager(std::uint64_t active_connection_id_limit,
                      std::size_t peer_connection_id_length);

  explicit ConnectionIdManager(ConnectionIdManagerConfig config);

  ConnectionIdManager(const ConnectionIdManager&) = delete;
  ConnectionIdManager& operator=(const ConnectionIdManager&) = delete;
  ConnectionIdManager(ConnectionIdManager&&) = default;
  ConnectionIdManager& operator=(ConnectionIdManager&&) = default;

  // Marks the beginning of processing one received packet. A packet can
  // contain several frames, so callers should invoke this once before
  // processing the frames in that packet. Without an explicit packet scope,
  // each retire operation is conservatively treated as its own packet.
  void begin_packet() noexcept;
  void end_packet() noexcept;

  NewConnectionIdResult on_new_connection_id(
      const NewConnectionIdFrame& frame);

  RetireConnectionIdResult on_retire_connection_id(
      const RetireConnectionIdFrame& frame);

  // Aliases with names commonly used by frame dispatch loops.
  NewConnectionIdResult handle_new_connection_id(
      const NewConnectionIdFrame& frame) {
    return on_new_connection_id(frame);
  }

  RetireConnectionIdResult handle_retire_connection_id(
      const RetireConnectionIdFrame& frame) {
    return on_retire_connection_id(frame);
  }

  // Allocates the next local CID sequence number. This is for CIDs issued for
  // reasons other than replacement; replacement sequence numbers are allocated
  // automatically by on_retire_connection_id().
  std::uint64_t issue_local_connection_id();

  std::size_t active_peer_connection_id_count() const noexcept {
    return active_peer_connection_id_count_;
  }

  std::size_t retired_peer_connection_id_count() const noexcept {
    return retired_peer_connection_id_count_;
  }

  std::size_t local_connection_id_count() const noexcept {
    return local_connection_id_count_;
  }

  std::size_t retired_local_connection_id_count() const noexcept {
    return retired_local_sequences_.size();
  }

  std::size_t replacement_connection_id_count() const noexcept {
    return replacement_connection_id_count_;
  }

  std::optional<std::uint64_t> highest_local_sequence_number() const noexcept;

  bool is_peer_connection_id_active(std::uint64_t sequence_number) const;

  bool is_local_connection_id_retired(
      std::uint64_t sequence_number) const noexcept;

  const std::vector<std::uint8_t>* active_peer_connection_id(
      std::uint64_t sequence_number) const;

 private:
  struct PeerConnectionId {
    std::vector<std::uint8_t> connection_id;
    std::array<std::uint8_t, 16> stateless_reset_token{};
    std::uint64_t retire_prior_to = 0;
    bool active = true;
  };

  std::uint64_t allocate_local_sequence_number();
  void apply_peer_retirement(std::uint64_t retire_prior_to,
                             NewConnectionIdResult* result);

  std::uint64_t active_connection_id_limit_;
  bool peer_uses_zero_length_connection_id_ = false;

  std::map<std::uint64_t, PeerConnectionId> peer_connection_ids_;
  std::size_t active_peer_connection_id_count_ = 0;
  std::size_t retired_peer_connection_id_count_ = 0;

  bool has_local_connection_id_ = false;
  std::uint64_t highest_local_sequence_number_ = 0;
  std::size_t local_connection_id_count_ = 0;
  std::set<std::uint64_t> retired_local_sequences_;
  std::size_t replacement_connection_id_count_ = 0;

  bool packet_in_progress_ = false;
  bool replacement_requested_in_packet_ = false;
};

}  // namespace quic
