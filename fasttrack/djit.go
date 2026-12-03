package fasttrack

import "sync"

// Djit is the classic full-vector-clock reference detector.  It deliberately
// keeps a complete per-thread read vector for every location, so its result can
// be used as the oracle for FastTrack's compressed representation.
type Djit struct {
	mu sync.Mutex

	state syncState
	vars  map[int]*djitVar
	stats Stats
	races []Race
}

type djitVar struct {
	hasWrite bool
	write    Epoch

	hasReads bool
	reads    VectorClock
}

// NewDjit creates a Djit+ detector with thread ids [0, threads).
func NewDjit(threads int) *Djit {
	if threads <= 0 {
		panic("fasttrack: thread count must be positive")
	}
	return &Djit{
		state: newSyncState(threads),
		vars:  make(map[int]*djitVar),
	}
}

// DjitPlus is an explicit alias for Djit.
type DjitPlus = Djit

// NewDjitPlus is an explicit alias for NewDjit.
func NewDjitPlus(threads int) *Djit {
	return NewDjit(threads)
}

func (a *Djit) variable(variable int) *djitVar {
	state := a.vars[variable]
	if state == nil {
		state = &djitVar{reads: newVectorClock(a.state.threads)}
		a.vars[variable] = state
	}
	return state
}

// Read records a read and checks the complete last-write vector.
func (a *Djit) Read(thread, variable int) *Race {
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
			a.stats.ReadSameEpoch++
		} else if state.write.Clock > clock[state.write.Thread] {
			conflicts = append(conflicts, Conflict{
				Kind:   AccessWrite,
				Thread: state.write.Thread,
				Clock:  state.write.Clock,
			})
			a.stats.ReadFromWrite++
		}
	}

	if state.hasReads {
		if clock[thread] > state.reads[thread] {
			state.reads[thread] = clock[thread]
		}
	} else {
		state.hasReads = true
		state.reads[thread] = clock[thread]
		a.stats.ReadExclusive++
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

// Write records a write and checks the complete prior write and read vectors.
func (a *Djit) Write(thread, variable int) *Race {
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
			a.stats.WriteSameEpoch++
		} else if state.write.Clock > clock[state.write.Thread] {
			conflicts = append(conflicts, Conflict{
				Kind:   AccessWrite,
				Thread: state.write.Thread,
				Clock:  state.write.Clock,
			})
		}
	}

	if state.hasReads {
		for reader := 0; reader < len(state.reads); reader++ {
			if reader == thread {
				continue
			}
			if state.reads[reader] > clock[reader] {
				conflicts = append(conflicts, Conflict{
					Kind:   AccessRead,
					Thread: reader,
					Clock:  state.reads[reader],
				})
			}
		}
		a.stats.WriteSharedVector++
	} else {
		a.stats.WriteExclusive++
	}

	state.hasWrite = true
	state.write = Epoch{Thread: thread, Clock: clock[thread]}
	state.hasReads = false
	for i := range state.reads {
		state.reads[i] = 0
	}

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

// Access records either a read or a write through the Djit+ state machine.
func (a *Djit) Access(thread, variable int, kind AccessKind) *Race {
	switch kind {
	case AccessRead:
		return a.Read(thread, variable)
	case AccessWrite:
		return a.Write(thread, variable)
	default:
		panic("fasttrack: invalid access kind")
	}
}

// Acquire records a mutex acquire.
func (a *Djit) Acquire(thread, lock int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.acquire(thread, lock)
}

// Release records a mutex release.
func (a *Djit) Release(thread, lock int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.release(thread, lock)
}

// Fork records a thread fork.
func (a *Djit) Fork(parent, child int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.fork(parent, child)
}

// Join records a thread join.
func (a *Djit) Join(parent, child int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.join(parent, child)
}

// Barrier records a barrier arrival.
func (a *Djit) Barrier(thread, barrier, participants int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.barrier(thread, barrier, participants)
}

// Send records a channel send.
func (a *Djit) Send(thread, channel int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.send(thread, channel)
}

// Receive records a channel receive.
func (a *Djit) Receive(thread, channel int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.state.receive(thread, channel)
}

// Finish records thread completion.
func (a *Djit) Finish(thread int) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	if !a.state.validThread(thread) {
		return ErrInvalidThread
	}
	a.state.tick(thread)
	return nil
}

func (a *Djit) recordRace(race *Race) {
	a.stats.Races++
	race.Conflicts = cloneConflicts(race.Conflicts)
	a.races = append(a.races, *race)
}

// Races returns every race report emitted so far.
func (a *Djit) Races() []Race {
	a.mu.Lock()
	defer a.mu.Unlock()
	races := make([]Race, len(a.races))
	for i := range a.races {
		races[i] = a.races[i]
		races[i].Conflicts = cloneConflicts(a.races[i].Conflicts)
	}
	return races
}

// ClearRaces discards accumulated race reports.
func (a *Djit) ClearRaces() {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.races = nil
}

// Stats returns a copy of the current counters.
func (a *Djit) Stats() Stats {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.stats
}

// ThreadClock returns a copy of C_t.
func (a *Djit) ThreadClock(thread int) VectorClock {
	a.mu.Lock()
	defer a.mu.Unlock()
	if !a.state.validThread(thread) {
		return nil
	}
	return a.state.clock(thread).Clone()
}

// Threads returns the number of logical threads.
func (a *Djit) Threads() int {
	return a.state.threads
}
