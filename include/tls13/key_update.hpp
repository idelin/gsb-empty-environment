#ifndef TLS13_KEY_UPDATE_HPP
#define TLS13_KEY_UPDATE_HPP

#include "tls13/common.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <stdexcept>

namespace tls13 {

enum class KeyUpdateRequest : std::uint8_t {
  UpdateNotRequested = 0,
  UpdateRequested = 1,
};

inline bool is_valid_key_update_request(std::uint8_t value) noexcept {
  return value == static_cast<std::uint8_t>(KeyUpdateRequest::UpdateNotRequested) ||
         value == static_cast<std::uint8_t>(KeyUpdateRequest::UpdateRequested);
}

// Default AEAD record limits per key generation.  Rotate at 2^24 records and
// refuse to encrypt at about 2^24.5 records, the confidentiality limit used by
// TLS 1.3 AEAD cipher suites.
inline constexpr std::uint64_t kAeadSoftLimitDefault = std::uint64_t{1} << 24;
inline constexpr std::uint64_t kAeadHardLimitDefault = 23726566ULL;

struct KeyUpdateConfig {
  std::uint64_t soft_limit = kAeadSoftLimitDefault;
  std::uint64_t hard_limit = kAeadHardLimitDefault;
  // A zero window disables inbound KeyUpdate rate limiting.
  std::uint64_t update_rate_window_ms = 1000;
  std::size_t max_updates_per_window = 8;
};

struct RecordNonce {
  std::uint64_t generation = 0;
  std::uint64_t sequence = 0;

  friend bool operator==(const RecordNonce& lhs,
                         const RecordNonce& rhs) noexcept {
    return lhs.generation == rhs.generation && lhs.sequence == rhs.sequence;
  }

  friend bool operator!=(const RecordNonce& lhs,
                         const RecordNonce& rhs) noexcept {
    return !(lhs == rhs);
  }

  friend bool operator<(const RecordNonce& lhs,
                        const RecordNonce& rhs) noexcept {
    if (lhs.generation != rhs.generation) {
      return lhs.generation < rhs.generation;
    }
    return lhs.sequence < rhs.sequence;
  }
};

struct WritePermit {
  bool ok = false;
  bool fatal = false;
  Alert alert = Alert::None;

  bool key_update_emitted = false;
  RecordNonce key_update_nonce{};
  KeyUpdateRequest key_update_request = KeyUpdateRequest::UpdateNotRequested;

  std::uint64_t generation = 0;
  std::uint64_t sequence = 0;

  RecordNonce nonce() const noexcept { return RecordNonce{generation, sequence}; }
};

struct KeyUpdateTransmission {
  bool ok = false;
  bool fatal = false;
  Alert alert = Alert::None;

  RecordNonce key_update_nonce{};
  KeyUpdateRequest request = KeyUpdateRequest::UpdateNotRequested;
  std::uint64_t new_write_generation = 0;
};

struct ReadPermit {
  bool ok = false;
  bool fatal = false;
  Alert alert = Alert::None;
  std::uint64_t generation = 0;
  std::uint64_t sequence = 0;

  RecordNonce nonce() const noexcept { return RecordNonce{generation, sequence}; }
};

struct ReceiveResult {
  bool ok = false;
  bool fatal = false;
  Alert alert = Alert::None;

  KeyUpdateRequest request = KeyUpdateRequest::UpdateNotRequested;
  bool reply_required = false;
  std::uint64_t new_read_generation = 0;
  std::uint64_t write_generation_for_reply = 0;
};

// Fully decoupled TLS 1.3 traffic-key epoch state.  Read and write generations
// are independent; sequence numbers are per generation and reset on rotation.
class KeyUpdateState {
 public:
  explicit KeyUpdateState(KeyUpdateConfig config = KeyUpdateConfig{})
      : config_(config) {
    if (config_.soft_limit == 0) {
      throw std::invalid_argument("KeyUpdateState: soft_limit must be > 0");
    }
    if (config_.soft_limit > config_.hard_limit) {
      throw std::invalid_argument(
          "KeyUpdateState: soft_limit must be <= hard_limit");
    }
  }

  // A second live copy of a key-epoch state could issue the same nonce twice.
  // Ownership is therefore unique per connection/direction.
  KeyUpdateState(const KeyUpdateState&) = delete;
  KeyUpdateState& operator=(const KeyUpdateState&) = delete;
  KeyUpdateState(KeyUpdateState&&) = delete;
  KeyUpdateState& operator=(KeyUpdateState&&) = delete;

