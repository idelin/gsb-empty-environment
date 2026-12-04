// Package ndp implements the RFC 4861 Neighbor Discovery state machine and
// neighbor cache used by an IPv6 network layer.
//
// The package is deliberately independent of a particular network interface.
// A caller supplies the data-plane and Neighbor Solicitation callbacks in
// Config; the cache decides when a link-layer address is usable, when a
// packet must be queued, and when NUD has failed.
package ndp

import (
	"errors"
	"fmt"
	"net"
	"net/netip"
	"sync"
	"time"
)

// Neighbor cache states from RFC 4861 section 7.3.2.
type State uint8

// NeighborState is an alias for State.
type NeighborState = State

const (
	INCOMPLETE State = iota
	REACHABLE
	STALE
	DELAY
	PROBE
)

// Conventional aliases for callers that prefer Go-style identifiers.
const (
	StateIncomplete = INCOMPLETE
	StateReachable  = REACHABLE
	StateStale      = STALE
	StateDelay      = DELAY
	StateProbe      = PROBE
)

func (s State) String() string {
	switch s {
	case INCOMPLETE:
		return "INCOMPLETE"
	case REACHABLE:
		return "REACHABLE"
	case STALE:
		return "STALE"
	case DELAY:
		return "DELAY"
	case PROBE:
		return "PROBE"
	default:
		return fmt.Sprintf("State(%d)", uint8(s))
	}
}

// IsResolved reports whether the entry has a link-layer address that can be
// used to send packets. DELAY and PROBE are resolved states.
func (s State) IsResolved() bool {
	return s == REACHABLE || s == STALE || s == DELAY || s == PROBE
}

// RFC 4861 protocol constants.
const (
	MAX_MULTICAST_SOLICIT  = 3
	MAX_UNICAST_SOLICIT    = 3
	REACHABLE_TIME         = 30 * time.Second
	RETRANS_TIMER          = time.Second
	DELAY_FIRST_PROBE_TIME = 5 * time.Second
)

const (
	DefaultMaxPendingPackets   = 16
	DefaultMaxMulticastSolicit = MAX_MULTICAST_SOLICIT
	DefaultMaxUnicastSolicit   = MAX_UNICAST_SOLICIT
	DefaultReachableTime       = REACHABLE_TIME
	DefaultRetransTimer        = RETRANS_TIMER
	DefaultDelayFirstProbeTime = DELAY_FIRST_PROBE_TIME
)

var (
	ErrInvalidIPv6Address = errors.New("ndp: expected a unicast IPv6 address")
	ErrInvalidPayload     = errors.New("ndp: nil packet payload")
	ErrCacheClosed        = errors.New("ndp: neighbor cache is closed")
)

// SolicitedNodeMulticast returns ff02::1:ffXX:XXXX for an IPv6 address, where
// XX:XXXX are the low 24 bits of the address. It returns nil if addr is not a
// unicast IPv6 address.
func SolicitedNodeMulticast(addr net.IP) net.IP {
	ip, err := ipv6Bytes(addr)
	if err != nil {
		return nil
	}

	dst := make(net.IP, net.IPv6len)
	// ff02:0000:0000:0000:0000:0001:ffXX:XXXX
	dst[0], dst[1] = 0xff, 0x02
	dst[11] = 0x01
	dst[12] = 0xff
	copy(dst[13:], ip[13:])
	return dst
}

// SolicitedNodeMulticastAddr is the net/netip form of
// SolicitedNodeMulticast.
func SolicitedNodeMulticastAddr(addr netip.Addr) netip.Addr {
	if !addr.Is6() || !addr.IsValid() {
		return netip.Addr{}
	}
	raw := addr.As16()
	raw[0], raw[1] = 0xff, 0x02
	raw[2], raw[3] = 0, 0
	raw[4], raw[5] = 0, 0
	raw[6], raw[7] = 0, 0
	raw[8], raw[9] = 0, 0
	raw[10] = 0
	raw[11] = 1
	raw[12] = 0xff
	// raw[13:16] already contains the low 24 bits of addr.
	result, ok := netip.AddrFromSlice(raw[:])
	if !ok {
		return netip.Addr{}
	}
	return result
}

