#include "mvcc/xid.hpp"

#include <stdexcept>
#include <utility>

namespace mvcc {

XidAllocator::XidAllocator(Xid initial_next_xid,
                           Xid initial_relfrozen_xid)
    : next_xid_(normalize_allocation_candidate(initial_next_xid)),
      relfrozen_xid_(initial_relfrozen_xid) {
  if (relfrozen_xid_ == InvalidXid) {
    throw std::invalid_argument("relfrozenxid must not be InvalidXid");
  }
}

Xid XidAllocator::peek_next_xid() const noexcept { return next_xid_; }

Xid XidAllocator::relfrozen_xid() const noexcept { return relfrozen_xid_; }

std::uint64_t XidAllocator::allocated_count() const noexcept {
  return allocated_count_;
}

std::uint32_t XidAllocator::current_unfrozen_age() const noexcept {
  return xid_forward_distance(relfrozen_xid_, next_xid_);
}

WrapRiskLevel XidAllocator::current_wrap_risk() const noexcept {
  return xid_wrap_risk(current_unfrozen_age());
}

void XidAllocator::set_hard_age_limit(std::uint32_t limit) noexcept {
  hard_age_limit_ = limit;
}

std::uint32_t XidAllocator::hard_age_limit() const noexcept {
  return hard_age_limit_;
}

void XidAllocator::set_wrap_guard_enabled(bool enabled) noexcept {
  wrap_guard_enabled_ = enabled;
}

bool XidAllocator::wrap_guard_enabled() const noexcept {
  return wrap_guard_enabled_;
}

void XidAllocator::set_next_xid(Xid next_xid) noexcept {
  next_xid_ = normalize_allocation_candidate(next_xid);
}

void XidAllocator::set_relfrozen_xid(Xid relfrozen_xid) {
  if (relfrozen_xid == InvalidXid) {
    throw std::invalid_argument("relfrozenxid must not be InvalidXid");
  }
  relfrozen_xid_ = relfrozen_xid;
}

void XidAllocator::advance_relfrozen_xid(Xid watermark) {
  if (watermark == InvalidXid) {
    throw std::invalid_argument("freeze watermark must not be InvalidXid");
  }
  const std::uint32_t distance =
      xid_forward_distance(relfrozen_xid_, watermark);
  if (distance > kXidRedLineAge) {
    throw XidWrapError(relfrozen_xid_, watermark, distance, kXidRedLineAge);
  }
  relfrozen_xid_ = watermark;
}

XidAllocationOutcome XidAllocator::try_allocate() noexcept {
  const std::uint32_t age = current_unfrozen_age();
  if (wrap_guard_enabled_ && age >= hard_age_limit_) {
    return XidAllocationOutcome{next_xid_, age,
                                XidAllocationError::WrapGuard};
  }

  const Xid allocated = next_xid_;
  next_xid_ = advance_allocation_xid(allocated);
  ++allocated_count_;
  return XidAllocationOutcome{allocated, age, XidAllocationError::None};
}

Xid XidAllocator::allocate() {
  const XidAllocationOutcome outcome = try_allocate();
  if (outcome.error == XidAllocationError::WrapGuard) {
    throw XidWrapError(relfrozen_xid_, outcome.xid, outcome.age,
                       hard_age_limit_);
  }
  return outcome.xid;
}

}  // namespace mvcc
