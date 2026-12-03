package epaxos

import (
	"strconv"
	"strings"
)

// NodeID identifies one replica in the EPaxos cluster. It is also the
// originator namespace for that replica's instance space.
type NodeID string

// InstanceID is the globally unique identifier of a command instance.
//
// EPaxos gives each command leader its own instance space, so an instance is
// the pair (Leader, Number) rather than a single cluster-wide counter.
type InstanceID struct {
	Leader NodeID
	Number uint64
}

// String renders the instance as "leader#number".
func (i InstanceID) String() string {
	return string(i.Leader) + "#" + strconv.FormatUint(i.Number, 10)
}

// CompareInstanceID gives the deterministic lexical order used by maps,
// Tarjan traversal, and cycle breaking.
func CompareInstanceID(a, b InstanceID) int {
	if cmp := strings.Compare(string(a.Leader), string(b.Leader)); cmp != 0 {
		return cmp
	}
	switch {
	case a.Number < b.Number:
		return -1
	case a.Number > b.Number:
		return 1
	default:
		return 0
	}
}

func instanceIDsEqual(a, b InstanceID) bool {
	return a.Leader == b.Leader && a.Number == b.Number
}
