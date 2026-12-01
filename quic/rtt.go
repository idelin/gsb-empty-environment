package quic

import "prescreen.local/ps-b942e73690/clock"

// RFC 9002 Section 6.2.1 recommended default for kInitialRtt when no RTT
// sample is available yet.
const defaultInitialRTT = clock.Duration(333 * 1_000_000) // 333 ms

// RTTStats implements the RTT estimator of RFC 9002 Section 5.3.
//
// All durations are nanoseconds on the injected clock's timeline, so the
// estimator is fully deterministic and never reads the wall clock.
type RTTStats struct {
	latest   clock.Duration
	min      clock.Duration
	smoothed clock.Duration
	rttvar   clock.Duration
	// minRTTTimestamp is the time at which min was last (re)established.
	minRTTTimestamp clock.Time
	// handshakeConfirmed gates ack_delay handling per Section 5.3.1.
	handshakeConfirmed bool
	// maxAckDelay is the peer's max_ack_delay transport parameter.
	maxAckDelay clock.Duration
}

// NewRTTStats builds an estimator using the RFC default initial RTT.
func NewRTTStats() *RTTStats {
	return NewRTTStatsWithInitial(defaultInitialRTT)
}

// NewRTTStatsWithInitial allows tests (and stacks with a remembered RTT) to
// seed the estimator.
func NewRTTStatsWithInitial(initial clock.Duration) *RTTStats {
	if initial <= 0 {
		initial = defaultInitialRTT
	}
	return &RTTStats{
		min:      initial,
		smoothed: initial,
		rttvar:   initial / 2,
	}
}

// SetMaxAckDelay configures the peer's max_ack_delay (microseconds in the
// transport parameter, converted by the caller).
func (r *RTTStats) SetMaxAckDelay(d clock.Duration) { r.maxAckDelay = d }

// SetHandshakeConfirmed implements the RFC 9002 "handshake confirmed" event:
// ack_delay becomes eligible for use and the min_rtt filter is reset so that
// samples taken during the handshake cannot poison it.
func (r *RTTStats) SetHandshakeConfirmed(now clock.Time) {
	if r.handshakeConfirmed {
		return
	}
	r.handshakeConfirmed = true
	r.min = 0
	r.minRTTTimestamp = now
}

// HandshakeConfirmed reports whether the handshake has been confirmed.
func (r *RTTStats) HandshakeConfirmed() bool { return r.handshakeConfirmed }

// UpdateRTT consumes one RTT sample.
//
// latestRTT is the raw sample (now - packet.sendTime). ackDelay is the
// peer's ack_delay from the ACK frame. Per RFC 9002 Section 5.3.1:
//
//   - Before the handshake is confirmed, ack_delay is ignored entirely, so a
//     deliberately inflated first ack_delay cannot enlarge the RTT estimate.
//   - Afterwards, ack_delay is capped at max_ack_delay before subtraction.
//   - The adjusted sample is never allowed below zero and is clamped to the
//     min_rtt when computing the smoothed estimator.
func (r *RTTStats) UpdateRTT(now clock.Time, latestRTT, ackDelay clock.Duration) error {
	if latestRTT <= 0 {
		// Zero/negative samples occur in zero-delay simulations when an ACK
		// is processed in the same time step as the send; RFC A.8 simply skips
		// such samples rather than poisoning the estimator.
		return nil
	}
	r.latest = latestRTT
	adjusted := latestRTT
	if r.handshakeConfirmed {
		if ackDelay > r.maxAckDelay {
			ackDelay = r.maxAckDelay
		}
		adjusted = latestRTT - ackDelay
		if adjusted < 0 {
			adjusted = 0
		}
	}
	// min_rtt: only samples that are not ack-delay-adjusted below the real
	// path delay should enter the filter. The RFC compares the unadjusted-ish
	// sample against min_rtt; we follow Appendix A.8 which uses latest_rtt.
	if r.min == 0 || latestRTT < r.min {
		r.min = latestRTT
		r.minRTTTimestamp = now
	}
	if r.smoothed == 0 {
		r.smoothed = adjusted
		if adjusted == 0 {
			r.smoothed = latestRTT
		}
		r.rttvar = r.smoothed / 2
		return nil
	}
	// RFC 9002 Appendix A.8: smoothed_rtt uses max(adjusted, min_rtt...),
	// implemented via the 7/8, 1/8 EWMA on the clamped sample.
	sample := adjusted
	if sample < r.min {
		sample = r.min
	}
	// rttvar = 3/4 * rttvar + 1/4 * |smoothed - sample|
	delta := r.smoothed - sample
	if delta < 0 {
		delta = -delta
	}
	r.rttvar = (3*r.rttvar + delta) / 4
	r.smoothed = (7*r.smoothed + sample) / 8
	return nil
}

// MinRTTExpired reports whether the min_rtt filter should be restarted
// (RFC 9002/BBR min_rtt window, default 10 s for BBR).
func (r *RTTStats) MinRTTExpired(now clock.Time, window clock.Duration) bool {
	if r.min == 0 {
		return true
	}
	return now.Sub(r.minRTTTimestamp) > window
}

// ExpireMinRTT forces a new min_rtt measurement on the next sample, used when
// a BBR ProbeRTT phase wants a fresh filter.
func (r *RTTStats) ExpireMinRTT() { r.min = 0 }

// Accessors ---------------------------------------------------------------

func (r *RTTStats) LatestRTT() clock.Duration   { return r.latest }
func (r *RTTStats) MinRTT() clock.Duration      { return r.min }
func (r *RTTStats) SmoothedRTT() clock.Duration { return r.smoothed }
func (r *RTTStats) RTTvar() clock.Duration      { return r.rttvar }
func (r *RTTStats) MinRTTTimestamp() clock.Time { return r.minRTTTimestamp }
