package fasttrack

import (
	"fmt"
	"sync"
)

// ReadMode describes the adaptive representation of R_x.
type ReadMode uint8

const (
	NoReads ReadMode = iota
	ReadEpoch
	ReadVector
)

func (m ReadMode) String() string {
	switch m {
	case NoReads:
		return "none"
	case ReadEpoch:
		return "epoch"
	case ReadVector:
		return "vector"
	default:
		return "unknown"
	}
}

// VariableSnapshot is a point-in-time, copy-safe view of FastTrack's metadata
// for one variable.
type VariableSnapshot struct {
	HasWrite bool
	Write    Epoch

	ReadMode   ReadMode
	ReadEpoch  Epoch
	ReadVector VectorClock
}

// Stats counts memory accesses and the FastTrack representation paths taken.
// They are useful for asserting that a workload really exercises the compact
// fast paths and the adaptive slow paths.
type Stats struct {
	Reads  uint64
	Writes uint64

	ReadSameEpoch     uint64
	ReadExclusive     uint64
	ReadSharedEpoch   uint64
	ReadFromWrite     uint64
	ReadVector        uint64
	ReadInflations    uint64
	WriteSameEpoch    uint64
	WriteExclusive    uint64
	WriteSharedEpoch  uint64
	WriteSharedVector uint64
	ReadShrinks       uint64
	Races             uint64
}

// FastTrack is an online FastTrack data-race detector.  Threads are logical
// trace threads and are numbered [0, threads).  Operations must be called in
// trace order; the detector itself is safe for concurrent calls.
type FastTrack struct {
	mu sync.Mutex

	state syncState
	vars  map[int]*fastTrackVar
	stats Stats
	races []Race
}

type fastTrackVar struct {
	hasWrite bool
	write    Epoch

	readMode   ReadMode
	readEpoch  Epoch
	readVector VectorClock
}

// New creates a FastTrack detector with thread ids [0, threads).
func New(threads int) *FastTrack {
	if threads <= 0 {
		panic("fasttrack: thread count must be positive")
	}
	return &FastTrack{
		state: newSyncState(threads),
		vars:  make(map[int]*fastTrackVar),
	}
}

// NewFastTrack is an explicit alias for New.
func NewFastTrack(threads int) *FastTrack {
	return New(threads)
}

func (a *FastTrack) variable(variable int) *fastTrackVar {
	state := a.vars[variable]
	if state == nil {
		state = &fastTrackVar{}
		a.vars[variable] = state
	}
	return state
}

// Read records a read by thread from variable and returns a race report when
// the read is concurrent with an earlier write.
func (a *FastTrack) Read(thread, variable int) *Race {
	a.mu.Lock()
	defer a.mu.Unlock()
	if !a.state.validThread(thread) {
		panic("fasttrack: invalid thread id")
	}

	clock := a.state.tick(thread)
	a.stats.Reads++
	state := a.variable(variable)
	var conflicts []Conflict

	if state.hasWrite {
		if state.write.Thread == thread {
			// Read-Same-Epoch: the previous write is from this same thread and
			// is therefore ordered before the current read.  W_x must remain
			// a write epoch: changing its clock to the later read would make
			// future diagnostics point at the wrong event.
			a.stats.ReadSameEpoch++
		} else if state.write.Clock > clock[state.write.Thread] {
			conflicts = append(conflicts, Conflict{
				Kind:   AccessWrite,
				Thread: state.write.Thread,
				Clock:  state.write.Clock,
			})
		}
	}

	// Read-read conflicts are not data races.  R_x only needs to retain enough
	// information for a future write to find prior reads that are not ordered.
	switch state.readMode {
	case NoReads:
		if state.hasWrite && state.write.Thread != thread && len(conflicts) == 0 {
			a.stats.ReadFromWrite++
		} else {
			a.stats.ReadExclusive++
		}
		state.readMode = ReadEpoch
		state.readEpoch = Epoch{Thread: thread, Clock: clock[thread]}
	case ReadEpoch:
		if state.readEpoch.Thread == thread {
			if clock[thread] > state.readEpoch.Clock {
				state.readEpoch.Clock = clock[thread]
			}
			if !state.hasWrite || state.write.Thread != thread {
				a.stats.ReadSameEpoch++
			}
		} else {
			// Read-Shared: a second reader makes the epoch representation
			// insufficient.  Expand it exactly to the two-reader vector, then
			// future readers update their own component in O(1).
			vector := newVectorClock(a.state.threads)
			vector[state.readEpoch.Thread] = state.readEpoch.Clock
			if clock[thread] > vector[thread] {
				vector[thread] = clock[thread]
			}
			state.readMode = ReadVector
			state.readVector = vector
			state.readEpoch = Epoch{}
			a.stats.ReadSharedEpoch++
			a.stats.ReadInflations++
		}
	case ReadVector:
		if clock[thread] > state.readVector[thread] {
			state.readVector[thread] = clock[thread]
		}
		a.stats.ReadVector++
	}

	if len(conflicts) == 0 {
		return nil
	}
	race := &Race{
		Variable:  variable,
		Kind:      AccessRead,
		Thread:    thread,
		Clock:     clock[thread],
		Conflicts: conflicts,
	}
	a.recordRace(race)
	return race
}

