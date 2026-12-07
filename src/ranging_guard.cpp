#include "uwb_sts/ranging_guard.h"

#include "uwb_sts/codec.h"
#include "uwb_sts/sts_sequence.h"

#include <cstdlib>
#include <utility>

namespace uwb_sts {

namespace {

std::int64_t abs64(std::int64_t value) {
    return value < 0 ? -value : value;
}

std::uint64_t frameFingerprint(const RangingFrameInput& frame) {
    constexpr std::uint64_t kFnvBasis = 0xcbf29ce484222325ULL;
    std::uint64_t hash = fnv1a64(reinterpret_cast<const std::uint8_t*>(frame.peer_id.data()),
                                 frame.peer_id.size(), kFnvBasis);
    hash = fnv1a64(frame.v_upper.data(), frame.v_upper.size(), hash);
    std::uint8_t counter_bytes[kStsVLowerBytes];
    beStore32(counter_bytes, frame.v_lower);
    hash = fnv1a64(counter_bytes, sizeof(counter_bytes), hash);
    const std::vector<std::uint8_t> config_bytes = frame.config.serialize();
    hash = fnv1a64(config_bytes.data(), config_bytes.size(), hash);
    if (!frame.sts_captured.empty()) {
        hash = fnv1a64(frame.sts_captured.data(), frame.sts_captured.size(), hash);
    }
    return hash;
}

RejectReason mapCounterStatus(CounterStatus status) {
    switch (status) {
        case CounterStatus::Ok: return RejectReason::None;
        case CounterStatus::DuplicateReplay: return RejectReason::ReplayFrame;
        case CounterStatus::NotMonotonic: return RejectReason::CounterNotMonotonic;
        case CounterStatus::LockExceeded: return RejectReason::CounterLockExceeded;
        case CounterStatus::BlockSpanOverflow: return RejectReason::CounterWrapOverflow;
    }
    return RejectReason::ConfigInvalid;
}

} // namespace

bool computeTofNs(const RangingTimestamps& timestamps, std::int64_t& tof_ns) {
    const std::int64_t t0 = timestamps.initiator_tx_ns;
    const std::int64_t t1 = timestamps.responder_rx_ns;
    const std::int64_t t2 = timestamps.responder_tx_ns;
    const std::int64_t t3 = timestamps.initiator_rx_ns;
    if (t1 < t0 || t2 < t1 || t3 < t2) {
        return false;
    }
    const std::int64_t round_trip = t3 - t0;
    const std::int64_t reply_turnaround = t2 - t1;
    if (round_trip < reply_turnaround) {
        return false;
    }
    tof_ns = (round_trip - reply_turnaround) / 2;
    return true;
}

RangingGuard::RangingGuard(TimingPolicy policy) : policy_(std::move(policy)) {}

const TimingPolicy& RangingGuard::policy() const noexcept { return policy_; }

void RangingGuard::setPolicy(TimingPolicy policy) { policy_ = std::move(policy); }

bool RangingGuard::registerPeer(const std::string& peer_id,
                               const Aes128Key& session_key,
                               const VUpper& v_upper,
                               std::uint32_t counter_ceiling) {
    auto result = peers_.emplace(peer_id,
                                 PeerState(peer_id, session_key, v_upper, counter_ceiling));
    return result.second;
}

bool RangingGuard::hasPeer(const std::string& peer_id) const {
    return peers_.find(peer_id) != peers_.end();
}

bool RangingGuard::unregisterPeer(const std::string& peer_id) {
    return peers_.erase(peer_id) > 0;
}

std::uint32_t RangingGuard::lastAcceptedCounter(const std::string& peer_id) const {
    auto it = peers_.find(peer_id);
    if (it == peers_.end()) {
        return 0;
    }
    return it->second.lastAcceptedCounter();
}

Verdict RangingGuard::verify(const RangingFrameInput& frame) {
    auto peer_it = peers_.find(frame.peer_id);
    if (peer_it == peers_.end()) {
        return Verdict::makeRejected(RejectReason::UnknownPeer,
                                  "no provisioned peer id: " + frame.peer_id);
    }
    PeerState& peer = peer_it->second;

    std::string config_error;
    if (!frame.config.isValid(&config_error)) {
        return Verdict::makeRejected(RejectReason::ConfigInvalid,
                                 "invalid STS frame config: " + config_error);
    }

    if (frame.config.mode == StsMode::Sp0 && policy_.reject_sp0) {
        return Verdict::makeRejected(
            RejectReason::Sp0Downgrade,
            "high-security policy rejects SP0 (no STS) frame downgrade");
    }
    if (static_cast<unsigned>(frame.config.mode) < static_cast<unsigned>(policy_.minimum_mode)) {
        return Verdict::makeRejected(RejectReason::ModePolicyRejected,
                                 "frame mode below policy minimum");
    }

    if (frame.v_upper != peer.vUpper()) {
        return Verdict::makeRejected(
            RejectReason::PrefixMismatch,
            "presented V_upper does not match the peer session prefix (cross-session mixing)");
    }

    if (policy_.enforce_freshness) {
        const std::int64_t age_ns = frame.arrival_ns - frame.frame_time_ns;
        if (age_ns < 0 || age_ns > policy_.frame_max_age_ns) {
            return Verdict::makeRejected(RejectReason::StaleFrame,
                                     "frame age outside freshness window");
        }
    }

    const std::size_t block_count = frame.config.totalStsBlocks();
    const CounterStatus counter_status = peer.checkCounter(frame.v_lower, block_count);
    if (counter_status != CounterStatus::Ok) {
        return Verdict::makeRejected(mapCounterStatus(counter_status),
                                 std::string("V_lower policy: ") +
                                     counterStatusName(counter_status));
    }

    const std::uint64_t fingerprint = frameFingerprint(frame);
    if (peer.fingerprintSeen(fingerprint)) {
        return Verdict::makeRejected(RejectReason::ReplayFrame,
                                 "duplicate ranging frame fingerprint");
    }

    const std::vector<std::uint8_t> expected_sts =
        buildFrameSts(peer.sessionKey(), peer.vUpper(), frame.v_lower, frame.config);
    if (policy_.enforce_sts && !verifyStsSequence(expected_sts, frame.sts_captured)) {
        return Verdict::makeRejected(RejectReason::StsMismatch,
                                 "STS sequence mismatch against AES-128-CTR expectation");
    }

    std::int64_t tof_ns = 0;
    if (!computeTofNs(frame.timestamps, tof_ns)) {
        return Verdict::makeRejected(RejectReason::TimingInvalid,
                                 "timestamp exchange ordering is invalid");
    }
    if (tof_ns < policy_.min_tof_ns || tof_ns > policy_.max_tof_ns) {
        return Verdict::makeRejected(RejectReason::TimingWindowExceeded,
                                 "ToF " + std::to_string(tof_ns) +
                                     " ns outside [" + std::to_string(policy_.min_tof_ns) + ", " +
                                     std::to_string(policy_.max_tof_ns) + "] ns");
    }
    if (frame.has_sts_correlation_tof &&
        abs64(frame.sts_correlation_tof_ns - tof_ns) > policy_.sts_twr_consistency_ns) {
        return Verdict::makeRejected(RejectReason::TimingConsistencyMismatch,
                                 "STS correlator ToF " +
                                     std::to_string(frame.sts_correlation_tof_ns) +
                                     " ns vs TWR ToF " + std::to_string(tof_ns) + " ns");
    }

    const PulseTimingObservation& pulse = frame.pulse;
    if (abs64(pulse.preamble_ed_residual_ns) > policy_.ed_lc_tolerance_ns ||
        abs64(pulse.preamble_lc_residual_ns) > policy_.ed_lc_tolerance_ns ||
        abs64(pulse.postamble_ed_residual_ns) > policy_.ed_lc_tolerance_ns ||
        abs64(pulse.postamble_lc_residual_ns) > policy_.ed_lc_tolerance_ns) {
        return Verdict::makeRejected(RejectReason::EdLcAnomaly,
                                 "pre/postamble ED/LC residual exceeds " +
                                     std::to_string(policy_.ed_lc_tolerance_ns) + " ns");
    }

    peer.commitCounter(frame.v_lower);
    peer.rememberFingerprint(fingerprint);
    return Verdict::makeAccepted(tof_ns, frame.v_lower);
}

} // namespace uwb_sts