// NeighborAdvertisementFlags is the wire representation of the R, S and O
// bits in a Neighbor Advertisement.
type NeighborAdvertisementFlags uint8

const (
	NAFlagRouter    NeighborAdvertisementFlags = 1 << 7
	NAFlagSolicited NeighborAdvertisementFlags = 1 << 6
	NAFlagOverride  NeighborAdvertisementFlags = 1 << 5

	NAFlagMask = NAFlagRouter | NAFlagSolicited | NAFlagOverride
)

func (f NeighborAdvertisementFlags) Router() bool    { return f&NAFlagRouter != 0 }
func (f NeighborAdvertisementFlags) Solicited() bool { return f&NAFlagSolicited != 0 }
func (f NeighborAdvertisementFlags) Override() bool  { return f&NAFlagOverride != 0 }

// NeighborAdvertisement is the useful subset of an RFC 4861 NA.
//
// A nil TargetLinkLayerAddress means that the Target Link-Layer Address
// option was not present. The three flag fields correspond to the R, S and O
// bits respectively.
type NeighborAdvertisement struct {
	Target                 net.IP
	Router                 bool
	Solicited              bool
	Override               bool
	TargetLinkLayerAddress net.HardwareAddr
}

// NA is a short alias for NeighborAdvertisement.
type NA = NeighborAdvertisement

// Flags returns the wire-format R/S/O flag byte represented by na.
func (na NeighborAdvertisement) Flags() NeighborAdvertisementFlags {
	var f NeighborAdvertisementFlags
	if na.Router {
		f |= NAFlagRouter
	}
	if na.Solicited {
		f |= NAFlagSolicited
	}
	if na.Override {
		f |= NAFlagOverride
	}
	return f
}

// NeighborSolicitation represents an NS. For an outgoing solicitation,
// Destination, Unicast and Attempt are filled in by the cache. For an
// incoming NS, Source and SourceLinkLayerAddress describe the sender.
type NeighborSolicitation struct {
	Target                 net.IP
	Source                 net.IP
	Destination            net.IP
	SourceLinkLayerAddress net.HardwareAddr
	Unicast                bool
	Attempt                int
}

// NS is a short alias for NeighborSolicitation.
type NS = NeighborSolicitation

// Clock is the time source used by the cache. The default is time.Now.
type Clock interface {
	Now() time.Time
}

type realClock struct{}

func (realClock) Now() time.Time { return time.Now() }

// ManualClock is a concurrency-safe clock for deterministic tests and
// event-loop integrations.
type ManualClock struct {
	mu  sync.Mutex
	now time.Time
}

func NewManualClock(now time.Time) *ManualClock {
	return &ManualClock{now: now}
}

func (c *ManualClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

func (c *ManualClock) Set(now time.Time) {
	c.mu.Lock()
	c.now = now
	c.mu.Unlock()
}

func (c *ManualClock) Advance(d time.Duration) time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = c.now.Add(d)
	return c.now
}

func ipv6Bytes(addr net.IP) (net.IP, error) {
	if len(addr) != net.IPv6len || addr.To4() != nil {
		return nil, ErrInvalidIPv6Address
	}
	ip := addr.To16()
	if ip == nil || ip.IsUnspecified() || ip.IsMulticast() {
		return nil, ErrInvalidIPv6Address
	}
	return cloneIP(ip), nil
}

func cloneIP(ip net.IP) net.IP {
	if ip == nil {
		return nil
	}
	out := make(net.IP, len(ip))
	copy(out, ip)
	return out
}

func cloneMAC(mac net.HardwareAddr) net.HardwareAddr {
	if mac == nil {
		return nil
	}
	out := make(net.HardwareAddr, len(mac))
	copy(out, mac)
	return out
}

func equalMAC(a, b net.HardwareAddr) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
