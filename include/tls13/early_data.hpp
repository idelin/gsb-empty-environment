#ifndef TLS13_EARLY_DATA_HPP
#define TLS13_EARLY_DATA_HPP

#include "tls13/common.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tls13 {

using TicketIdentity = std::array<std::uint8_t, 32>;
using ReplayId = std::array<std::uint8_t, 32>;

struct TicketInfo {
  std::uint32_t ticket_age_add = 0;
  std::uint64_t issued_at_ms = 0;
  std::uint64_t lifetime_ms = 0;
};

// RFC 8446, Section 4.2.10: ticket_age is carried as a 32-bit value and is
// reconstructed with unsigned modulo-2^32 subtraction.  Doing the subtraction
// through uint64_t and masking makes the wrap-around explicit and avoids
// relying on integer-promotion details.
inline std::uint32_t restore_ticket_age(std::uint32_t obfuscated_ticket_age,
                                        std::uint32_t ticket_age_add) noexcept {
  const std::uint64_t difference =
      static_cast<std::uint64_t>(obfuscated_ticket_age) -
      static_cast<std::uint64_t>(ticket_age_add);
  return static_cast<std::uint32_t>(difference & 0xFFFFFFFFULL);
}

enum class TicketAgeStatus : std::uint8_t {
  Valid = 0,
  Expired,
  ClockSkew,
};

struct TicketAgeCheck {
  TicketAgeStatus status = TicketAgeStatus::Valid;
  std::uint32_t ticket_age_ms = 0;
  std::int64_t expected_age_ms = 0;
  std::int64_t deviation_ms = 0;

  bool ok() const noexcept { return status == TicketAgeStatus::Valid; }
};

namespace detail {

inline std::int64_t saturating_i64(std::uint64_t value) noexcept {
  const std::uint64_t max_i64 =
      static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
  return value > max_i64 ? std::numeric_limits<std::int64_t>::max()
                         : static_cast<std::int64_t>(value);
}

inline std::int64_t saturating_sub_i64(std::int64_t lhs,
                                      std::int64_t rhs) noexcept {
  if (rhs < 0) {
    const std::int64_t limit =
        std::numeric_limits<std::int64_t>::max() + rhs;
    if (lhs > limit) {
      return std::numeric_limits<std::int64_t>::max();
    }
  } else if (rhs > 0) {
    const std::int64_t limit =
        std::numeric_limits<std::int64_t>::min() + rhs;
    if (lhs < limit) {
      return std::numeric_limits<std::int64_t>::min();
    }
  }
  return lhs - rhs;
}

inline std::uint64_t absolute_i64(std::int64_t value) noexcept {
  if (value >= 0) {
    return static_cast<std::uint64_t>(value);
  }
  // Negating INT64_MIN is undefined, so strip one before negating.
  return static_cast<std::uint64_t>(-(value + 1)) + 1U;
}

}  // namespace detail

// Validates the reconstructed ticket age against local time and the ticket
// lifetime.  Both checks must pass before a 0-RTT record may be accepted.
inline TicketAgeCheck verify_ticket_age(const TicketInfo& ticket,
                                        std::uint32_t obfuscated_ticket_age,
                                        std::uint64_t now_ms,
                                        std::uint64_t max_clock_skew_ms) noexcept {
  TicketAgeCheck result;
  result.ticket_age_ms =
      restore_ticket_age(obfuscated_ticket_age, ticket.ticket_age_add);

  if (now_ms >= ticket.issued_at_ms) {
    result.expected_age_ms =
        detail::saturating_i64(now_ms - ticket.issued_at_ms);
  } else {
    result.expected_age_ms =
        -detail::saturating_i64(ticket.issued_at_ms - now_ms);
  }

  result.deviation_ms = detail::saturating_sub_i64(
      static_cast<std::int64_t>(result.ticket_age_ms),
      result.expected_age_ms);

  // A ticket is expired when either the server's view of elapsed time or the
  // client's reconstructed age has exceeded the ticket lifetime.
  if (result.expected_age_ms >
          detail::saturating_i64(ticket.lifetime_ms) ||
      static_cast<std::uint64_t>(result.ticket_age_ms) > ticket.lifetime_ms) {
    result.status = TicketAgeStatus::Expired;
    return result;
  }

  if (detail::absolute_i64(result.deviation_ms) > max_clock_skew_ms) {
    result.status = TicketAgeStatus::ClockSkew;
    return result;
  }

  result.status = TicketAgeStatus::Valid;
  return result;
}

enum class EarlyDataRejection : std::uint8_t {
  None = 0,
  UnknownTicket,
  Expired,
  ClockSkew,
  Replay,
};

struct EarlyDataDecision {
  bool allow_early_data = false;
  EarlyDataRejection rejection = EarlyDataRejection::None;
  TicketAgeCheck age_check{};
};

struct Array32Hash {
  std::size_t operator()(const std::array<std::uint8_t, 32>& value) const
      noexcept {
    std::uint64_t hash = 14695981039346656037ULL;
    for (std::uint8_t byte : value) {
      hash ^= static_cast<std::uint64_t>(byte);
      hash *= 1099511628211ULL;
    }
    return static_cast<std::size_t>(hash);
  }
};

struct EarlyDataConfig {
  std::uint64_t slice_ms = 5000;
  std::uint64_t max_clock_skew_ms = 5000;
};

// Double-buffered replay cache.  Accepted replay identifiers live in the
// current time slice.  When the slice advances by exactly one, the current
// set becomes the previous set, so an identifier accepted immediately before
// a boundary remains visible immediately after the boundary.  Advancing by
// more than one slice discards both sets because those identifiers are older
// than the two-slice replay window.
class EarlyDataStrikeRegister {
 public:
  using Config = EarlyDataConfig;

