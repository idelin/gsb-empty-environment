// Package dbsp implements a small, dependency-free DBSP-style incremental
// view maintenance engine.
//
// A ZSet is a finite map from comparable values to integer multiplicities.
// Positive weights represent insertions, negative weights represent
// deletions, and a weight that returns to zero removes its key automatically.
// Operators consume one ZSet delta per step and return the ZSet delta produced
// by that step while retaining the state needed for future steps.
package dbsp

import (
	"cmp"
	"fmt"
	"sort"
)

// ZSet is an integer-weighted multiset or formal Z-set. Map keys are row,
// tuple, or scalar values. A zero weight is never retained.
type ZSet[T comparable] map[T]int

// Entry is one normalized Z-set entry.
type Entry[T comparable] struct {
	Value  T
	Weight int
}

// NewZSet returns an empty Z-set.
func NewZSet[T comparable]() ZSet[T] {
	return make(ZSet[T])
}

// Add adds weight to value. If the resulting multiplicity is zero, the key is
// removed. The receiver is returned for convenient chaining.
func (z ZSet[T]) Add(value T, weight int) ZSet[T] {
	if weight == 0 {
		return z
	}
	z[value] += weight
	if z[value] == 0 {
		delete(z, value)
	}
	return z
}

// AddEntry adds one entry.
func (z ZSet[T]) AddEntry(entry Entry[T]) ZSet[T] {
	return z.Add(entry.Value, entry.Weight)
}

// AddAll merges every entry from other into z.
func (z ZSet[T]) AddAll(other ZSet[T]) ZSet[T] {
	for value, weight := range other {
		z.Add(value, weight)
	}
	return z
}

// Clone returns a deep copy of the map.
func (z ZSet[T]) Clone() ZSet[T] {
	clone := make(ZSet[T], len(z))
	for value, weight := range z {
		clone[value] = weight
	}
	return clone
}

// Weight returns the current multiplicity of value. A missing key has weight
// zero.
func (z ZSet[T]) Weight(value T) int {
	return z[value]
}

// Len returns the number of nonzero entries.
func (z ZSet[T]) Len() int {
	count := 0
	for _, weight := range z {
		if weight != 0 {
			count++
		}
	}
	return count
}

// TotalWeight sums all weights.
func (z ZSet[T]) TotalWeight() int {
	total := 0
	for _, weight := range z {
		total += weight
	}
	return total
}

// Normalize removes any explicit zero-weight entries.
func (z ZSet[T]) Normalize() ZSet[T] {
	for value, weight := range z {
		if weight == 0 {
			delete(z, value)
		}
	}
	return z
}

// Negate returns a new Z-set with all weights negated.
func (z ZSet[T]) Negate() ZSet[T] {
	negated := make(ZSet[T], len(z))
	for value, weight := range z {
		negated[value] = -weight
	}
	return negated
}

// Mul returns a new Z-set with every weight multiplied by factor.
func (z ZSet[T]) Mul(factor int) ZSet[T] {
	result := make(ZSet[T], len(z))
	for value, weight := range z {
		product := weight * factor
		if product != 0 {
			result[value] = product
		}
	}
	return result
}

// Equal reports whether two Z-sets contain exactly the same weights.
func (z ZSet[T]) Equal(other ZSet[T]) bool {
	for value, weight := range z {
		if weight == 0 {
			continue
		}
		if other[value] != weight {
			return false
		}
	}
	for value, weight := range other {
		if weight == 0 {
			continue
		}
		if z[value] != weight {
			return false
		}
	}
	return true
}

// Entries returns the Z-set entries in map order. For deterministic output,
// use SortedEntries when T is ordered or String for diagnostics.
func (z ZSet[T]) Entries() []Entry[T] {
	entries := make([]Entry[T], 0, len(z))
	for value, weight := range z {
		if weight == 0 {
			continue
		}
		entries = append(entries, Entry[T]{Value: value, Weight: weight})
	}
	return entries
}

// SortedEntries returns entries ordered by value.
func SortedEntries[T interface {
	comparable
	cmp.Ordered
}](z ZSet[T]) []Entry[T] {
	entries := z.Entries()
	sort.Slice(entries, func(i, j int) bool {
		return orderedLess(entries[i].Value, entries[j].Value)
	})
	return entries
}

// String renders the Z-set with keys sorted by their formatted representation.
func (z ZSet[T]) String() string {
	entries := z.Entries()
	sort.Slice(entries, func(i, j int) bool {
		return fmt.Sprint(entries[i].Value) < fmt.Sprint(entries[j].Value)
	})
	return fmt.Sprintf("ZSet%v", entries)
}

func orderedLess[T cmp.Ordered](a, b T) bool {
	return a < b
}

// MergeZSet merges any number of Z-sets into a new Z-set.
func MergeZSet[T comparable](sets ...ZSet[T]) ZSet[T] {
	result := NewZSet[T]()
	for _, set := range sets {
		result.AddAll(set)
	}
	return result
}