  // Returns the nonce/sequence to use for the next outbound record.  If the
  // soft limit is reached, a KeyUpdate(update_not_requested) is emitted using
  // the current write key, the write key is rotated immediately, and the
  // returned record uses sequence zero of the new generation.  The caller must
  // transmit the KeyUpdate record described by key_update_nonce before sending
  // the returned record.
  WritePermit acquire_write() {
    if (fatal_) {
      return make_write_failure(last_alert_);
    }

    if (write_sequence_ == std::numeric_limits<std::uint64_t>::max()) {
      return make_write_failure(Alert::InternalError);
    }
    if (write_sequence_ >= config_.hard_limit) {
      return make_write_failure(Alert::InternalError);
    }

    WritePermit permit;
    if (write_sequence_ >= config_.soft_limit) {
      const KeyUpdateTransmission update =
          rotate_write(KeyUpdateRequest::UpdateNotRequested);
      if (!update.ok) {
        permit.alert = update.alert;
        permit.fatal = update.fatal;
        return permit;
      }
      permit.key_update_emitted = true;
      permit.key_update_nonce = update.key_update_nonce;
      permit.key_update_request = update.request;
    }

    permit.generation = write_generation_;
    permit.sequence = write_sequence_;
    permit.ok = true;
    ++write_sequence_;
    return permit;
  }

  // Explicitly send KeyUpdate under the current write key and then rotate the
  // write key.  The KeyUpdate record itself consumes one sequence number from
  // the old generation.
  KeyUpdateTransmission initiate_key_update(KeyUpdateRequest request) {
    return rotate_write(request);
  }

  // Consume one inbound record number.  Sequence numbers must never wrap and
  // a peer must not exceed the configured per-generation record policy.
  ReadPermit acquire_read() {
    if (fatal_) {
      return make_read_failure(last_alert_);
    }
    if (read_sequence_ == std::numeric_limits<std::uint64_t>::max()) {
      return make_read_failure(Alert::InternalError);
    }
    if (read_sequence_ >= config_.hard_limit) {
      return make_read_failure(Alert::UnexpectedMessage);
    }

    ReadPermit permit;
    permit.generation = read_generation_;
    permit.sequence = read_sequence_;
    permit.ok = true;
    ++read_sequence_;
    return permit;
  }

  // Process a received KeyUpdate.  The receive key rotates first and
  // read_sequence is reset to zero.  If update_requested was set, the caller
  // may continue sending with the current write key (and its outstanding
  // plaintext) until it calls send_key_update_reply().
  ReceiveResult receive_key_update(KeyUpdateRequest request,
                                   std::uint64_t now_ms) {
    ReceiveResult result;
    result.request = request;

    if (fatal_) {
      result.alert = last_alert_;
      result.fatal = true;
      return result;
    }

    if (!is_valid_key_update_request(
            static_cast<std::uint8_t>(request))) {
      fatal_ = true;
      last_alert_ = Alert::UnexpectedMessage;
      result.alert = Alert::UnexpectedMessage;
      result.fatal = true;
      return result;
    }

    if (!inbound_limiter_.allow(now_ms, config_.update_rate_window_ms,
                                config_.max_updates_per_window)) {
      fatal_ = true;
      last_alert_ = Alert::UnexpectedMessage;
      result.alert = Alert::UnexpectedMessage;
      result.fatal = true;
      return result;
    }

    if (read_generation_ ==
        std::numeric_limits<std::uint64_t>::max()) {
      fatal_ = true;
      last_alert_ = Alert::InternalError;
      result.alert = Alert::InternalError;
      result.fatal = true;
      return result;
    }

    ++read_generation_;
    read_sequence_ = 0;

    if (request == KeyUpdateRequest::UpdateRequested) {
      pending_reply_ = true;
    }

    result.ok = true;
    result.reply_required = pending_reply_;
    result.new_read_generation = read_generation_;
    result.write_generation_for_reply = write_generation_;
    return result;
  }

  ReceiveResult receive_key_update_byte(std::uint8_t raw_request,
                                        std::uint64_t now_ms) {
    if (!is_valid_key_update_request(raw_request)) {
      ReceiveResult result;
      fatal_ = true;
      last_alert_ = Alert::UnexpectedMessage;
      result.alert = Alert::UnexpectedMessage;
      result.fatal = true;
      return result;
    }
    return receive_key_update(
        static_cast<KeyUpdateRequest>(raw_request), now_ms);
  }

