#include "nas5g/count_tracker.hpp"

namespace nas5g {

const char* countStatusName(CountStatus status) {
  switch (status) {
    case CountStatus::Initial:
      return "Initial";
    case CountStatus::Fresh:
      return "Fresh";
    case CountStatus::InitialMismatch:
      return "InitialMismatch";
    case CountStatus::Duplicate:
      return "Duplicate";
    case CountStatus::ReplayOld:
      return "ReplayOld";
    case CountStatus::WrapOverflow:
      return "WrapOverflow";
  }
  return "Unknown";
}

NasCountTracker::NasCountTracker(bool allowWrap, uint32_t maxForwardDistance)
    : allow_wrap_(allowWrap), max_forward_distance_(maxForwardDistance) {}

void NasCountTracker::reset(uint32_t firstCount) {
  first_count_ = firstCount;
  last_accepted_ = firstCount;
  committed_ = false;
  accepted_count_ = 0;
  wrap_events_ = 0;
}

void NasCountTracker::configure(bool allowWrap, uint32_t maxForwardDistance) {
  allow_wrap_ = allowWrap;
  max_forward_distance_ = maxForwardDistance;
}

CountStatus NasCountTracker::inspect(uint32_t count) const {
  if (!committed_) {
    return count == first_count_ ? CountStatus::Initial
                                 : CountStatus::InitialMismatch;
  }

  // Modular forward distance from the high-water mark. A small distance means
  // the count is ahead in the 32-bit sequence space (including a wrap); a
  // distance in the upper half of the space means the count is actually old.
  uint32_t forwardDistance = count - last_accepted_;
  if (forwardDistance == 0) {
    return CountStatus::Duplicate;
  }
  if (forwardDistance > max_forward_distance_) {
    return CountStatus::ReplayOld;
  }

  bool crossedWrapBoundary = count < last_accepted_;
  if (crossedWrapBoundary && !allow_wrap_) {
    return CountStatus::WrapOverflow;
  }
  return CountStatus::Fresh;
}

void NasCountTracker::commit(uint32_t count) {
  if (committed_ && count < last_accepted_) {
    ++wrap_events_;
  }
  last_accepted_ = count;
  committed_ = true;
  ++accepted_count_;
}

}  // namespace nas5g
