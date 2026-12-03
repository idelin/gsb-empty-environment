package grllgr

import "time"

const (
	// CapabilityGR is the BGP Graceful Restart capability code (RFC 4724).
	CapabilityGR uint8 = 64

	// CapabilityLLGR is the BGP Long-Lived Graceful Restart capability code (RFC 9494).
	CapabilityLLGR uint8 = 71
)

// GRFamilyCapabilities is the negotiated RFC 4724 state for one AFI/SAFI.
type GRFamilyCapabilities struct {
	// Capable reports that GR capability was exchanged for this family.
	Capable bool

	// ForwardingState is the per-family F bit. True means the peer states
	// that forwarding state for this family was preserved and is legal.
	ForwardingState bool
}

// LLGRFamilyCapabilities is the negotiated RFC 9494 state for one AFI/SAFI.
type LLGRFamilyCapabilities struct {
	// Capable reports that LLGR capability was exchanged for this family.
	Capable bool

	// StaleTime is the advertised long-lived stale retention window.
	StaleTime time.Duration
}

// FamilyCapabilities groups independent GR and LLGR negotiation for a family.
type FamilyCapabilities struct {
	Family Family
	GR     GRFamilyCapabilities
	LLGR   LLGRFamilyCapabilities
}

// Capabilities is the effective capability set for one BGP adjacency.
type Capabilities struct {
	// RestartTime is the RFC 4724 Restart Time advertised by the peer.
	RestartTime time.Duration

	// Families contains one entry per independently negotiated AFI/SAFI.
	Families map[Family]FamilyCapabilities
}

// Family returns the capability for f.
func (c Capabilities) Family(family Family) (FamilyCapabilities, bool) {
	if c.Families == nil {
		return FamilyCapabilities{}, false
	}
	capability, ok := c.Families[family]
	return capability, ok
}

// NegotiateCapabilities intersects local and remote per-family capabilities.
//
// GR/LLGR support is enabled only when both sides advertise it. The F bit is
// carried by the restarting peer for its own AFI/SAFI forwarding state and is
// therefore copied from the remote advertisement.
func NegotiateCapabilities(local, remote Capabilities) Capabilities {
	negotiated := Capabilities{
		RestartTime: remote.RestartTime,
		Families:    make(map[Family]FamilyCapabilities),
	}
	if negotiated.RestartTime == 0 {
		negotiated.RestartTime = local.RestartTime
	}

	for family, localFamily := range local.Families {
		remoteFamily, ok := remote.Families[family]
		if !ok {
			continue
		}

		result := FamilyCapabilities{Family: family}
		result.GR.Capable = localFamily.GR.Capable && remoteFamily.GR.Capable
		result.GR.ForwardingState = remoteFamily.GR.ForwardingState
		result.LLGR.Capable = localFamily.LLGR.Capable && remoteFamily.LLGR.Capable
		result.LLGR.StaleTime = remoteFamily.LLGR.StaleTime
		if result.LLGR.StaleTime == 0 {
			result.LLGR.StaleTime = localFamily.LLGR.StaleTime
		}
		negotiated.Families[family] = result
	}
	return negotiated
}

// GROnlyCapabilities builds a GR-only capability advertisement for families.
func GROnlyCapabilities(restartTime time.Duration, forwardingState bool, families ...Family) Capabilities {
	caps := Capabilities{
		RestartTime: restartTime,
		Families:    make(map[Family]FamilyCapabilities, len(families)),
	}
	for _, family := range families {
		caps.Families[family] = FamilyCapabilities{
			Family: family,
			GR: GRFamilyCapabilities{
				Capable:         true,
				ForwardingState: forwardingState,
			},
		}
	}
	return caps
}

// WithLLGR returns a copy of caps with LLGR enabled for family.
func WithLLGR(caps Capabilities, family Family, staleTime time.Duration) Capabilities {
	out := Capabilities{
		RestartTime: caps.RestartTime,
		Families:    make(map[Family]FamilyCapabilities, len(caps.Families)+1),
	}
	for existingFamily, capability := range caps.Families {
		out.Families[existingFamily] = capability
	}
	capability := out.Families[family]
	capability.Family = family
	capability.LLGR = LLGRFamilyCapabilities{Capable: true, StaleTime: staleTime}
	out.Families[family] = capability
	return out
}

// DropReason identifies why a BGP TCP session transitioned down.
type DropReason string

const (
	DropTCPReset         DropReason = "tcp_reset"
	DropTCPEOF           DropReason = "tcp_eof"
	DropKeepaliveTimeout DropReason = "keepalive_timeout"
	DropAdministrative   DropReason = "administrative"
)

// DropEvent is the session-down input to the GR/LLGR state machine.
type DropEvent struct {
	// At is the event time. A zero value uses the Manager clock.
	At time.Time

	Reason DropReason

	// ForwardingState overrides the per-family F bit and data-plane validity.
	// A true value means the F bit is set and forwarding state is legal for
	// that family. A missing family uses the negotiated capability F bit.
	ForwardingState map[Family]bool
}

func (e DropEvent) forwardingState(family Family, capability FamilyCapabilities) bool {
	if state, ok := e.ForwardingState[family]; ok {
		return state
	}
	return capability.GR.ForwardingState
}
