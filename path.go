package grllgr

import (
	"net/netip"
	"time"
)

// Origin is the BGP ORIGIN attribute value. Lower values are preferred.
type Origin uint8

const (
	OriginIGP        Origin = 0
	OriginEGP        Origin = 1
	OriginIncomplete Origin = 2
)

// String returns the origin name.
func (o Origin) String() string {
	switch o {
	case OriginIGP:
		return "igp"
	case OriginEGP:
		return "egp"
	default:
		return "incomplete"
	}
}

// RouteState is the lifecycle state of one adjacency route in this RIB.
type RouteState uint8

const (
	// StateFresh is refreshed by the current connected session generation.
	StateFresh RouteState = iota

	// StateGRStale is retained during the RFC 4724 RestartTimer window.
	StateGRStale

	// StateLLGRStale is depressed and retained in the RFC 9494 window.
	StateLLGRStale
)

// String returns the lifecycle state name.
func (s RouteState) String() string {
	switch s {
	case StateFresh:
		return "fresh"
	case StateGRStale:
		return "gr-stale"
	case StateLLGRStale:
		return "llgr-stale"
	default:
		return "unknown"
	}
}

// Path is the BGP path attributes used by the Best-Path selector.
type Path struct {
	Prefix      netip.Prefix
	Family      Family
	PeerID      string
	PeerAS      uint32
	RouterID    uint32
	PeerAddress netip.Addr
	NextHop     netip.Addr

	Weight      uint32
	LocalPref   *uint32
	LocalOrigin bool
	External    bool

	Origin    Origin
	ASPath    []uint32
	MED       *uint32
	IGPMetric uint32

	LearnedAt   time.Time
	Communities []Community
}

// Pointer returns a pointer to v, useful for optional BGP numeric attributes.
func Pointer[T any](value T) *T {
	return &value
}

// Clone returns a deep copy of the path's slices and optional values.
func (p Path) Clone() Path {
	clone := p
	clone.ASPath = append([]uint32(nil), p.ASPath...)
	clone.Communities = append([]Community(nil), p.Communities...)
	if p.LocalPref != nil {
		value := *p.LocalPref
		clone.LocalPref = &value
	}
	if p.MED != nil {
		value := *p.MED
		clone.MED = &value
	}
	return clone
}

// EffectiveLocalPref returns the configured Local Pref or the BGP default 100.
func (p Path) EffectiveLocalPref() uint32 {
	if p.LocalPref == nil {
		return 100
	}
	return *p.LocalPref
}

// HasCommunity reports whether the path carries community.
func (p Path) HasCommunity(community Community) bool {
	return HasCommunity(p.Communities, community)
}

// LLGRDepressed reports whether RFC 9494 depression applies to this path.
func (p Path) LLGRDepressed() bool {
	return p.HasCommunity(CommunityLLGRStale)
}

// RouteKey uniquely identifies one prefix path learned from one peer.
type RouteKey struct {
	Prefix netip.Prefix
	PeerID string
}

// String renders the key.
func (k RouteKey) String() string {
	return k.Prefix.String() + "@" + k.PeerID
}

// Route is a RIB entry combining a BGP path with GR/LLGR lifecycle metadata.
type Route struct {
	Path              Path
	State             RouteState
	RefreshGeneration uint64
	StaleSince        time.Time
	LLGRSince         time.Time
	GRDeadline        time.Time
	LLGRDeadline      time.Time
}

// Key returns the route key.
func (r Route) Key() RouteKey {
	return RouteKey{Prefix: r.Path.Prefix, PeerID: r.Path.PeerID}
}

// Clone returns a deep copy of the route.
func (r Route) Clone() Route {
	clone := r
	clone.Path = r.Path.Clone()
	return clone
}

// EffectivePath returns the path with the LLGR_STALE community attached for
// a route whose lifecycle has entered the LLGR phase.
func (r Route) EffectivePath() Path {
	path := r.Path.Clone()
	if r.State == StateLLGRStale {
		path.Communities = AddCommunity(path.Communities, CommunityLLGRStale)
	}
	return path
}

// LLGRDepressed reports whether the route must receive RFC 9494 lowest
// priority during selection.
func (r Route) LLGRDepressed() bool {
	return r.State == StateLLGRStale || r.Path.LLGRDepressed()
}
