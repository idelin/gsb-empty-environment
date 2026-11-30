package quic

// ECNCodepoint is the ECN field of the IP header (RFC 3168).
type ECNCodepoint uint8

const (
	// ECTNotECT is Not-ECT: the packet is not ECN-capable.
	ECTNotECT ECNCodepoint = iota
	// ECT0 is ECT(0), the marking a sender normally applies.
	ECT0
	// ECT1 is ECT(1).
	ECT1
	// ECNCE is ECN-CE, set by a congested network device.
	ECNCE
)

func (e ECNCodepoint) valid() bool { return e <= ECNCE }

// marking reports whether the codepoint is ECN-capable.
func (e ECNCodepoint) marking() bool { return e != ECTNotECT }

// String implements fmt.Stringer.
func (e ECNCodepoint) String() string {
	switch e {
	case ECTNotECT:
		return "Not-ECT"
	case ECT0:
		return "ECT(0)"
	case ECT1:
		return "ECT(1)"
	case ECNCE:
		return "ECN-CE"
	default:
		return "invalid"
	}
}

// ECNCounts holds the cumulative ECN counters carried in an ACK frame for one
// packet number space (RFC 9000 Section 19.3.2).
type ECNCounts struct {
	ECT0 uint64
	ECT1 uint64
	CE   uint64
}

// ECNState is the per-path ECN validation state.
type ECNState uint8

const (
	// ECNStateDisabled means ECN is not in use.
	ECNStateDisabled ECNState = iota
	// ECNStateTesting means ECN-marked packets are being sent and the path is
	// not yet validated.
	ECNStateTesting
	// ECNStateCapable means ECN validation succeeded.
	ECNStateCapable
	// ECNStateFailed means ECN validation failed; ECN is disabled for the
	// remainder of the connection (or until a new path is used).
	ECNStateFailed
)

// String implements fmt.Stringer.
func (s ECNState) String() string {
	switch s {
	case ECNStateDisabled:
		return "disabled"
	case ECNStateTesting:
		return "testing"
	case ECNStateCapable:
		return "capable"
	case ECNStateFailed:
		return "failed"
	default:
		return "unknown"
	}
}

// ECNFailureReason identifies why ECN validation failed.
type ECNFailureReason uint8

const (
	// ECNFailureNone indicates no validation failure.
	ECNFailureNone ECNFailureReason = iota
	// ECNFailureRegression means one of the three counters decreased.
	ECNFailureRegression
	// ECNFailureUnderCount means the total increase across the three counters
	// was smaller than the number of newly acknowledged ECN-marked packets
	// (for example the path bleached the marking).
	ECNFailureUnderCount
	// ECNFailureNonECNCounted means a counter increased for packets that were
	// not sent with the corresponding ECN marking, i.e. a non-ECN packet was
	// counted as ECN-marked.
	ECNFailureNonECNCounted
	// ECNFailureForgedCE means more ECN-CE marks were reported than there were
	// newly acknowledged ECN-marked packets that could have been marked CE.
	ECNFailureForgedCE
)

// String implements fmt.Stringer.
func (r ECNFailureReason) String() string {
	switch r {
	case ECNFailureNone:
		return "none"
	case ECNFailureRegression:
		return "counter regression"
	case ECNFailureUnderCount:
		return "under-count"
	case ECNFailureNonECNCounted:
		return "non-ECN packet counted"
	case ECNFailureForgedCE:
		return "forged ECN-CE"
	default:
		return "unknown"
	}
}

// ecnValidation is the result of validating one ACK frame's ECN counts.
type ecnValidation struct {
	Failed      bool
	Reason      ECNFailureReason
	ValidCE     bool
	CEIncrement uint64
}

// ecnValidator implements the RFC 9000 Section 13.4.2.1 ECN validation state
// machine. Counters are cumulative and tracked per packet number space.
type ecnValidator struct {
	state   ECNState
	last    [numSpaces]ECNCounts
	hasLast [numSpaces]bool
}

func newECNValidator(enabled bool) ecnValidator {
	if enabled {
		return ecnValidator{state: ECNStateTesting}
	}
	return ecnValidator{state: ECNStateDisabled}
}

func (v *ecnValidator) enabled() bool {
	return v.state == ECNStateTesting || v.state == ECNStateCapable
}

func (v *ecnValidator) fail(reason ECNFailureReason) ecnValidation {
	v.state = ECNStateFailed
	return ecnValidation{Failed: true, Reason: reason}
}

// validate checks the ECN counters reported for space against the packets that
// were newly acknowledged by the same ACK frame.
//
// A missing ECN section is only a failure when ECN-marked packets were newly
// acknowledged, because in that case the peer failed to report their marks.
// When validation succeeds and the ECN-CE counter grew, ValidCE is set so the
// caller can treat the increase as a single congestion event.
func (v *ecnValidator) validate(space SpaceID, newlyAcked []*SentPacket, counts *ECNCounts) ecnValidation {
	if !v.enabled() {
		return ecnValidation{}
	}
	if counts == nil {
		for _, p := range newlyAcked {
			if p.ECN.marking() {
				return v.fail(ECNFailureUnderCount)
			}
		}
		return ecnValidation{}
	}

	var prev ECNCounts
	if v.hasLast[space] {
		prev = v.last[space]
		if counts.ECT0 < prev.ECT0 || counts.ECT1 < prev.ECT1 || counts.CE < prev.CE {
			return v.fail(ECNFailureRegression)
		}
	}
	v.last[space] = *counts
	v.hasLast[space] = true

	if len(newlyAcked) == 0 {
		return ecnValidation{}
	}

	dECT0 := counts.ECT0 - prev.ECT0
	dECT1 := counts.ECT1 - prev.ECT1
	dCE := counts.CE - prev.CE

	var expected uint64
	for _, p := range newlyAcked {
		switch p.ECN {
		case ECT0:
			expected++
		case ECT1:
			expected++
		case ECNCE:
			expected++
		}
	}

	// Only newly acknowledged ECN-marked packets can legally be marked CE.
	if dCE > expected {
		return v.fail(ECNFailureForgedCE)
	}
	total := dECT0 + dECT1 + dCE
	if total < expected {
		return v.fail(ECNFailureUnderCount)
	}
	if total > expected {
		// More marks were reported than there were newly acknowledged packets
		// that could carry them: a non-ECN packet was counted (or the peer
		// reported spurious counts).
		return v.fail(ECNFailureNonECNCounted)
	}

	if expected > 0 && v.state == ECNStateTesting {
		v.state = ECNStateCapable
	}
	return ecnValidation{ValidCE: dCE > 0, CEIncrement: dCE}
}
