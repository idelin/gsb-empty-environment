package fasttrack

// Epoch is the compact representation of a single event in a thread:
// the event is the Clock-th event of Thread.  An epoch is sufficient for a
// write or for a read set that is owned by only one thread.
type Epoch struct {
	Thread int
	Clock  uint64
}

// VectorClock is a thread-indexed vector clock.  It is intentionally a slice
// so snapshots can be inspected by callers, but all analyzer APIs return
// clones rather than exposing internal state.
type VectorClock []uint64

func newVectorClock(threads int) VectorClock {
	return make(VectorClock, threads)
}

// Get returns the clock for thread.  Out-of-range entries are treated as zero,
// which is also the initial value of every component.
func (v VectorClock) Get(thread int) uint64 {
	if thread < 0 || thread >= len(v) {
		return 0
	}
	return v[thread]
}

// Clone returns an independent copy of v.
func (v VectorClock) Clone() VectorClock {
	return append(VectorClock(nil), v...)
}

// Equal reports whether two vector clocks have the same components.
func (v VectorClock) Equal(other VectorClock) bool {
	if len(v) != len(other) {
		return false
	}
	for i := range v {
		if v[i] != other[i] {
			return false
		}
	}
	return true
}

// Join updates v to the component-wise maximum of v and other.
func (v VectorClock) Join(other VectorClock) {
	for i := 0; i < len(v) && i < len(other); i++ {
		if other[i] > v[i] {
			v[i] = other[i]
		}
	}
}

// LessOrEqual reports whether v is component-wise less than or equal to other.
// This is the standard vector-clock happens-before test.
func (v VectorClock) LessOrEqual(other VectorClock) bool {
	for i := 0; i < len(v); i++ {
		if v[i] > other.Get(i) {
			return false
		}
	}
	return true
}

// CopyFrom replaces v with a copy of other.  The destination keeps its
// allocated capacity.
func (v VectorClock) CopyFrom(other VectorClock) {
	for i := range v {
		if i < len(other) {
			v[i] = other[i]
		} else {
			v[i] = 0
		}
	}
}