// Write records a write by thread to variable and returns a race report when
// the write is concurrent with a prior write or read.
func (a *FastTrack) Write(thread, variable int) *Race {
	a.mu.Lock()
	defer a.mu.Unlock()
	if !a.state.validThread(thread) {
		panic("fasttrack: invalid thread id")
	}

	clock := a.state.tick(thread)
	a.stats.Writes++
	state := a.variable(variable)
	var conflicts []Conflict

	if state.hasWrite {
		if state.write.Thread == thread {
			// Write-Same-Epoch: the same thread ordered the previous write
			// before this one.
			a.stats.WriteSameEpoch++
		} else if state.write.Clock > clock[state.write.Thread] {
			conflicts = append(conflicts, Conflict{
				Kind:   AccessWrite,
				Thread: state.write.Thread,
				Clock:  state.write.Clock,
			})
		}
	}

	switch state.readMode {
	case NoReads:
		a.stats.WriteExclusive++
	case ReadEpoch:
		if state.readEpoch.Thread != thread && state.readEpoch.Clock > clock[state.readEpoch.Thread] {
			conflicts = append(conflicts, Conflict{
				Kind:   AccessRead,
				Thread: state.readEpoch.Thread,
				Clock:  state.readEpoch.Clock,
			})
		}
		a.stats.WriteSharedEpoch++
	case ReadVector:
		for reader := 0; reader < len(state.readVector); reader++ {
			if reader == thread {
				continue
			}
			if state.readVector[reader] > clock[reader] {
				conflicts = append(conflicts, Conflict{
					Kind:   AccessRead,
					Thread: reader,
					Clock:  state.readVector[reader],
				})
			}
		}
		a.stats.WriteSharedVector++
	}

	if state.readMode == ReadVector {
		// A write is a synchronization-free dominance point for future checks:
		// all reads that are ordered before it can never add a new conflict, so
		// discard R_x and shrink back to the compact empty/epoch representation.
		a.stats.ReadShrinks++
	}
	state.hasWrite = true
	state.write = Epoch{Thread: thread, Clock: clock[thread]}
	state.readMode = NoReads
	state.readEpoch = Epoch{}
	state.readVector = nil

	if len(conflicts) == 0 {
		return nil
	}
	race := &Race{
		Variable:  variable,
		Kind:      AccessWrite,
		Thread:    thread,
		Clock:     clock[thread],
		Conflicts: conflicts,
	}
	a.recordRace(race)
	return race
}

// Access records either a read or a write.  It is convenient for generic
// trace decoders that carry an AccessKind value.
func (a *FastTrack) Access(thread, variable int, kind AccessKind) *Race {
	switch kind {
	case AccessRead:
		return a.Read(thread, variable)
	case AccessWrite:
		return a.Write(thread, variable)
	default:
		panic("fasttrack: invalid access kind")
	}
}

