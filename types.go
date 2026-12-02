package crdt

import (
	"errors"
	"sort"
)

var (
	// ErrIndexOutOfRange is returned when a sequence operation addresses an
	// element outside the visible sequence.
	ErrIndexOutOfRange = errors.New("crdt: index out of range")

	// ErrUnknownAnchor is returned when an RGA insertion references an anchor
	// that is neither the root nor a known element.
	ErrUnknownAnchor = errors.New("crdt: unknown anchor")

	// ErrInvalidState is returned for a snapshot containing an unusable dot.
	ErrInvalidState = errors.New("crdt: invalid state")
)

// ReplicaID uniquely identifies a replica. Replica IDs are compared
// lexicographically as strings.
type ReplicaID string

// Dot is a globally unique causal point. Counter is monotonically allocated by
// Replica and is never reused by that replica.
type Dot struct {
	Replica ReplicaID
	Counter uint64
}

// IsZero reports whether d is the zero dot. The zero dot is reserved as the
// root anchor of an RGA and is never generated for an Add or Remove event.
func (d Dot) IsZero() bool {
	return d.Replica == "" && d.Counter == 0
}

// validDot reports whether d can identify an event.
func (d Dot) validDot() bool {
	return d.Counter > 0
}

// Compare orders dots by replica ID and then counter.
func (d Dot) Compare(other Dot) int {
	switch {
	case d.Replica < other.Replica:
		return -1
	case d.Replica > other.Replica:
		return 1
	case d.Counter < other.Counter:
		return -1
	case d.Counter > other.Counter:
		return 1
	default:
		return 0
	}
}

func maxDot(a, b Dot) Dot {
	if a.Compare(b) >= 0 {
		return a
	}
	return b
}

// VersionVector is a compact causal context. A value of n for replica r means
// that every event from r with a counter at most n has been observed.
//
// Version vectors are maps and are therefore mutable. Methods whose names end
// in InPlace mutate the receiver; other methods return a new vector. A nil or
// zero-value VersionVector is safe to read and clone, but must be initialized
// with NewVersionVector (or a map literal) before Observe or MergeInPlace.
type VersionVector map[ReplicaID]uint64

// NewVersionVector returns an empty causal context.
func NewVersionVector() VersionVector {
	return make(VersionVector)
}

// Clone returns an independent copy of vv.
func (vv VersionVector) Clone() VersionVector {
	out := make(VersionVector, len(vv))
	for replica, counter := range vv {
		out[replica] = counter
	}
	return out
}

// Get returns the observed counter for replica. A missing replica is zero.
func (vv VersionVector) Get(replica ReplicaID) uint64 {
	return vv[replica]
}

// Observe advances the context to include dot.
func (vv VersionVector) Observe(dot Dot) {
	if dot.Counter > vv[dot.Replica] {
		vv[dot.Replica] = dot.Counter
	}
}

// Covers reports whether dot is included in the causal context.
func (vv VersionVector) Covers(dot Dot) bool {
	return vv[dot.Replica] >= dot.Counter
}

// Dominates reports whether vv covers every event covered by other.
func (vv VersionVector) Dominates(other VersionVector) bool {
	for replica, counter := range other {
		if vv[replica] < counter {
			return false
		}
	}
	return true
}

// Merge returns the component-wise maximum of vv and other.
func (vv VersionVector) Merge(other VersionVector) VersionVector {
	out := vv.Clone()
	out.MergeInPlace(other)
	return out
}

// MergeInPlace advances vv to the component-wise maximum of vv and other.
func (vv VersionVector) MergeInPlace(other VersionVector) {
	for replica, counter := range other {
		if counter > vv[replica] {
			vv[replica] = counter
		}
	}
}

// Equal reports whether two causal contexts contain the same counters.
func (vv VersionVector) Equal(other VersionVector) bool {
	if len(vv) != len(other) {
		return false
	}
	for replica, counter := range vv {
		if other[replica] != counter {
			return false
		}
	}
	return true
}

// MaxCounter returns the largest counter in vv.
func (vv VersionVector) MaxCounter() uint64 {
	var max uint64
	for _, counter := range vv {
		if counter > max {
			max = counter
		}
	}
	return max
}

// MinVersionVector returns the component-wise minimum across all supplied
// vectors. A replica omitted from one vector is treated as zero in that vector.
// It returns an empty vector when no vectors are supplied.
func MinVersionVector(vectors ...VersionVector) VersionVector {
	if len(vectors) == 0 {
		return NewVersionVector()
	}

	replicas := make(map[ReplicaID]struct{})
	for _, vector := range vectors {
		for replica := range vector {
			replicas[replica] = struct{}{}
		}
	}

	out := make(VersionVector, len(replicas))
	for replica := range replicas {
		var min uint64
		first := true
		for _, vector := range vectors {
			counter := vector[replica]
			if first || counter < min {
				min = counter
				first = false
			}
		}
		out[replica] = min
	}
	return out
}

func allReplicasCover(active map[ReplicaID]VersionVector, event Dot) bool {
	if len(active) == 0 {
		return false
	}
	for _, vector := range active {
		if !vector.Covers(event) {
			return false
		}
	}
	return true
}

func sortedDots(set map[Dot]struct{}) []Dot {
	dots := make([]Dot, 0, len(set))
	for dot := range set {
		dots = append(dots, dot)
	}
	sort.Slice(dots, func(i, j int) bool {
		return dots[i].Compare(dots[j]) < 0
	})
	return dots
}

func sortedReplicas(vector VersionVector) []ReplicaID {
	replicas := make([]ReplicaID, 0, len(vector))
	for replica := range vector {
		replicas = append(replicas, replica)
	}
	sort.Slice(replicas, func(i, j int) bool {
		return replicas[i] < replicas[j]
	})
	return replicas
}
