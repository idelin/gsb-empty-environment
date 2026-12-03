package epaxos

import "sort"

// Attributes are the EPaxos dependency attributes carried by an instance.
//
// Seq is the deterministic cycle-breaking sequence. Deps is the canonical set
// of instances that must be ordered before this command outside an SCC cycle.
type Attributes struct {
	Seq  uint64
	Deps []InstanceID
}

// Clone returns a deep copy.
func (a Attributes) Clone() Attributes {
	return Attributes{Seq: a.Seq, Deps: append([]InstanceID(nil), a.Deps...)}
}

// Normalize sorts and de-duplicates Deps.
func NormalizeAttributes(attributes Attributes) Attributes {
	seen := make(map[InstanceID]struct{}, len(attributes.Deps))
	deps := make([]InstanceID, 0, len(attributes.Deps))
	for _, dependency := range attributes.Deps {
		if _, ok := seen[dependency]; ok {
			continue
		}
		seen[dependency] = struct{}{}
		deps = append(deps, dependency)
	}
	sort.Slice(deps, func(i, j int) bool {
		return CompareInstanceID(deps[i], deps[j]) < 0
	})
	return Attributes{Seq: attributes.Seq, Deps: deps}
}

// Equal reports whether two attribute tuples have exactly the same Seq and
// dependency set. Deps order is irrelevant.
func (a Attributes) Equal(b Attributes) bool {
	if a.Seq != b.Seq {
		return false
	}
	normalizedA := NormalizeAttributes(a)
	normalizedB := NormalizeAttributes(b)
	if len(normalizedA.Deps) != len(normalizedB.Deps) {
		return false
	}
	for i := range normalizedA.Deps {
		if !instanceIDsEqual(normalizedA.Deps[i], normalizedB.Deps[i]) {
			return false
		}
	}
	return true
}

// MergeAttributes computes the Slow-Path/recovery union: the maximum Seq and
// the union of all dependency sets.
func MergeAttributes(parts ...Attributes) Attributes {
	merged := Attributes{}
	dependencySet := make(map[InstanceID]struct{})
	for _, part := range parts {
		if part.Seq > merged.Seq {
			merged.Seq = part.Seq
		}
		for _, dependency := range part.Deps {
			dependencySet[dependency] = struct{}{}
		}
	}
	merged.Deps = make([]InstanceID, 0, len(dependencySet))
	for dependency := range dependencySet {
		merged.Deps = append(merged.Deps, dependency)
	}
	return NormalizeAttributes(merged)
}