// Acquire records a mutex acquire.  Acquisitions import the clock published by
// the most recent Release on the same mutex.
func (a *FastTrack) Acquire(thread, lock int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.acquire(thread, lock)
}

// Release records a mutex release and publishes the releasing thread's clock.
func (a *FastTrack) Release(thread, lock int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.release(thread, lock)
}

// Fork records that parent created child.  The child inherits all events that
// happened before the fork event in the parent, but not later parent events.
func (a *FastTrack) Fork(parent, child int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.fork(parent, child)
}

// Join records that parent joined child.  The parent imports all events that
// happened before the child's completion or before the join event supplied by
// the trace.
func (a *FastTrack) Join(parent, child int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.join(parent, child)
}

// Barrier records one thread's arrival at a reusable barrier phase.
func (a *FastTrack) Barrier(thread, barrier, participants int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.barrier(thread, barrier, participants)
}

// Send records a channel send.  Messages are matched in FIFO order by Receive.
func (a *FastTrack) Send(thread, channel int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.send(thread, channel)
}

// Receive records a channel receive and imports the clock of the matching
// send.  Messages are consumed in FIFO order.
func (a *FastTrack) Receive(thread, channel int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.receive(thread, channel)
}

// Finish records thread completion.  The join operation is not required to
// precede a finish at the analyzer level; a trace producer normally emits
// Finish before the parent's Join.
func (a *FastTrack) Finish(thread int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	if !a.state.validThread(thread) {
		return ErrInvalidThread
	}
	a.state.tick(thread)
	return nil
}

func (a *FastTrack) recordRace(race *Race) {
	a.stats.Races++
	race.Conflicts = cloneConflicts(race.Conflicts)
	a.races = append(a.races, *race)
}

// Races returns a copy of every race report emitted so far.
func (a *FastTrack) Races() []Race {
	a.mu.Lock()
	defer a.mu.Unlock()
	races := make([]Race, len(a.races))
	for i := range a.races {
		races[i] = a.races[i]
		races[i].Conflicts = cloneConflicts(a.races[i].Conflicts)
	}
	return races
}

// ClearRaces discards the accumulated race history.
func (a *FastTrack) ClearRaces() {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.races = nil
}

// Stats returns a copy of the current path counters.
func (a *FastTrack) Stats() Stats {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.stats
}

// Variable returns a copy of the variable's FastTrack metadata.
func (a *FastTrack) Variable(variable int) VariableSnapshot {
	a.mu.Lock()
	defer a.mu.Unlock()
	state := a.vars[variable]
	if state == nil {
		return VariableSnapshot{}
	}
	snapshot := VariableSnapshot{
		HasWrite:   state.hasWrite,
		Write:      state.write,
		ReadMode:   state.readMode,
		ReadEpoch:  state.readEpoch,
		ReadVector: state.readVector.Clone(),
	}
	return snapshot
}

// ThreadClock returns a copy of C_t.
func (a *FastTrack) ThreadClock(thread int) VectorClock {
	a.mu.Lock()
	defer a.mu.Unlock()
	if !a.state.validThread(thread) {
		return nil
	}
	return a.state.clock(thread).Clone()
}

// LockClock returns a copy of L_m and whether the lock has ever been released.
func (a *FastTrack) LockClock(lock int) (VectorClock, bool) {
	a.mu.Lock()
	defer a.mu.Unlock()
	state := a.state.locks[lock]
	if state == nil || state.released == nil {
		return nil, false
	}
	return state.released.Clone(), true
}

// Threads returns the number of logical threads.
func (a *FastTrack) Threads() int {
	return a.state.threads
}

// String is a compact diagnostic view, useful when debugging a trace.
func (a *FastTrack) String() string {
	a.mu.Lock()
	defer a.mu.Unlock()
	return fmt.Sprintf("fasttrack{threads=%d vars=%d races=%d}", a.state.threads, len(a.vars), len(a.races))
}
