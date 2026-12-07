#pragma once

#include "uwb_sts/peer_state.h"
#include "uwb_sts/sts_config.h"
#include "uwb_sts/verdict.h"

#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

namespace uwb_sts {

// Tunable adjudication thresholds. All time values are nanoseconds on the
// gateway-normalized time base. Defaults are conservative; car-key deployments
// typically tighten max_tof_ns and the ED/LC tolerance.
struct TimingPolicy {
    bool enforce_sts = true;                  // verify the STS sequence
    bool reject_sp0 = true;                   // high-security: fail closed on SP0
    StsMode minimum_mode = StsMode::Sp1;       // lowest accepted frame mode
    bool enforce_freshness = true;
    std::int64_t frame_max_age_ns = 10'000'000'000LL; // 10 s
    std::int64_t min_tof_ns = 0;               // physical lower bound
    std::int64_t max_tof_ns = 1'000;           // ~300 m one-way ceiling
    std::int64_t sts_twr_consistency_ns = 8;   // STS correlator vs TWR window
    std::int64_t ed_lc_tolerance_ns = 16;      // |ED/LC residual| threshold
};

// Two-way ranging timestamp exchange (normalized nanoseconds):
//   t0 initiator TX of the ranging frame
//   t1 responder RX of the ranging frame
//   t2 responder TX of the response
//   t3 initiator RX of the response
struct RangingTimestamps {
    std::int64_t initiator_tx_ns = 0;
    std::int64_t responder_rx_ns = 0;
    std::int64_t responder_tx_ns = 0;
    std::int64_t initiator_rx_ns = 0;
};

// Symmetric TWR ToF estimate: tof = ((t3 - t0) - (t2 - t1)) / 2.
// Returns false when the exchange ordering is impossible.
bool computeTofNs(const RangingTimestamps& timestamps, std::int64_t& tof_ns);

// Measured edge residuals (measured - expected) in ns for the preamble and
// postamble pulse groups, covering early-detect (ED) and late-commit (LC).
struct PulseTimingObservation {
    std::int64_t preamble_ed_residual_ns = 0;
    std::int64_t preamble_lc_residual_ns = 0;
    std::int64_t postamble_ed_residual_ns = 0;
    std::int64_t postamble_lc_residual_ns = 0;
};

// Everything the gateway PHY/MAC glue hands to the adjudicator for one frame.
struct RangingFrameInput {
    std::string peer_id;
    StsFrameConfig config;
    VUpper v_upper{};
    std::uint32_t v_lower = 0;
    std::vector<std::uint8_t> sts_captured;

    std::int64_t frame_time_ns = 0;   // sender frame timestamp (normalized)
    std::int64_t arrival_ns = 0;       // gateway verification time

    RangingTimestamps timestamps;

    bool has_sts_correlation_tof = false;
    std::int64_t sts_correlation_tof_ns = 0; // STS first-path correlator ToF

    PulseTimingObservation pulse;
};

// Per-peer STS verification and anti-relay ranging adjudication.
// Not thread-safe; serialize calls per guard or share one guard per worker.
class RangingGuard {
public:
    explicit RangingGuard(TimingPolicy policy = {});

    const TimingPolicy& policy() const noexcept;
    void setPolicy(TimingPolicy policy);

    // Provision a trusted peer with its STS-128 session key, 96-bit V_upper
    // prefix and optional 32-bit V_lower upper lock. Returns false on duplicate.
    bool registerPeer(const std::string& peer_id,
                      const Aes128Key& session_key,
                      const VUpper& v_upper,
                      std::uint32_t counter_ceiling = std::numeric_limits<std::uint32_t>::max());
    bool hasPeer(const std::string& peer_id) const;
    bool unregisterPeer(const std::string& peer_id);
    std::uint32_t lastAcceptedCounter(const std::string& peer_id) const;

    // Run the full fail-closed verification pipeline and commit peer state only
    // when every check passes.
    Verdict verify(const RangingFrameInput& frame);

private:
    TimingPolicy policy_;
    std::unordered_map<std::string, PeerState> peers_;
};

} // namespace uwb_sts
