// Package kll implements a mergeable KLL (Karnin–Lang–Lovett) quantile
// sketch over float64 streams using only the Go standard library.
//
// A KLL sketch is a hierarchy of compactor levels. New observations enter
// level 0 (the stream-entry compactor). Whenever a level reaches its
// capacity it is sorted; a fair coin (drawn from an injectable
// deterministic RNG) selects whether the even- or odd-indexed items are
// kept. The kept half is promoted to the next level and carries twice the
// represented weight (an item at level i represents 2^i original
// observations). The discarded half is the compaction loss that the
// randomized parity rule keeps unbiased.
//
// # Capacity schedule
//
// The geometric schedule uses the KLL decay factor c = 2/3. The accuracy
// parameter k sets the capacity of the core compactors. Reading from the
// k-capacity core toward the stream-entry chain the capacities are
//
//	k, ceil(k*c), ceil(k*c^2), ..., 2
//
// clamped at the minimum capacity 2. The size-2 entry levels perform the
// random pairwise matches of the original KLL construction; capacities
// grow by 1/c while items are promoted and plateau at k above the core.
// This orientation is essential for the asymptotic accuracy: placing the
// large buffers at the high-weight top of the hierarchy keeps a rich
// weighted sample in the query view instead of letting a few size-2 carry
// items dominate the estimate.
//
// All queries are monotone non-decreasing. Sketches built with the same k
// are fully mergeable, including sketches with different heights and
// sample counts; merging pools same-index levels and re-runs the
// compaction cascade, which is the unbiased KLL union operation.
package kll

import (
	"math"
	"math/rand"
	"sort"
)

// Decay is the KLL capacity decay ratio c ≈ 2/3.
const Decay = 2.0 / 3.0

// MinCapacity is the hard lower bound for every compactor capacity.
const MinCapacity = 2

// defaultSeed makes the default constructor hermetic and reproducible.
const defaultSeed int64 = 0x4b4c4c4c4b4c4c4c

// RNG is the minimal random source used for the per-compaction parity
// coin. *math/rand.Rand satisfies it. Inject a deterministic source
// (for example rand.New(rand.NewSource(seed))) to make compaction
// sequences reproducible; a custom implementation may be supplied for
// testing or for a shared deterministic generator.
type RNG interface {
	Intn(n int) int
}

// Sketch is a KLL quantile sketch. The zero value is not usable; create
// one with New, NewWithSeed or NewWithRNG. A Sketch is not safe for
// concurrent use; shard streams per goroutine and Merge the sketches.
type Sketch struct {
	k      int
	rng    RNG
	levels [][]float64 // levels[0] is the stream-entry (bottom) compactor

	count int64 // exact number of accepted (non-NaN) observations
	min   float64
	max   float64
	have  bool

	viewCache *sortedView
	dirty     bool
}

// New returns a KLL sketch with accuracy parameter k and a deterministic
// default random source. k is clamped to at least MinCapacity; typical
// values are 64..1000 (200 is the classic KLL default, ≈1.3% normalized
// rank error at 99% confidence on million-scale streams).
func New(k int) *Sketch {
	return NewWithRNG(k, rand.New(rand.NewSource(defaultSeed)))
}

// NewWithSeed returns a sketch whose parity coins come from a deterministic
// math/rand source seeded with seed. Two sketches with the same k and seed
// fed the same stream produce identical internal states and query results.
func NewWithSeed(k int, seed int64) *Sketch {
	return NewWithRNG(k, rand.New(rand.NewSource(seed)))
}

// NewWithRNG returns a sketch using rng for compaction parity coins. If rng
// is nil a deterministic default source is used.
func NewWithRNG(k int, rng RNG) *Sketch {
	if k < MinCapacity {
		k = MinCapacity
	}
	if rng == nil {
		rng = rand.New(rand.NewSource(defaultSeed))
	}
	return &Sketch{k: k, rng: rng, dirty: true}
}

// K returns the configured accuracy parameter.
func (s *Sketch) K() int { return s.k }

// Count returns the exact number of non-NaN observations added (and the
// sum of counts after Merge).
func (s *Sketch) Count() int64 { return s.count }

// Min returns the exact minimum observed value and true when the sketch
// contains at least one non-NaN observation. NaN inputs are ignored and
// never affect the extrema.
func (s *Sketch) Min() (float64, bool) { return s.min, s.have }

// Max returns the exact maximum observed value and true when the sketch
// contains at least one non-NaN observation. NaN inputs are ignored and
// never affect the extrema.
func (s *Sketch) Max() (float64, bool) { return s.max, s.have }

// Height returns the number of compactor levels currently allocated.
func (s *Sketch) Height() int { return len(s.levels) }

// NumRetained returns the total number of stored representative values
// across all levels (the sketch's live footprint in float64 values).
func (s *Sketch) NumRetained() int {
	total := 0
	for _, level := range s.levels {
		total += len(level)
	}
	return total
}