  explicit EarlyDataStrikeRegister(Config config = Config{})
      : config_(config) {
    if (config_.slice_ms == 0) {
      throw std::invalid_argument("EarlyDataStrikeRegister: slice_ms must be > 0");
    }
    // The two-buffer design retains an identifier for at least one full slice.
    // That must cover the entire ticket-age acceptance window, otherwise an ID
    // could age out of the cache while still passing the age check.
    if (config_.max_clock_skew_ms > config_.slice_ms) {
      throw std::invalid_argument(
          "EarlyDataStrikeRegister: slice_ms must be >= max_clock_skew_ms");
    }
  }

  // Duplicating a replay cache would split the admission history and could
  // allow a replay through the copy that was already seen by the original.
  EarlyDataStrikeRegister(const EarlyDataStrikeRegister&) = delete;
  EarlyDataStrikeRegister& operator=(const EarlyDataStrikeRegister&) = delete;
  EarlyDataStrikeRegister(EarlyDataStrikeRegister&&) = delete;
  EarlyDataStrikeRegister& operator=(EarlyDataStrikeRegister&&) = delete;

  EarlyDataDecision evaluate(const TicketInfo& ticket,
                             std::uint32_t obfuscated_ticket_age,
                             const ReplayId& replay_id,
                             std::uint64_t now_ms) {
    EarlyDataDecision decision;
    decision.age_check = verify_ticket_age(
        ticket, obfuscated_ticket_age, now_ms, config_.max_clock_skew_ms);

    if (decision.age_check.status != TicketAgeStatus::Valid) {
      decision.rejection =
          decision.age_check.status == TicketAgeStatus::Expired
              ? EarlyDataRejection::Expired
              : EarlyDataRejection::ClockSkew;
      return decision;
    }

    advance_to(now_ms);

    if (previous_.find(replay_id) != previous_.end() ||
        current_.find(replay_id) != current_.end()) {
      decision.rejection = EarlyDataRejection::Replay;
      return decision;
    }

    current_.insert(replay_id);
    decision.allow_early_data = true;
    decision.rejection = EarlyDataRejection::None;
    return decision;
  }

  void clear() noexcept {
    initialized_ = false;
    current_slice_ = 0;
    current_.clear();
    previous_.clear();
  }

  std::uint64_t current_slice() const noexcept {
    return current_slice_;
  }

  std::size_t current_entries() const noexcept { return current_.size(); }

  std::size_t previous_entries() const noexcept { return previous_.size(); }

  const Config& config() const noexcept { return config_; }

 private:
  void advance_to(std::uint64_t now_ms) {
    const std::uint64_t next_slice = now_ms / config_.slice_ms;

    if (!initialized_) {
      initialized_ = true;
      current_slice_ = next_slice;
      return;
    }

    // A non-monotonic caller clock must never roll the replay window
    // backwards.  Treat such samples as belonging to the current slice.
    if (next_slice <= current_slice_) {
      return;
    }

    const std::uint64_t delta = next_slice - current_slice_;
    if (delta == 1) {
      previous_ = std::move(current_);
      current_.clear();
    } else {
      previous_.clear();
      current_.clear();
    }
    current_slice_ = next_slice;
  }

  Config config_{};
  bool initialized_ = false;
  std::uint64_t current_slice_ = 0;
  std::unordered_set<ReplayId, Array32Hash> current_;
  std::unordered_set<ReplayId, Array32Hash> previous_;
};

struct EarlyDataRequest {
  TicketIdentity ticket_identity{};
  ReplayId replay_id{};
  std::uint32_t obfuscated_ticket_age = 0;
  std::uint64_t now_ms = 0;
};

// Convenience wrapper that performs ticket_identity lookup and replay
// detection in one call.  Ticket issuance/encryption is intentionally outside
// this dependency-free library.
class EarlyDataGate {
 public:
  explicit EarlyDataGate(EarlyDataStrikeRegister::Config config =
                             EarlyDataStrikeRegister::Config{})
      : register_(config) {}

  void add_ticket(const TicketIdentity& identity, const TicketInfo& ticket) {
    tickets_[identity] = ticket;
  }

  bool remove_ticket(const TicketIdentity& identity) {
    return tickets_.erase(identity) != 0;
  }

  bool has_ticket(const TicketIdentity& identity) const {
    return tickets_.find(identity) != tickets_.end();
  }

  EarlyDataDecision evaluate(const EarlyDataRequest& request) {
    return evaluate(request.ticket_identity, request.obfuscated_ticket_age,
                    request.replay_id, request.now_ms);
  }

  EarlyDataDecision evaluate(const TicketIdentity& identity,
                             std::uint32_t obfuscated_ticket_age,
                             const ReplayId& replay_id,
                             std::uint64_t now_ms) {
    const auto found = tickets_.find(identity);
    if (found == tickets_.end()) {
      EarlyDataDecision decision;
      decision.rejection = EarlyDataRejection::UnknownTicket;
      return decision;
    }
    return register_.evaluate(found->second, obfuscated_ticket_age, replay_id,
                              now_ms);
  }

  EarlyDataStrikeRegister& strike_register() noexcept { return register_; }

  const EarlyDataStrikeRegister& strike_register() const noexcept {
    return register_;
  }

 private:
  std::unordered_map<TicketIdentity, TicketInfo, Array32Hash> tickets_;
  EarlyDataStrikeRegister register_;
};

}  // namespace tls13

#endif  // TLS13_EARLY_DATA_HPP
