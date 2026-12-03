package theta

import (
	"sort"
)

// domainMax is the uint64 coordinate representing theta = 1 (the whole hash
// domain).  Normalizing it with Unit rounds to exactly 1 in float64.
const domainMax = uint64(^uint64(0))

type opKind int

const (
	opUnion opKind = iota
	opIntersection
	opAnotB
)

func sortUint64s(v []uint64) { sort.Slice(v, func(i, j int) bool { return v[i] < v[j] }) }

// sortedUnion returns the sorted unique union of two sorted unique slices.
func sortedUnion(a, b []uint64) []uint64 {
	out := make([]uint64, 0, len(a)+len(b))
	i, j := 0, 0
	for i < len(a) && j < len(b) {
		switch {
		case a[i] < b[j]:
			out = append(out, a[i])
			i++
		case a[i] > b[j]:
			out = append(out, b[j])
			j++
		default:
			out = append(out, a[i])
			i++
			j++
		}
	}
	out = append(out, a[i:]...)
	out = append(out, b[j:]...)
	return out
}

// sortedIntersection returns the sorted common elements of two sorted unique
// slices.
func sortedIntersection(a, b []uint64) []uint64 {
	out := make([]uint64, 0, minInt(len(a), len(b)))
	i, j := 0, 0
	for i < len(a) && j < len(b) {
		switch {
		case a[i] < b[j]:
			i++
		case a[i] > b[j]:
			j++
		default:
			out = append(out, a[i])
			i++
			j++
		}
	}
	return out
}

// sortedDifference returns the sorted elements of a that are not in b.
func sortedDifference(a, b []uint64) []uint64 {
	out := make([]uint64, 0, len(a))
	i, j := 0, 0
	for i < len(a) {
		for j < len(b) && b[j] < a[i] {
			j++
		}
		if j < len(b) && b[j] == a[i] {
			i++
			continue
		}
		out = append(out, a[i])
		i++
	}
	return out
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}

func normalizeSketch(s *Sketch) *Sketch {
	if s == nil {
		return New(DefaultLGK)
	}
	return s
}

// combine implements the unified Theta set-operation rule used by Union,
// Intersection and AnotB.
//
// Given the candidate hash set C of the operation (merged retained sets,
// common hashes, or left-minus-right hashes), the result threshold is the
// smallest of:
//
//	thetaA, thetaB, and the kR-th smallest coordinate of C
//
// (the last term is the KMV capacity cutoff of the result sketch with
// kR = 2^max(lgKA, lgKB)).  In hash coordinates "smallest theta" is the
// smallest boundary hash, which avoids float rounding at the cutoff.  The
// result retains exactly the candidates not above that boundary; the empty
// candidate case yields a well-defined empty sketch with Estimate 0.
func combine(kind opKind, a, b *Sketch) *Sketch {
	a = normalizeSketch(a)
	b = normalizeSketch(b)

	lgKR := a.lgK
	if b.lgK > lgKR {
		lgKR = b.lgK
	}
	kR := 1 << lgKR

	ca := a.SortedEntries()
	cb := b.SortedEntries()

	var candidates []uint64
	switch kind {
	case opUnion:
		candidates = sortedUnion(ca, cb)
	case opIntersection:
		candidates = sortedIntersection(ca, cb)
	case opAnotB:
		candidates = sortedDifference(ca, cb)
	}

	result := New(lgKR, WithSeed(a.seed), WithHash(a.hash))
	if len(candidates) == 0 {
		return result // empty sketch: theta = 1, zero entries, estimate 0
	}

	// Boundary coordinate of each input's sampling domain.  Exact/empty
	// sketches (theta == 1) cover the whole uint64 domain.
	boundaryA := domainMax
	if a.theta < 1.0 && len(ca) > 0 {
		boundaryA = a.thetaHash
	}
	boundaryB := domainMax
	if b.theta < 1.0 && len(cb) > 0 {
		boundaryB = b.thetaHash
	}

	// KMV capacity cutoff: the kR-th smallest candidate when it exists.
	boundaryCut := domainMax
	if len(candidates) >= kR {
		boundaryCut = candidates[kR-1]
	}

	cut := boundaryA
	if boundaryB < cut {
		cut = boundaryB
	}
	if boundaryCut < cut {
		cut = boundaryCut
	}

	// Candidates are sorted and unique; keep the prefix h <= cut.  cut is one
	// of the boundary hashes (hence present in candidates) unless it is the
	// domain sentinel, in which case every candidate is retained exactly.
	kept := candidates
	if cut != domainMax {
		idx := sort.Search(len(candidates), func(i int) bool { return candidates[i] > cut })
		kept = append([]uint64(nil), candidates[:idx]...)
	} else {
		kept = append([]uint64(nil), candidates...)
	}

	if len(kept) == 0 {
		return result
	}

	result.rebuildFromEntries(kept, cut)
	return result
}

// Union returns A ∪ B as a new Sketch.  Sketches may have different lgK; the
// result uses kR = 2^max(lgKA, lgKB) and the theta rule
// thetaR = min(thetaA, thetaB, kR-th smallest of the merged candidates).
func Union(a, b *Sketch) *Sketch { return combine(opUnion, a, b) }

// Intersection returns A ∩ B: only hash values present in both retained sets
// and below the new theta are kept.  A zero intersection (or an empty input)
// yields an empty sketch whose Estimate is exactly 0.
func Intersection(a, b *Sketch) *Sketch { return combine(opIntersection, a, b) }

// AnotB returns A \ B: hash values retained by A but absent from B, filtered
// by the combined theta rule.
func AnotB(a, b *Sketch) *Sketch { return combine(opAnotB, a, b) }

// Difference is an explicit alias for AnotB (A \ B).
func Difference(a, b *Sketch) *Sketch { return AnotB(a, b) }

// UnionWith is the fluent method form of Union.
func (s *Sketch) UnionWith(other *Sketch) *Sketch { return Union(s, other) }

// IntersectWith is the fluent method form of Intersection.
func (s *Sketch) IntersectWith(other *Sketch) *Sketch { return Intersection(s, other) }

// AnotBWith is the fluent method form of AnotB.
func (s *Sketch) AnotBWith(other *Sketch) *Sketch { return AnotB(s, other) }
