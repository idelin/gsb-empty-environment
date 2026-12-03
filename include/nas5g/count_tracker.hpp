#pragma once

#include "nas5g/types.hpp"

#include <cstdint>

namespace nas5g {

// Classification of a received 32-bit NAS COUNT relative to the last
// accepted COUNT of one direction (uplink or downlink).
enum class CountStatus {
  Initial,         // first message of a freshly installed context
  Fresh,           // strictly ahead in the 32-bit sequence space
  InitialMismatch, // first COUNT differs from the context baseline
  Duplicate,       // exactly the last accepted COUNT (retransmission/replay)
  ReplayOld,       // behind the high-water mark or outside the forward gap
  WrapOverflow,    // COUNT crossed 0xFFFFFFFF -> 0 with wrap policy denied
};

const char* countStatusName(CountStatus status);

// Per-direction NAS COUNT tracker.
//
// The NAS COUNT is a 32-bit counter (TS 24.501 clause 4.4.3). A new 5GS NAS
// security context resets the uplink and downlink counters to their baseline
// (normally 0). Every accepted protected message advances the counter.
// Duplicate and stale values are rejected for replay protection; a numerical
// wrap from 0xFFFFFFFF to 0 is reported as WrapOverflow and, unless the
// policy explicitly permits wrap, must be resolved by re-establishing the
// security context (new Security Mode Command / new keys).
class NasCountTracker {
public:
  NasCountTracker() = default;
  NasCountTracker(bool allowWrap, uint32_t maxForwardDistance);

  // Resets the tracker for a newly established context. `firstCount` is the
  // COUNT expected on the first protected message of the context (0 in the
  // normal case).
  void reset(uint32_t firstCount = 0);
  void configure(bool allowWrap, uint32_t maxForwardDistance);

  // Pure classification; does not mutate state. Callers run MAC verification
  // first and then `commit()` only after the message is fully accepted.
  CountStatus inspect(uint32_t count) const;

  // Advances the high-water mark after a successful integrity check.
  void commit(uint32_t count);

  bool hasAccepted() const { return committed_; }
  uint32_t firstCount() const { return first_count_; }
  uint32_t lastAccepted() const { return last_accepted_; }
  uint64_t acceptedMessages() const { return accepted_count_; }
  uint32_t wrapEvents() const { return wrap_events_; }
  bool allowWrap() const { return allow_wrap_; }

  // True when the counter is within `threshold` of the 32-bit limit; the AMF
  // may use this as a proactive re-keying trigger.
  static bool isNearOverflow(uint32_t count,
                             uint32_t threshold = 0xFFFFFF00u) {
    return count >= threshold;
  }

private:
  bool allow_wrap_ = false;
  uint32_t max_forward_distance_ = 0x7FFFFFFFu;
  uint32_t first_count_ = 0;
  uint32_t last_accepted_ = 0;
  bool committed_ = false;
  uint64_t accepted_count_ = 0;
  uint32_t wrap_events_ = 0;
};

}  // namespace nas5g
