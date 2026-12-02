#pragma once

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>

namespace mvcc {

using Xid = std::uint32_t;
using CommandId = std::uint32_t;

inline constexpr Xid InvalidXid = 0;
inline constexpr Xid BootstrapXid = 1;
inline constexpr Xid FrozenXid = 2;
inline constexpr Xid FirstNormalXid = 3;
inline constexpr Xid MaxXid = std::numeric_limits<Xid>::max();
inline constexpr std::uint64_t XidModulus = std::uint64_t{1} << 32;

// The signed 32-bit MVCC horizon.  Ages at or above this value make the
// half-ring modular comparison ambiguous and are treated as a wraparound
// safety failure.
inline constexpr std::uint32_t kXidRedLineAge =
    (std::uint32_t{1} << 31) - std::uint32_t{1};
inline constexpr std::uint32_t kXidWarningMargin = std::uint32_t{1'000'000};

constexpr bool is_special_xid(Xid xid) noexcept {
  return xid <= FrozenXid;
}

constexpr bool is_normal_xid(Xid xid) noexcept {
  return xid >= FirstNormalXid;
}

constexpr bool is_valid_xid(Xid xid) noexcept {
  return xid != InvalidXid;
}

// Returns (to - from) mod 2^32.  This is the forward distance on the
// raw 32-bit modular ring.
constexpr std::uint32_t xid_forward_distance(Xid from, Xid to) noexcept {
  const std::uint64_t difference =
      static_cast<std::uint64_t>(to) - static_cast<std::uint64_t>(from);
  return static_cast<Xid>(difference & static_cast<std::uint64_t>(MaxXid));
}

// Strict modular ordering.  For two XIDs within one half-ring horizon,
// xid_precedes(a, b) means that a is in the past relative to b after the
// appropriate 2^32 wrap.  The implementation inspects the signed bit pattern
// without invoking implementation-defined signed conversion.
constexpr int xid_compare_modular(Xid lhs, Xid rhs) noexcept {
  if (lhs == rhs) {
    return 0;
  }
  const Xid wrapped_difference = static_cast<Xid>(lhs - rhs);
  return (wrapped_difference & UINT32_C(0x80000000)) != 0 ? -1 : 1;
}

constexpr bool xid_precedes(Xid lhs, Xid rhs) noexcept {
  return xid_compare_modular(lhs, rhs) < 0;
}

constexpr bool xid_follows(Xid lhs, Xid rhs) noexcept {
  return xid_compare_modular(lhs, rhs) > 0;
}

// Advance an allocation candidate, skipping Invalid/Bootstrap/Frozen.
// MaxXid advances through the raw modulo boundary to FirstNormalXid.
constexpr Xid advance_allocation_xid(Xid xid) noexcept {
  const std::uint64_t next = static_cast<std::uint64_t>(xid) + 1U;
  Xid result = static_cast<Xid>(next & static_cast<std::uint64_t>(MaxXid));
  if (result < FirstNormalXid) {
    result = FirstNormalXid;
  }
  return result;
}

constexpr Xid normalize_allocation_candidate(Xid xid) noexcept {
  return xid < FirstNormalXid ? FirstNormalXid : xid;
}

enum class WrapRiskLevel : std::uint8_t {
  Safe,
  Warning,
  Critical,
};

constexpr WrapRiskLevel xid_wrap_risk(
    std::uint32_t age,
    std::uint32_t warning_margin = kXidWarningMargin) noexcept {
  if (age >= kXidRedLineAge) {
    return WrapRiskLevel::Critical;
  }
  if (warning_margin >= kXidRedLineAge) {
    return WrapRiskLevel::Warning;
  }
  return age >= kXidRedLineAge - warning_margin
             ? WrapRiskLevel::Warning
             : WrapRiskLevel::Safe;
}

class XidWrapError : public std::runtime_error {
 public:
  XidWrapError(Xid relfrozen_xid, Xid candidate_xid, std::uint32_t age,
               std::uint32_t limit)
      : std::runtime_error(message(relfrozen_xid, candidate_xid, age, limit)),
        relfrozen_xid_(relfrozen_xid),
        candidate_xid_(candidate_xid),
        age_(age),
        limit_(limit) {}

  Xid relfrozen_xid() const noexcept { return relfrozen_xid_; }
  Xid candidate_xid() const noexcept { return candidate_xid_; }
  std::uint32_t age() const noexcept { return age_; }
  std::uint32_t limit() const noexcept { return limit_; }

 private:
  static std::string message(Xid relfrozen, Xid candidate,
                             std::uint32_t age, std::uint32_t limit) {
    return "XID wraparound guard rejected allocation: relfrozenxid=" +
           std::to_string(relfrozen) + ", candidate=" +
           std::to_string(candidate) + ", age=" + std::to_string(age) +
           ", limit=" + std::to_string(limit);
  }

  Xid relfrozen_xid_;
  Xid candidate_xid_;
  std::uint32_t age_;
  std::uint32_t limit_;
};

enum class XidAllocationError : std::uint8_t {
  None,
  WrapGuard,
};

struct XidAllocationOutcome {
  Xid xid = InvalidXid;
  std::uint32_t age = 0;
  XidAllocationError error = XidAllocationError::None;
};

// Allocates normal XIDs in the cyclic sequence 3..2^32-1, then 3.
// relfrozen_xid is the watermark used for the unfrozen-age safety check.
class XidAllocator {
 public:
  explicit XidAllocator(Xid initial_next_xid = FirstNormalXid,
                         Xid initial_relfrozen_xid = FrozenXid);

  Xid peek_next_xid() const noexcept;
  Xid relfrozen_xid() const noexcept;
  std::uint64_t allocated_count() const noexcept;
  std::uint32_t current_unfrozen_age() const noexcept;
  WrapRiskLevel current_wrap_risk() const noexcept;

  void set_hard_age_limit(std::uint32_t limit) noexcept;
  std::uint32_t hard_age_limit() const noexcept;
  void set_wrap_guard_enabled(bool enabled) noexcept;
  bool wrap_guard_enabled() const noexcept;
  void set_next_xid(Xid next_xid) noexcept;
  void set_relfrozen_xid(Xid relfrozen_xid);
  void advance_relfrozen_xid(Xid watermark);

  XidAllocationOutcome try_allocate() noexcept;
  Xid allocate();

 private:
  Xid next_xid_;
  Xid relfrozen_xid_;
  std::uint32_t hard_age_limit_ = kXidRedLineAge;
  bool wrap_guard_enabled_ = true;
  std::uint64_t allocated_count_ = 0;
};

}  // namespace mvcc