// anchorSteps is the number of geometric decay steps from the
// MinCapacity entry chain up to the k-capacity core:
// L = ceil(log(k/2) / log(1/c)).
func anchorSteps(k int) int {
	if k <= MinCapacity {
		return 0
	}
	steps := int(math.Ceil(math.Log(float64(k)/float64(MinCapacity)) / math.Log(1.0/Decay)))
	if steps < 0 {
		return 0
	}
	return steps
}

// Capacity returns the compactor capacity for level i, where level 0 is the
// stream-entry compactor. The sequence is the KLL geometric schedule with
// ratio Decay and the MinCapacity lower bound: the capacities form the
// reversed decay sequence k, ceil(k*c), ceil(k*c^2), ..., 2 from the
// k-core down to the entry chain, and plateau at k above the core.
//
// Capacity is exported so callers and tests can inspect the schedule
// (for example to verify the ≈2/3 decay and the floor of 2).
func Capacity(k, level int) int {
	if k < MinCapacity {
		k = MinCapacity
	}
	if level < 0 {
		return MinCapacity
	}
	anchor := anchorSteps(k)
	var capacity int
	if level <= anchor {
		capacity = int(math.Ceil(float64(k) * math.Pow(Decay, float64(anchor-level))))
	} else {
		capacity = k
	}
	if capacity < MinCapacity {
		capacity = MinCapacity
	}
	if capacity > k {
		capacity = k
	}
	return capacity
}

// CapacitySequence returns the canonical decay sequence starting at k and
// applying the direct geometric law ceil(k*c^j) until the MinCapacity
// floor is reached, e.g. for k=200:
// [200 134 89 60 40 27 18 12 8 6 4 3 2].
func CapacitySequence(k int) []int {
	if k < MinCapacity {
		k = MinCapacity
	}
	sequence := make([]int, 0, anchorSteps(k)+1)
	for step := 0; ; step++ {
		capacity := int(math.Ceil(float64(k) * math.Pow(Decay, float64(step))))
		if capacity < MinCapacity {
			capacity = MinCapacity
		}
		sequence = append(sequence, capacity)
		if capacity == MinCapacity {
			break
		}
	}
	return sequence
}

// Add inserts one observation. NaN values are silently ignored; all other
// float64 values (including ±Inf) are accepted. The exact Count, Min and
// Max are maintained regardless of compaction.
func (s *Sketch) Add(x float64) {
	if math.IsNaN(x) {
		return
	}
	s.ensureRNG()
	if !s.have {
		s.min, s.max, s.have = x, x, true
	} else {
		if x < s.min {
			s.min = x
		}
		if x > s.max {
			s.max = x
		}
	}
	s.count++
	if len(s.levels) == 0 {
		s.levels = append(s.levels, nil)
	}
	s.levels[0] = append(s.levels[0], x)
	s.dirty = true
	s.compactCascade(0)
}

// Merge folds other into s. The receiver is mutated; other is not
// modified and may be reused. Two sketches with different heights or
// sample counts (and, defensively, different k) can be merged: same-index
// levels carry the same 2^i represented weight, so pooling them and
// re-running the compaction cascade yields the unbiased KLL union. The
// exact counts and extrema are combined. A nil other is a no-op.
func (s *Sketch) Merge(other *Sketch) {
	if other == nil {
		return
	}
	s.ensureRNG()
	if len(s.levels) < len(other.levels) {
		extra := make([][]float64, len(other.levels)-len(s.levels))
		s.levels = append(s.levels, extra...)
	}
	for level, items := range other.levels {
		s.levels[level] = append(s.levels[level], items...)
	}
	s.count += other.count
	if other.have {
		if !s.have {
			s.min, s.max, s.have = other.min, other.max, true
		} else {
			if other.min < s.min {
				s.min = other.min
			}
			if other.max > s.max {
				s.max = other.max
			}
		}
	}
	s.dirty = true
	s.compactCascade(0)
}

// ensureRNG installs the deterministic default source for a zero-value
// Sketch used without a constructor.
func (s *Sketch) ensureRNG() {
	if s.rng == nil {
		s.rng = rand.New(rand.NewSource(defaultSeed))
	}
}

// compactCascade compacts level start and any upper levels that become
// full after promotion, walking upward until every level is below its
// capacity.
func (s *Sketch) compactCascade(start int) {
	for level := start; level < len(s.levels); level++ {
		for len(s.levels[level]) >= Capacity(s.k, level) {
			s.compact(level)
		}
	}
}

// compact sorts a full level, draws the fair parity coin from the injected
// RNG, keeps the chosen parity subsequence in place, and promotes it to
// the next level. The source level is emptied.
func (s *Sketch) compact(level int) {
	buffer := s.levels[level]
	sort.Float64s(buffer)
	parity := s.rng.Intn(2)

	keptCount := 0
	for index := parity; index < len(buffer); index += 2 {
		buffer[keptCount] = buffer[index]
		keptCount++
	}
	kept := buffer[:keptCount]

	if level+1 >= len(s.levels) {
		s.levels = append(s.levels, nil)
	}
	s.levels[level+1] = append(s.levels[level+1], kept...)
	s.levels[level] = nil
}
