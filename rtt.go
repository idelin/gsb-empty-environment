package quic

import "time"

// RTTStats is a snapshot of the RFC 9002 Section 5.3 RTT estimator state.
type RTTStats struct {
	LatestRTT   time.Duration
	SmoothedRTT time.Duration
	RTTVar      time.Duration
	MinRTT      time.Duration
	HasSample   bool
}

// rttEstimator implements the smoothed RTT and RTT variance estimation from
// RFC 9002 Section 5.3.
type rttEstimator struct {
	stats RTTStats
}

// newRTTEstimator seeds the estimator with kInitialRtt. Before the first
// sample, smoothed_rtt is the initial RTT and rttvar is half of it, as
// required by RFC 9002 Section 5.3.
func newRTTEstimator(initialRTT time.Duration) rttEstimator {
	return rttEstimator{stats: RTTStats{
		SmoothedRTT: initialRTT,
		RTTVar:      initialRTT / 2,
	}}
}

// update applies one RTT sample. It returns false if the sample is invalid.
//
// ack_delay is only subtracted in the Application Data space and is clamped to
// maxAckDelay (RFC 9002 Section 5.3). The subtraction only happens when the
// adjusted value stays at or above min_rtt, so a delayed ACK can never reduce
// the estimate below the minimum observed RTT.
func (e *rttEstimator) update(latest, ackDelay time.Duration, space SpaceID, maxAckDelay time.Duration) bool {
	if latest < 0 {
		return false
	}
	if !e.stats.HasSample {
		e.stats.LatestRTT = latest
		e.stats.MinRTT = latest
		e.stats.SmoothedRTT = latest
		e.stats.RTTVar = latest / 2
		e.stats.HasSample = true
		return true
	}

	e.stats.LatestRTT = latest
	if latest < e.stats.MinRTT {
		e.stats.MinRTT = latest
	}

	if space == SpaceApplication {
		if ackDelay < 0 {
			ackDelay = 0
		}
		if ackDelay > maxAckDelay {
			ackDelay = maxAckDelay
		}
	} else {
		// Initial and Handshake packets are acknowledged immediately, so the
		// reported ack delay is ignored there.
		ackDelay = 0
	}

	adjusted := latest
	if latest >= e.stats.MinRTT+ackDelay {
		adjusted = latest - ackDelay
	}

	e.stats.RTTVar = 3*e.stats.RTTVar/4 + absDuration(e.stats.SmoothedRTT-adjusted)/4
	e.stats.SmoothedRTT = 7*e.stats.SmoothedRTT/8 + adjusted/8
	return true
}

func (e *rttEstimator) snap() RTTStats { return e.stats }

// ptoBase returns smoothed_rtt + max(4*rttvar, kGranularity), the part of the
// PTO period that is subject to exponential backoff.
func (e *rttEstimator) ptoBase() time.Duration {
	return e.stats.SmoothedRTT + max(4*e.stats.RTTVar, Granularity)
}

func absDuration(d time.Duration) time.Duration {
	if d < 0 {
		return -d
	}
	return d
}