  // Send KeyUpdate(update_not_requested) as the response to a previously
  // received update_requested.  The reply is protected with the old write key;
  // the write key then rotates and write_sequence becomes zero.
  KeyUpdateTransmission send_key_update_reply() {
    if (!pending_reply_) {
      KeyUpdateTransmission result;
      if (fatal_) {
        result.alert = last_alert_;
        result.fatal = true;
      } else {
        result.alert = Alert::UnexpectedMessage;
      }
      return result;
    }
    return rotate_write(KeyUpdateRequest::UpdateNotRequested);
  }

  std::uint64_t write_generation() const noexcept { return write_generation_; }

  std::uint64_t write_sequence() const noexcept { return write_sequence_; }

  std::uint64_t read_generation() const noexcept { return read_generation_; }

  std::uint64_t read_sequence() const noexcept { return read_sequence_; }

  bool fatal() const noexcept { return fatal_; }

  Alert last_alert() const noexcept { return last_alert_; }

  bool reply_pending() const noexcept { return pending_reply_; }

  std::size_t inbound_updates_in_window() const noexcept {
    return inbound_limiter_.size();
  }

  const KeyUpdateConfig& config() const noexcept { return config_; }

 private:
  class SlidingWindowLimiter {
   public:
    bool allow(std::uint64_t now_ms, std::uint64_t window_ms,
               std::size_t max_updates) {
      if (window_ms == 0) {
        return true;
      }

      while (!timestamps_.empty()) {
        const std::uint64_t oldest = timestamps_.front();
        if (now_ms >= oldest && now_ms - oldest >= window_ms) {
          timestamps_.pop_front();
        } else {
          break;
        }
      }

      if (timestamps_.size() >= max_updates) {
        return false;
      }
      timestamps_.push_back(now_ms);
      return true;
    }

    std::size_t size() const noexcept { return timestamps_.size(); }

    void clear() noexcept { timestamps_.clear(); }

   private:
    std::deque<std::uint64_t> timestamps_;
  };

  WritePermit make_write_failure(Alert alert_value) {
    fatal_ = true;
    last_alert_ = alert_value;
    WritePermit permit;
    permit.alert = alert_value;
    permit.fatal = true;
    return permit;
  }

  ReadPermit make_read_failure(Alert alert_value) {
    fatal_ = true;
    last_alert_ = alert_value;
    ReadPermit permit;
    permit.alert = alert_value;
    permit.fatal = true;
    return permit;
  }

  KeyUpdateTransmission rotate_write(KeyUpdateRequest request) {
    KeyUpdateTransmission result;
    result.request = request;

    if (fatal_) {
      result.alert = last_alert_;
      result.fatal = true;
      return result;
    }

    if (!is_valid_key_update_request(
            static_cast<std::uint8_t>(request))) {
      fatal_ = true;
      last_alert_ = Alert::UnexpectedMessage;
      result.alert = Alert::UnexpectedMessage;
      result.fatal = true;
      return result;
    }

    if (write_generation_ ==
        std::numeric_limits<std::uint64_t>::max()) {
      fatal_ = true;
      last_alert_ = Alert::InternalError;
      result.alert = Alert::InternalError;
      result.fatal = true;
      return result;
    }

    if (write_sequence_ == std::numeric_limits<std::uint64_t>::max() ||
        write_sequence_ >= config_.hard_limit) {
      fatal_ = true;
      last_alert_ = Alert::InternalError;
      result.alert = Alert::InternalError;
      result.fatal = true;
      return result;
    }

    result.key_update_nonce =
        RecordNonce{write_generation_, write_sequence_};

    ++write_generation_;
    write_sequence_ = 0;
    if (request == KeyUpdateRequest::UpdateNotRequested) {
      pending_reply_ = false;
    }

    result.new_write_generation = write_generation_;
    result.ok = true;
    return result;
  }

  KeyUpdateConfig config_{};
  std::uint64_t write_generation_ = 0;
  std::uint64_t write_sequence_ = 0;
  std::uint64_t read_generation_ = 0;
  std::uint64_t read_sequence_ = 0;
  bool pending_reply_ = false;
  bool fatal_ = false;
  Alert last_alert_ = Alert::None;
  SlidingWindowLimiter inbound_limiter_;
};

}  // namespace tls13

#endif  // TLS13_KEY_UPDATE_HPP
