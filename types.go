// Package rsvpte implements an MPLS RSVP-TE control-plane engine with
// constrained shortest path first (CSPF) routing, per-priority bandwidth
// accounting, atomic path preemption, Shared Explicit (SE) make-before-break
// reoptimization, and link-failure rerouting.
//
// The package has no dependencies outside the Go standard library.
package rsvpte

import (
	"errors"
	"fmt"
	"math"
	"sort"
	"strconv"
)

// Bandwidth is a link bandwidth or LSP reservation. The unit is chosen by the
// caller (for example Mbit/s). Values must be finite and non-negative.
type Bandwidth float64

// DefaultTolerance is used for floating-point bandwidth comparisons.
const DefaultTolerance Bandwidth = 1e-9

// Valid reports whether b is finite and non-negative.
func (b Bandwidth) Valid() bool {
	v := float64(b)
	return !math.IsNaN(v) && !math.IsInf(v, 0) && v >= 0
}

func (b Bandwidth) String() string {
	return strconv.FormatFloat(float64(b), 'g', -1, 64)
}

func bandwidthGT(a, b Bandwidth) bool {
	return float64(a) > float64(b)+float64(DefaultTolerance)
}

func bandwidthLT(a, b Bandwidth) bool {
	return float64(a)+float64(DefaultTolerance) < float64(b)
}

func bandwidthEQ(a, b Bandwidth) bool {
	return math.Abs(float64(a)-float64(b)) <= float64(DefaultTolerance)
}

// Priority is an RSVP setup or holding priority. 0 is the highest priority and
// 7 is the lowest.
type Priority uint8

const (
	Priority0 Priority = iota
	Priority1
	Priority2
	Priority3
	Priority4
	Priority5
	Priority6
	Priority7
)

// Valid reports whether p is one of the eight RSVP priority levels.
func (p Priority) Valid() bool {
	return p <= Priority7
}

// NodeID identifies a router.
type NodeID string

// LinkID identifies a directed TE link.
type LinkID string

// LSPID identifies one RSVP session (one signaled LSP).
type LSPID string

// TunnelID identifies a TE tunnel. Multiple LSPs with the same TunnelID are
// shared-explicit members of the same tunnel, notably during make-before-break.
type TunnelID string

// AdminGroup is the 32-bit administrative group (link color) bit mask defined
// by RFC 3209.
type AdminGroup uint32

// SRLGID identifies a shared risk link group.
type SRLGID uint32

// SRLGSet is a set of shared risk link group identifiers.
type SRLGSet map[SRLGID]struct{}

// NewSRLGSet returns a set containing ids.
func NewSRLGSet(ids ...SRLGID) SRLGSet {
	s := make(SRLGSet, len(ids))
	for _, id := range ids {
		s[id] = struct{}{}
	}
	return s
}

// Clone returns an independent copy of s. A nil set clones to an empty set.
func (s SRLGSet) Clone() SRLGSet {
	out := make(SRLGSet, len(s))
	for id := range s {
		out[id] = struct{}{}
	}
	return out
}

// Add inserts id into s.
func (s SRLGSet) Add(id SRLGID) {
	s[id] = struct{}{}
}

// Contains reports whether id is in s.
func (s SRLGSet) Contains(id SRLGID) bool {
	_, ok := s[id]
	return ok
}

// Union returns a new set containing the members of both s and other.
func (s SRLGSet) Union(other SRLGSet) SRLGSet {
	out := s.Clone()
	for id := range other {
		out[id] = struct{}{}
	}
	return out
}

// IDs returns the set members in ascending order.
func (s SRLGSet) IDs() []SRLGID {
	ids := make([]SRLGID, 0, len(s))
	for id := range s {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	return ids
}

// AdminGroupFilter implements the RFC 3209 affinity rules:
//
//   - IncludeAny: at least one bit in the link mask must be set in IncludeAny.
//   - IncludeAll: every bit in IncludeAll must be set in the link mask.
//   - ExcludeAny: no bit in ExcludeAny may be set in the link mask.
//
// A zero filter matches every link.
type AdminGroupFilter struct {
	IncludeAny AdminGroup
	IncludeAll AdminGroup
	ExcludeAny AdminGroup
}

// Matches reports whether linkGroup satisfies the filter.
func (f AdminGroupFilter) Matches(linkGroup AdminGroup) bool {
	if f.IncludeAny != 0 && linkGroup&f.IncludeAny == 0 {
		return false
	}
	if linkGroup&f.IncludeAll != f.IncludeAll {
		return false
	}
	if linkGroup&f.ExcludeAny != 0 {
		return false
	}
	return true
}

// MetricType selects the metric used by CSPF.
type MetricType uint8

const (
	// MetricIGP uses Link.IGPMetric.
	MetricIGP MetricType = iota
	// MetricTE uses Link.TEMetric when it is positive and falls back to
	// Link.IGPMetric otherwise.
	MetricTE
)

func (m MetricType) Valid() bool {
	return m == MetricIGP || m == MetricTE
}

// LSPState is the signaling state of an LSP.
type LSPState uint8

const (
	// LSPStateSignaled means the LSP has reserved bandwidth during a
	// make-before-break transaction, but the old path has not been removed.
	LSPStateSignaled LSPState = iota + 1
	// LSPStateEstablished means the LSP is the active path of its tunnel.
	LSPStateEstablished
)

func (s LSPState) String() string {
	switch s {
	case LSPStateSignaled:
		return "signaled"
	case LSPStateEstablished:
		return "established"
	default:
		return "unknown"
	}
}

// Common errors. Callers should use errors.Is with these sentinels.
var (
	ErrUnknownNode       = errors.New("rsvpte: unknown node")
	ErrUnknownLink       = errors.New("rsvpte: unknown link")
	ErrUnknownLSP        = errors.New("rsvpte: unknown LSP")
	ErrUnknownTunnel     = errors.New("rsvpte: unknown tunnel")
	ErrDuplicateLink     = errors.New("rsvpte: duplicate link")
	ErrDuplicateLSP      = errors.New("rsvpte: duplicate LSP")
	ErrTunnelExists      = errors.New("rsvpte: tunnel already has an established LSP")
	ErrPriority          = errors.New("rsvpte: invalid priority")
	ErrPriorityMismatch  = errors.New("rsvpte: holding priority differs from tunnel")
	ErrBandwidth         = errors.New("rsvpte: invalid bandwidth")
	ErrInvalidLink       = errors.New("rsvpte: invalid link")
	ErrInvalidRequest    = errors.New("rsvpte: invalid request")
	ErrSameEndpoint      = errors.New("rsvpte: source and destination are the same")
	ErrNoPath            = errors.New("rsvpte: no feasible path")
	ErrPreemptionFailed  = errors.New("rsvpte: unable to satisfy preemption request")
	ErrLinkInUse         = errors.New("rsvpte: link is still used by an LSP")
	ErrMBBInProgress     = errors.New("rsvpte: make-before-break transaction already in progress")
	ErrMBBFinished       = errors.New("rsvpte: make-before-break transaction already finished")
	ErrInconsistentState = errors.New("rsvpte: inconsistent engine state")
)

func invalidRequest(format string, args ...any) error {
	return fmt.Errorf("%w: %s", ErrInvalidRequest, fmt.Sprintf(format, args...))
}
