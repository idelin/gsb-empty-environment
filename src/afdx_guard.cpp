#include "afdx_guard/afdx_guard.hpp"

#include <algorithm>
#include <utility>

namespace afdx_guard {

namespace {

constexpr int64_t kNsPerMs = static_cast<int64_t>(kNanosecondsPerMillisecond);
constexpr int kHistoryBits = 64;

BagPolicy normalizedPolicy(BagPolicy policy) {
    if (policy.bag_ms == 0) {
        policy.bag_ms = kDefaultBagMs;
    }
    if (policy.burst_frames == 0) {
        policy.burst_frames = 1;
    }
    if (policy.burst_frames > kMaxBurstFrames) {
        policy.burst_frames = kMaxBurstFrames;
    }
    return policy;
}

uint8_t normalizedWindow(uint8_t window) {
    if (window == 0) {
        return kDefaultReorderWindow;
    }
    return std::min<uint8_t>(window, kMaxReorderWindow);
}

} // namespace

// ---------------------------------------------------------------------------
// String helpers
// ---------------------------------------------------------------------------

const char* toString(Network network) {
    switch (network) {
        case Network::A: return "A";
        case Network::B: return "B";
    }
    return "?";
}

const char* toString(Disposition disposition) {
    switch (disposition) {
        case Disposition::Deliver:          return "Deliver";
        case Disposition::DeliverReordered: return "DeliverReordered";
        case Disposition::SuppressDuplicate: return "SuppressDuplicate";
        case Disposition::Drop:             return "Drop";
    }
    return "Unknown";
}

const char* toString(Reason reason) {
    switch (reason) {
        case Reason::Ok:                 return "Ok";
        case Reason::InvalidFrame:       return "InvalidFrame";
        case Reason::VlNotConfigured:    return "VlNotConfigured";
        case Reason::PortMismatch:       return "PortMismatch";
        case Reason::BagExceeded:        return "BagExceeded";
        case Reason::SequenceWindow:     return "SequenceWindow";
        case Reason::DuplicateRedundant: return "DuplicateRedundant";
        case Reason::DuplicateRetransmit: return "DuplicateRetransmit";
        case Reason::SequenceReset:      return "SequenceReset";
    }
    return "Unknown";
}

const char* toString(SequenceOutcome outcome) {
    switch (outcome) {
        case SequenceOutcome::FirstSeen:          return "FirstSeen";
        case SequenceOutcome::InOrder:            return "InOrder";
        case SequenceOutcome::Reordered:          return "Reordered";
        case SequenceOutcome::DuplicateRedundant: return "DuplicateRedundant";
        case SequenceOutcome::DuplicateRetransmit: return "DuplicateRetransmit";
        case SequenceOutcome::Reset:              return "Reset";
        case SequenceOutcome::WindowViolation:    return "WindowViolation";
    }
    return "Unknown";
}

// ---------------------------------------------------------------------------
// AFDX destination MAC / VL id
// ---------------------------------------------------------------------------

bool isValidAfdxDestinationMac(const uint8_t dst_mac[6],
                               const MacAddressLayout& layout) {
    if (dst_mac == nullptr) {
        return false;
    }
    // Group bit (LSB of octet 0) and locally-administered bit must be set.
    if ((dst_mac[0] & 0x03U) != 0x03U) {
        return false;
    }
    for (std::size_t i = 0; i < layout.constant_prefix.size(); ++i) {
        if (dst_mac[i] != layout.constant_prefix[i]) {
            return false;
        }
    }
    return true;
}

bool extractVlIdFromDestinationMac(const uint8_t dst_mac[6], uint16_t& vl_id,
                                  const MacAddressLayout& layout) {
    if (!isValidAfdxDestinationMac(dst_mac, layout)) {
        return false;
    }
    vl_id = static_cast<uint16_t>(
        (static_cast<uint16_t>(dst_mac[4]) << 8) |
        static_cast<uint16_t>(dst_mac[5]));
    return true;
}

void buildDestinationMac(uint16_t vl_id, uint8_t dst_mac[6],
                        const MacAddressLayout& layout) {
    if (dst_mac == nullptr) {
        return;
    }
    for (std::size_t i = 0; i < layout.constant_prefix.size(); ++i) {
        dst_mac[i] = layout.constant_prefix[i];
    }
    dst_mac[4] = static_cast<uint8_t>(vl_id >> 8);
    dst_mac[5] = static_cast<uint8_t>(vl_id & 0x00FFU);
}

// ---------------------------------------------------------------------------
// Whitelist
// ---------------------------------------------------------------------------

Whitelist::Whitelist(std::vector<PortBinding> bindings)
    : bindings_(std::move(bindings)) {}

const PortBinding* Whitelist::find(uint16_t vl_id) const {
    for (const PortBinding& binding : bindings_) {
        if (binding.vl_id == vl_id) {
            return &binding;
        }
    }
    return nullptr;
}

bool Whitelist::addBinding(uint16_t vl_id, uint16_t dst_port) {
    if (const PortBinding* existing = find(vl_id)) {
        return existing->dst_port == dst_port;
    }
    bindings_.push_back(PortBinding{vl_id, dst_port});
    return true;
}

void Whitelist::setBinding(uint16_t vl_id, uint16_t dst_port) {
    for (PortBinding& binding : bindings_) {
        if (binding.vl_id == vl_id) {
            binding.dst_port = dst_port;
            return;
        }
    }
    bindings_.push_back(PortBinding{vl_id, dst_port});
}

bool Whitelist::removeVl(uint16_t vl_id) {
    const auto it = std::find_if(bindings_.begin(), bindings_.end(),
                                 [vl_id](const PortBinding& binding) {
                                     return binding.vl_id == vl_id;
                                 });
    if (it == bindings_.end()) {
        return false;
    }
    bindings_.erase(it);
    return true;
}

void Whitelist::clear() {
    bindings_.clear();
}

Reason Whitelist::check(uint16_t vl_id, uint16_t dst_port) const {
    const PortBinding* binding = find(vl_id);
    if (binding == nullptr) {
        return Reason::VlNotConfigured;
    }
    return binding->dst_port == dst_port ? Reason::Ok : Reason::PortMismatch;
}

bool Whitelist::hasVl(uint16_t vl_id) const {
    return find(vl_id) != nullptr;
}

bool Whitelist::portForVl(uint16_t vl_id, uint16_t& dst_port) const {
    const PortBinding* binding = find(vl_id);
    if (binding == nullptr) {
        return false;
    }
    dst_port = binding->dst_port;
    return true;
}

// ---------------------------------------------------------------------------
// BAG policer
// ---------------------------------------------------------------------------

BagPolicer::BagPolicer(BagPolicy policy) : policy_(normalizedPolicy(policy)) {
    bag_interval_ns_ = static_cast<int64_t>(policy_.bag_ms) * kNsPerMs;
    capacity_ns_ = bag_interval_ns_ * static_cast<int64_t>(policy_.burst_frames);
    // Cold start: full burst credit so a legitimate initial burst is allowed.
    balance_ns_ = capacity_ns_;
}

bool BagPolicer::allow(int64_t timestamp_ns) {
    if (timestamp_ns < 0) {
        return false;
    }

    if (!started_) {
        started_ = true;
        last_refill_ns_ = timestamp_ns;
    } else {
        const int64_t elapsed_ns = timestamp_ns - last_refill_ns_;
        if (elapsed_ns > 0) {
            // Saturating refill: avoid signed overflow on extreme timestamps.
            if (balance_ns_ >= capacity_ns_) {
                balance_ns_ = capacity_ns_;
            } else {
                const int64_t room_ns = capacity_ns_ - balance_ns_;
                balance_ns_ = (elapsed_ns >= room_ns)
                                  ? capacity_ns_
                                  : balance_ns_ + elapsed_ns;
            }
            last_refill_ns_ = timestamp_ns;
        }
        // A zero/negative delta means an unchanged or non-monotonic clock;
        // no refill is applied.
    }

    if (balance_ns_ >= bag_interval_ns_) {
        balance_ns_ -= bag_interval_ns_;
        return true;
    }
    return false;
}

void BagPolicer::reset() {
    *this = BagPolicer(policy_);
}

double BagPolicer::creditRatio() const {
    if (capacity_ns_ <= 0) {
        return 0.0;
    }
    return static_cast<double>(balance_ns_) / static_cast<double>(capacity_ns_);
}

// ---------------------------------------------------------------------------
// BAG registry
// ---------------------------------------------------------------------------

BagRegistry::BagRegistry(BagPolicy default_policy)
    : default_policy_(normalizedPolicy(default_policy)) {}

void BagRegistry::setDefaultPolicy(BagPolicy policy) {
    default_policy_ = normalizedPolicy(policy);
}

void BagRegistry::setPolicy(uint16_t vl_id, BagPolicy policy) {
    const BagPolicy normalized = normalizedPolicy(policy);
    for (PolicyEntry& entry : policy_overrides_) {
        if (entry.vl_id == vl_id) {
            entry.policy = normalized;
            return;
        }
    }
    policy_overrides_.push_back(PolicyEntry{vl_id, normalized});
}

BagPolicy BagRegistry::policyFor(uint16_t vl_id) const {
    for (const PolicyEntry& entry : policy_overrides_) {
        if (entry.vl_id == vl_id) {
            return entry.policy;
        }
    }
    return default_policy_;
}

BagPolicer& BagRegistry::policerFor(const Frame& frame) {
    for (PolicerEntry& entry : policers_) {
        if (entry.vl_id == frame.vl_id && entry.network == frame.network) {
            return entry.policer;
        }
    }
    policers_.push_back(PolicerEntry{
        frame.vl_id, frame.network, BagPolicer(policyFor(frame.vl_id))});
    return policers_.back().policer;
}

bool BagRegistry::allow(const Frame& frame) {
    return policerFor(frame).allow(frame.timestamp_ns);
}

void BagRegistry::resetVl(uint16_t vl_id) {
    policers_.erase(std::remove_if(policers_.begin(), policers_.end(),
                                   [vl_id](const PolicerEntry& entry) {
                                       return entry.vl_id == vl_id;
                                   }),
                    policers_.end());
}

void BagRegistry::resetAll() {
    policers_.clear();
}

// ---------------------------------------------------------------------------
// Per-VL sequence tracker
// ---------------------------------------------------------------------------

VlSequenceTracker::VlSequenceTracker(SequenceConfig config)
    : window_(normalizedWindow(config.reorder_window)) {}

void VlSequenceTracker::setReorderWindow(uint8_t window) {
    window_ = normalizedWindow(window);
}

void VlSequenceTracker::reset() {
    started_ = false;
    high_sn_ = kSequenceFirst;
    seen_any_ = 0;
    seen_on_a_ = 0;
    seen_on_b_ = 0;
}

SequenceResult VlSequenceTracker::observe(Network network, uint8_t sequence) {
    SequenceResult result;
    result.highest_sn = high_sn_;

    // SN == 0 is the ARINC 664 reset/restart marker: re-baseline the epoch.
    if (sequence == kSequenceReset && started_ && high_sn_ != kSequenceReset) {
        reset();
        started_ = true;
        high_sn_ = kSequenceReset;
        seen_any_ = 1ULL;
        if (network == Network::A) {
            seen_on_a_ = 1ULL;
        } else {
            seen_on_b_ = 1ULL;
        }
        result.outcome = SequenceOutcome::Reset;
        result.reason = Reason::SequenceReset;
        result.reset_epoch = true;
        result.highest_sn = kSequenceReset;
        return result;
    }

    if (!started_) {
        started_ = true;
        high_sn_ = sequence;
        seen_any_ = 1ULL;
        if (network == Network::A) {
            seen_on_a_ = 1ULL;
        } else {
            seen_on_b_ = 1ULL;
        }
        result.outcome = SequenceOutcome::FirstSeen;
        result.reason = Reason::Ok;
        result.highest_sn = sequence;
        return result;
    }

    // Modulo-256 forward/backward distances from the high-water mark.
    const int forward = static_cast<int>(static_cast<uint8_t>(sequence - high_sn_));
    const int backward = static_cast<int>(static_cast<uint8_t>(high_sn_ - sequence));

    uint64_t* own_mask = (network == Network::A) ? &seen_on_a_ : &seen_on_b_;

    // Duplicate lookup in the recent-history bitmap (bit d == SN(high - d)).
    int duplicate_offset = -1;
    if (forward == 0) {
        duplicate_offset = 0;
    } else if (backward < kHistoryBits &&
               ((seen_any_ >> backward) & 1ULL) != 0) {
        duplicate_offset = backward;
    }

    if (duplicate_offset >= 0) {
        const uint64_t bit = 1ULL << duplicate_offset;
        const bool already_on_this_network = ((*own_mask) & bit) != 0;
        *own_mask |= bit;
        if (already_on_this_network) {
            result.outcome = SequenceOutcome::DuplicateRetransmit;
            result.reason = Reason::DuplicateRetransmit;
        } else {
            result.outcome = SequenceOutcome::DuplicateRedundant;
            result.reason = Reason::DuplicateRedundant;
        }
        result.highest_sn = high_sn_;
        return result;
    }

    // New SN ahead of the watermark inside the reorder window: advance it
    // and slide the history bitmap so bit d keeps its meaning.
    if (forward >= 1 && forward <= static_cast<int>(window_)) {
        seen_any_ = (seen_any_ << forward) | 1ULL;
        seen_on_a_ <<= forward;
        seen_on_b_ <<= forward;
        if (network == Network::A) {
            seen_on_a_ |= 1ULL;
        } else {
            seen_on_b_ |= 1ULL;
        }
        high_sn_ = sequence;
        result.highest_sn = sequence;
        result.outcome = (forward == 1) ? SequenceOutcome::InOrder
                                        : SequenceOutcome::Reordered;
        result.reason = Reason::Ok;
        return result;
    }

    // Missing SN arriving late, still within the window behind the watermark.
    if (backward >= 1 && backward <= static_cast<int>(window_)) {
        const uint64_t bit = 1ULL << backward;
        seen_any_ |= bit;
        *own_mask |= bit;
        result.highest_sn = high_sn_;
        result.outcome = SequenceOutcome::Reordered;
        result.reason = Reason::Ok;
        return result;
    }

    result.outcome = SequenceOutcome::WindowViolation;
    result.reason = Reason::SequenceWindow;
    result.highest_sn = high_sn_;
    return result;
}

// ---------------------------------------------------------------------------
// Sequence registry
// ---------------------------------------------------------------------------

SequenceRegistry::SequenceRegistry(SequenceConfig config)
    : default_config_(config) {
    default_config_.reorder_window = normalizedWindow(config.reorder_window);
}

VlSequenceTracker& SequenceRegistry::trackerFor(uint16_t vl_id) {
    for (State& state : states_) {
        if (state.vl_id == vl_id) {
            return state.tracker;
        }
    }
    states_.push_back(State{vl_id, VlSequenceTracker(default_config_)});
    return states_.back().tracker;
}

SequenceResult SequenceRegistry::observe(const Frame& frame) {
    return trackerFor(frame.vl_id).observe(frame.network, frame.sequence);
}

void SequenceRegistry::setReorderWindow(uint8_t window) {
    default_config_.reorder_window = normalizedWindow(window);
    for (State& state : states_) {
        state.tracker.setReorderWindow(window);
    }
}

void SequenceRegistry::resetVl(uint16_t vl_id) {
    for (State& state : states_) {
        if (state.vl_id == vl_id) {
            state.tracker.reset();
            return;
        }
    }
}

void SequenceRegistry::resetAll() {
    for (State& state : states_) {
        state.tracker.reset();
    }
}

// ---------------------------------------------------------------------------
// Statistics
// ---------------------------------------------------------------------------

void Statistics::reset() {
    *this = Statistics{};
}

// ---------------------------------------------------------------------------
// Aggregate gate
// ---------------------------------------------------------------------------

VlSecurityGate::VlSecurityGate(GateConfig config)
    : config_(config),
      bag_(config.default_bag),
      sequence_(config.sequence) {}

void VlSecurityGate::addBinding(uint16_t vl_id, uint16_t dst_port) {
    whitelist_.addBinding(vl_id, dst_port);
}

void VlSecurityGate::setBinding(uint16_t vl_id, uint16_t dst_port) {
    whitelist_.setBinding(vl_id, dst_port);
}

void VlSecurityGate::setBagPolicy(uint16_t vl_id, BagPolicy policy) {
    bag_.setPolicy(vl_id, policy);
}

void VlSecurityGate::setSequenceWindow(uint8_t window) {
    config_.sequence.reorder_window = normalizedWindow(window);
    sequence_.setReorderWindow(window);
}

Reason VlSecurityGate::checkWhitelist(const Frame& frame) const {
    return whitelist_.check(frame.vl_id, frame.dst_port);
}

bool VlSecurityGate::checkBag(const Frame& frame) {
    return bag_.allow(frame);
}

SequenceResult VlSecurityGate::checkSequence(const Frame& frame) {
    return sequence_.observe(frame);
}

void VlSecurityGate::resetStatistics() {
    stats_.reset();
}

void VlSecurityGate::resetRuntime() {
    bag_.resetAll();
    sequence_.resetAll();
}

Verdict VlSecurityGate::inspect(const Frame& frame) {
    ++stats_.total;

    Verdict verdict;

    if (frame.timestamp_ns < 0 ||
        static_cast<uint8_t>(frame.network) > static_cast<uint8_t>(Network::B)) {
        ++stats_.rejected_invalid;
        verdict.disposition = Disposition::Drop;
        verdict.reason = Reason::InvalidFrame;
        verdict.message = "invalid frame descriptor (bad network id or timestamp)";
        return verdict;
    }

    const Reason whitelist_reason =
        whitelist_.check(frame.vl_id, frame.dst_port);
    if (whitelist_reason != Reason::Ok) {
        ++stats_.rejected_whitelist;
        verdict.disposition = Disposition::Drop;
        verdict.reason = whitelist_reason;
        verdict.message = (whitelist_reason == Reason::VlNotConfigured)
                              ? "VL id is not present in the VL/port whitelist"
                              : "VL id is bound to a different destination port";
        return verdict;
    }

    if (!bag_.allow(frame)) {
        ++stats_.rejected_bag;
        verdict.disposition = Disposition::Drop;
        verdict.reason = Reason::BagExceeded;
        verdict.message = "BAG policing rejected an over-burst frame";
        return verdict;
    }

    const SequenceResult sequence_result = sequence_.observe(frame);
    switch (sequence_result.outcome) {
        case SequenceOutcome::WindowViolation:
            ++stats_.rejected_sequence;
            verdict.disposition = Disposition::Drop;
            verdict.reason = Reason::SequenceWindow;
            verdict.message = "sequence number outside the reorder window";
            return verdict;

        case SequenceOutcome::DuplicateRedundant:
            ++stats_.duplicate_redundant;
            verdict.disposition = Disposition::SuppressDuplicate;
            verdict.reason = Reason::DuplicateRedundant;
            verdict.message = "redundant A/B copy with a known sequence; suppressed";
            return verdict;

        case SequenceOutcome::DuplicateRetransmit:
            ++stats_.duplicate_retransmit;
            verdict.disposition = Disposition::SuppressDuplicate;
            verdict.reason = Reason::DuplicateRetransmit;
            verdict.message = "repeated sequence on the same network; suppressed";
            return verdict;

        case SequenceOutcome::Reset:
            ++stats_.reset_epochs;
            ++stats_.delivered;
            verdict.disposition = Disposition::Deliver;
            verdict.reason = Reason::SequenceReset;
            verdict.sequence_reset = true;
            verdict.message = "sequence 0 reset marker; new sequence epoch";
            return verdict;

        case SequenceOutcome::Reordered:
            ++stats_.reordered;
            ++stats_.delivered;
            verdict.disposition = Disposition::DeliverReordered;
            verdict.reason = Reason::Ok;
            verdict.reordered = true;
            verdict.message = "sequence inside reorder window; delivered";
            return verdict;

        case SequenceOutcome::FirstSeen:
        case SequenceOutcome::InOrder:
        default:
            ++stats_.delivered;
            verdict.disposition = Disposition::Deliver;
            verdict.reason = Reason::Ok;
            verdict.message = "frame accepted";
            return verdict;
    }
}

} // namespace afdx_guard
