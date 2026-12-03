package theta

import (
	"container/heap"
	"encoding/binary"
	"errors"
	"fmt"
	"math"
)

// Capacity bounds for lgK.  k = 2^lgK is the nominal number of retained
// minimum hashes.  The default 12 gives k = 4096 and a nominal RSE of about
// 1/sqrt(k) ~= 1.56%, matching Apache DataSketches defaults.
const (
	DefaultLGK = 12
	MinLGK     = 0
	MaxLGK     = 20
)

var (
	// ErrInvalidLGK is returned by NewChecked when lgK is outside
	// [MinLGK, MaxLGK].
	ErrInvalidLGK = errors.New("theta: lgK must be in [0, 20]")
	// ErrUnsupportedType is returned by Sketch.Update for element types that
	// have no canonical byte encoding.
	ErrUnsupportedType = errors.New("theta: unsupported element type")
)

// Option configures a Sketch at construction time.
type Option func(*Sketch)

// WithSeed sets the 64-bit hash seed (DefaultSeed by default).  All sketches
// participating in a set operation must use the same seed and hash function.
func WithSeed(seed uint64) Option {
	return func(s *Sketch) { s.seed = seed }
}

// WithHash replaces the default MurmurHash3-derived 64-bit hash.
func WithHash(h HashFunc) Option {
	return func(s *Sketch) {
		if h != nil {
			s.hash = h
		}
	}
}

// maxHeap is a max-heap of retained hashes: its root is the current k-th
// smallest hash (the largest retained value), i.e. the dynamic theta cutoff.
type maxHeap []uint64

func (h maxHeap) Len() int           { return len(h) }
func (h maxHeap) Less(i, j int) bool { return h[i] > h[j] }
func (h maxHeap) Swap(i, j int)      { h[i], h[j] = h[j], h[i] }
func (h *maxHeap) Push(x any)        { *h = append(*h, x.(uint64)) }
func (h *maxHeap) Pop() any {
	old := *h
	n := len(old)
	x := old[n-1]
	*h = old[:n-1]
	return x
}

// Sketch is a KMV Theta sketch over a set of hashed elements.
//
// The zero value is not usable; construct with New.  A Sketch is not safe for
// concurrent mutation from multiple goroutines; external aggregation
// pipelines should synchronize updates or merge per-shard sketches with Union.
type Sketch struct {
	lgK  int
	k    int
	seed uint64
	hash HashFunc
	// theta is the cached normalized threshold Unit(thetaHash), in [0, 1].
	// thetaHash is the authoritative cutoff in the uint64 hash domain: new
	// hashes are admissible while h < thetaHash; thetaHash == domainMax
	// represents theta == 1 (the whole hash domain, exact mode).
	theta     float64
	thetaHash uint64

	// heap holds the retained unique hashes as a max-heap.  Its root is the
	// cutoff hash whose normalized coordinate equals theta once sampling has
	// started.  The slice content is also the complete retained hash set.
	heap maxHeap

	// memo is the set of hashes currently present in heap, giving O(1)
	// duplicate detection.  It never grows beyond k entries because evicted
	// hashes are removed.
	memo map[uint64]struct{}
}

// New creates a Theta sketch with nominal capacity k = 2^lgK.  Invalid lgK
// values are clamped into [MinLGK, MaxLGK]; use NewChecked for strict
// validation.
func New(lgK int, opts ...Option) *Sketch {
	if lgK < MinLGK {
		lgK = MinLGK
	}
	if lgK > MaxLGK {
		lgK = MaxLGK
	}
	s := &Sketch{
		lgK:       lgK,
		k:         1 << lgK,
		seed:      DefaultSeed,
		hash:      Hash64,
		theta:     1.0,
		thetaHash: domainMax,
		memo:      make(map[uint64]struct{}),
	}
	for _, opt := range opts {
		opt(s)
	}
	if s.hash == nil {
		s.hash = Hash64
	}
	return s
}

// NewChecked is like New but returns ErrInvalidLGK instead of clamping.
func NewChecked(lgK int, opts ...Option) (*Sketch, error) {
	if lgK < MinLGK || lgK > MaxLGK {
		return nil, fmt.Errorf("%w: got %d", ErrInvalidLGK, lgK)
	}
	return New(lgK, opts...), nil
}

// LGK returns the base-2 logarithm of the nominal capacity.
func (s *Sketch) LGK() int { return s.lgK }

// K returns the nominal capacity k = 2^lgK.
func (s *Sketch) K() int { return s.k }

// Seed returns the hash seed.
func (s *Sketch) Seed() uint64 { return s.seed }

// Theta returns the current sampling threshold in [0, 1].  It is 1 in exact
// mode (at most k distinct elements seen) and converges downward as the
// k-smallest cutoff shrinks.
func (s *Sketch) Theta() float64 { return s.theta }

// Count returns the number of retained unique hashes (≤ k).
func (s *Sketch) Count() int { return len(s.heap) }

// IsEmpty reports whether the sketch retains no hashes.
func (s *Sketch) IsEmpty() bool { return len(s.heap) == 0 }

// SortedEntries returns a sorted ascending copy of the retained hashes.
func (s *Sketch) SortedEntries() []uint64 {
	out := make([]uint64, len(s.heap))
	copy(out, s.heap)
	sortUint64s(out)
	return out
}

// Entries is an alias for SortedEntries.
func (s *Sketch) Entries() []uint64 { return s.SortedEntries() }

