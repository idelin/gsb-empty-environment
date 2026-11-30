#include "quic/connection_id_manager.h"

#include <limits>
#include <stdexcept>
#include <utility>

namespace quic {
namespace {

constexpr std::size_t kMaxConnectionIdLength = 20;

bool SameConnectionId(const std::vector<std::uint8_t>& left,
                      const std::vector<std::uint8_t>& right) {
  return left == right;
}

bool SameToken(const std::array<std::uint8_t, 16>& left,
               const std::array<std::uint8_t, 16>& right) {
  return left == right;
}

ConnectionIdManagerConfig MakeConfig(std::uint64_t active_connection_id_limit,
                                     std::size_t peer_connection_id_length) {
  ConnectionIdManagerConfig config;
  config.active_connection_id_limit = active_connection_id_limit;
  config.peer_connection_id_length = peer_connection_id_length;
  return config;
}

}  // namespace

const char* ToString(ConnectionIdError error) noexcept {
  switch (error) {
    case ConnectionIdError::kNone:
      return "none";
    case ConnectionIdError::kFrameEncodingError:
      return "FRAME_ENCODING_ERROR";
    case ConnectionIdError::kProtocolViolation:
      return "PROTOCOL_VIOLATION";
    case ConnectionIdError::kConnectionIdLimitError:
      return "CONNECTION_ID_LIMIT_ERROR";
  }
  return "unknown";
}

ConnectionIdManager::ConnectionIdManager(
    std::uint64_t active_connection_id_limit)
    : ConnectionIdManager(MakeConfig(active_connection_id_limit, 8)) {}

ConnectionIdManager::ConnectionIdManager(
    std::uint64_t active_connection_id_limit,
    std::size_t peer_connection_id_length)
    : ConnectionIdManager(
          MakeConfig(active_connection_id_limit, peer_connection_id_length)) {}

ConnectionIdManager::ConnectionIdManager(ConnectionIdManagerConfig config)
    : active_connection_id_limit_(config.active_connection_id_limit),
      peer_uses_zero_length_connection_id_(
          config.peer_connection_id_length == 0) {
  if (config.has_initial_peer_connection_id ||
      !config.initial_peer_connection_id.empty()) {
    if (config.initial_peer_connection_id.size() > kMaxConnectionIdLength) {
      throw std::invalid_argument("initial peer connection ID is too long");
    }
    if (config.initial_peer_connection_id.empty()) {
      peer_uses_zero_length_connection_id_ = true;
    }
    PeerConnectionId entry;
    entry.connection_id = config.initial_peer_connection_id;
    entry.stateless_reset_token = config.initial_peer_stateless_reset_token;
    entry.active = true;
    peer_connection_ids_.emplace(0, std::move(entry));
    active_peer_connection_id_count_ = 1;
  }

  if (config.initial_local_connection_id_count > 0) {
    has_local_connection_id_ = true;
    highest_local_sequence_number_ =
        config.initial_local_connection_id_count - 1;
    local_connection_id_count_ = config.initial_local_connection_id_count;
  }
}

void ConnectionIdManager::begin_packet() noexcept {
  packet_in_progress_ = true;
  replacement_requested_in_packet_ = false;
}

void ConnectionIdManager::end_packet() noexcept {
  packet_in_progress_ = false;
  replacement_requested_in_packet_ = false;
}

NewConnectionIdResult ConnectionIdManager::on_new_connection_id(
    const NewConnectionIdFrame& frame) {
  NewConnectionIdResult result;

  if (peer_uses_zero_length_connection_id_) {
    result.error = ConnectionIdError::kProtocolViolation;
    return result;
  }

  if (frame.connection_id.empty() ||
      frame.connection_id.size() > kMaxConnectionIdLength) {
    result.error = ConnectionIdError::kFrameEncodingError;
    return result;
  }

  if (frame.retire_prior_to > frame.sequence_number) {
    result.error = ConnectionIdError::kFrameEncodingError;
    return result;
  }

  auto existing = peer_connection_ids_.find(frame.sequence_number);
  if (existing != peer_connection_ids_.end()) {
    const PeerConnectionId& entry = existing->second;
    if (!SameConnectionId(entry.connection_id, frame.connection_id) ||
        !SameToken(entry.stateless_reset_token,
                   frame.stateless_reset_token)) {
      result.error = ConnectionIdError::kProtocolViolation;
      return result;
    }

    if (frame.retire_prior_to <= entry.retire_prior_to) {
      result.duplicate = true;
      return result;
    }
  }

  apply_peer_retirement(frame.retire_prior_to, &result);

  const bool adds_active_entry = existing == peer_connection_ids_.end();
  const std::size_t active_after =
      active_peer_connection_id_count_ + (adds_active_entry ? 1 : 0);

  if (active_after > active_connection_id_limit_) {
    result.error = ConnectionIdError::kConnectionIdLimitError;
    return result;
  }

  if (existing == peer_connection_ids_.end()) {
    PeerConnectionId new_entry;
    new_entry.connection_id = frame.connection_id;
    new_entry.stateless_reset_token = frame.stateless_reset_token;
    new_entry.retire_prior_to = frame.retire_prior_to;
    const auto inserted = peer_connection_ids_.emplace(
        frame.sequence_number, std::move(new_entry));
    (void)inserted;
    ++active_peer_connection_id_count_;
  } else {
    existing->second.retire_prior_to = frame.retire_prior_to;
  }

  return result;
}

void ConnectionIdManager::apply_peer_retirement(
    std::uint64_t retire_prior_to, NewConnectionIdResult* result) {
  if (retire_prior_to == 0) {
    return;
  }

  for (auto& [sequence_number, entry] : peer_connection_ids_) {
    if (sequence_number >= retire_prior_to) {
      break;
    }
    if (!entry.active) {
      continue;
    }
    entry.active = false;
    --active_peer_connection_id_count_;
    ++retired_peer_connection_id_count_;
    ++result->retired_count;
    result->retired_any = true;
  }
}

RetireConnectionIdResult ConnectionIdManager::on_retire_connection_id(
    const RetireConnectionIdFrame& frame) {
  RetireConnectionIdResult result;

  if (!has_local_connection_id_ ||
      frame.sequence_number > highest_local_sequence_number_) {
    result.error = ConnectionIdError::kProtocolViolation;
    return result;
  }

  if (retired_local_sequences_.find(frame.sequence_number) !=
      retired_local_sequences_.end()) {
    result.duplicate = true;
    return result;
  }

  retired_local_sequences_.insert(frame.sequence_number);

  bool replacement_allowed = true;
  if (packet_in_progress_ && replacement_requested_in_packet_) {
    replacement_allowed = false;
  }

  if (replacement_allowed &&
      replacement_connection_id_count_ <
          retired_local_sequences_.size()) {
    result.replacement_sequence = allocate_local_sequence_number();
    ++replacement_connection_id_count_;
    if (packet_in_progress_) {
      replacement_requested_in_packet_ = true;
    }
  }

  return result;
}

std::uint64_t ConnectionIdManager::issue_local_connection_id() {
  return allocate_local_sequence_number();
}

std::uint64_t ConnectionIdManager::allocate_local_sequence_number() {
  if (!has_local_connection_id_) {
    has_local_connection_id_ = true;
    highest_local_sequence_number_ = 0;
    local_connection_id_count_ = 1;
    return 0;
  }

  if (highest_local_sequence_number_ ==
      std::numeric_limits<std::uint64_t>::max()) {
    throw std::overflow_error("local connection ID sequence space exhausted");
  }

  ++highest_local_sequence_number_;
  ++local_connection_id_count_;
  return highest_local_sequence_number_;
}

std::optional<std::uint64_t>
ConnectionIdManager::highest_local_sequence_number() const noexcept {
  if (!has_local_connection_id_) {
    return std::nullopt;
  }
  return highest_local_sequence_number_;
}

bool ConnectionIdManager::is_peer_connection_id_active(
    std::uint64_t sequence_number) const {
  const auto it = peer_connection_ids_.find(sequence_number);
  return it != peer_connection_ids_.end() && it->second.active;
}

bool ConnectionIdManager::is_local_connection_id_retired(
    std::uint64_t sequence_number) const noexcept {
  return retired_local_sequences_.find(sequence_number) !=
         retired_local_sequences_.end();
}

const std::vector<std::uint8_t>*
ConnectionIdManager::active_peer_connection_id(
    std::uint64_t sequence_number) const {
  const auto it = peer_connection_ids_.find(sequence_number);
  if (it == peer_connection_ids_.end() || !it->second.active) {
    return nullptr;
  }
  return &it->second.connection_id;
}

}  // namespace quic