// Clone returns a deep copy of the sketch.
func (s *Sketch) Clone() *Sketch {
	c := &Sketch{
		lgK:       s.lgK,
		k:         s.k,
		seed:      s.seed,
		hash:      s.hash,
		theta:     s.theta,
		thetaHash: s.thetaHash,
		heap:      append(maxHeap(nil), s.heap...),
		memo:      make(map[uint64]struct{}, len(s.memo)),
	}
	for h := range s.memo {
		c.memo[h] = struct{}{}
	}
	return c
}

// UpdateString hashes a string element and feeds its hash into the KMV set.
func (s *Sketch) UpdateString(v string) {
	s.UpdateHash(HashString(v, s.seed))
}

// UpdateBytes hashes a byte-slice element and feeds its hash into the KMV set.
// The caller may reuse the slice after the call; the hash is computed
// synchronously.
func (s *Sketch) UpdateBytes(v []byte) {
	s.UpdateHash(s.hash(v, s.seed))
}

// UpdateUint64 treats v as a uint64 element, canonically encodes it as
// little-endian bytes and hashes it.  To inject an already-computed hash
// directly, use UpdateHash.
func (s *Sketch) UpdateUint64(v uint64) {
	var buf [8]byte
	binary.LittleEndian.PutUint64(buf[:], v)
	s.UpdateHash(s.hash(buf[:], s.seed))
}

// UpdateInt64 treats v as an int64 element.
func (s *Sketch) UpdateInt64(v int64) { s.UpdateUint64(uint64(v)) }

// UpdateFloat64 treats v as a float64 element via its IEEE-754 bits.
func (s *Sketch) UpdateFloat64(v float64) { s.UpdateUint64(math.Float64bits(v)) }

// Update feeds a supported element type (string, []byte, rune slices, all
// signed/unsigned integer widths and float32/float64) into the sketch.
func (s *Sketch) Update(v any) error {
	switch x := v.(type) {
	case string:
		s.UpdateString(x)
	case []byte:
		s.UpdateBytes(x)
	case []rune:
		s.UpdateString(string(x))
	case int:
		s.UpdateInt64(int64(x))
	case int8:
		s.UpdateInt64(int64(x))
	case int16:
		s.UpdateInt64(int64(x))
	case int32:
		s.UpdateInt64(int64(x))
	case int64:
		s.UpdateInt64(x)
	case uint:
		s.UpdateUint64(uint64(x))
	case uint8:
		s.UpdateUint64(uint64(x))
	case uint16:
		s.UpdateUint64(uint64(x))
	case uint32:
		s.UpdateUint64(uint64(x))
	case uint64:
		s.UpdateUint64(x)
	case float32:
		s.UpdateFloat64(float64(x))
	case float64:
		s.UpdateFloat64(x)
	default:
		return fmt.Errorf("%w: %T", ErrUnsupportedType, v)
	}
	return nil
}

// AddHash is an alias for UpdateHash.
func (s *Sketch) AddHash(h uint64) { s.UpdateHash(h) }

// UpdateHash injects a raw 64-bit hash into the KMV maintenance structure.
//
// Maintenance rule (KMV Theta):
//   - While fewer than k distinct hashes have been seen, every distinct hash
//     is retained and theta stays 1 (exact mode).
//   - On the (k+1)-th distinct hash the sketch enters sampling mode and keeps
//     the k smallest hashes.  Thereafter a new hash replaces the current
//     maximum (the k-th smallest) exactly when it is smaller; theta is the
//     normalized current maximum and monotonically shrinks.
//
// Duplicate hashes (including repeats of evicted boundary values that cannot
// re-enter) are ignored, so repeated elements never inflate cardinality.
func (s *Sketch) UpdateHash(h uint64) {
	if s.memo == nil {
		s.memo = make(map[uint64]struct{})
	}
	if _, ok := s.memo[h]; ok {
		return
	}

	// Outside the current theta domain: the threshold only ever shrinks, so
	// such a hash can never enter the retained KMV set.
	if s.theta < 1.0 && h >= s.thetaHash {
		return
	}

	if len(s.heap) < s.k {
		heap.Push(&s.heap, h)
		s.memo[h] = struct{}{}
		return
	}

	// Heap is full with k retained hashes; keep the k smallest.  In exact
	// mode (theta == 1) the first overflowing distinct hash reaches here and
	// establishes the converged theta cutoff.
	cutoff := s.heap[0] // current k-th smallest = largest retained
	if h >= cutoff {
		// h is not smaller than the cutoff: it is outside the k-smallest set
		// (equality is a boundary tie and is treated as a duplicate).
		return
	}

	evicted := heap.Pop(&s.heap).(uint64)
	delete(s.memo, evicted)
	heap.Push(&s.heap, h)
	s.memo[h] = struct{}{}
	s.thetaHash = s.heap[0]
	s.theta = Unit(s.thetaHash)
}

// rebuildFromEntries restores heap/memo/threshold invariants after directly
// loading entries (used by deserialization and set-operation construction).
// thetaHash is the authoritative theta boundary in the uint64 domain.
func (s *Sketch) rebuildFromEntries(entries []uint64, thetaHash uint64) {
	s.heap = maxHeap(append(maxHeap(nil), entries...))
	heap.Init(&s.heap)
	s.memo = make(map[uint64]struct{}, len(entries))
	for _, h := range entries {
		s.memo[h] = struct{}{}
	}
	s.thetaHash = thetaHash
	s.theta = Unit(thetaHash)
}
