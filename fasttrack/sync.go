package fasttrack

import "errors"

var (
	// ErrInvalidThread means the thread id is outside the range supplied to New.
	ErrInvalidThread = errors.New("fasttrack: invalid thread id")
	// ErrLockHeld means Acquire was called for a mutex that is still held.
	ErrLockHeld = errors.New("fasttrack: lock is already held")
	// ErrLockNotHeld means Release was called for a free mutex.
	ErrLockNotHeld = errors.New("fasttrack: lock is not held")
	// ErrWrongLockOwner means a thread other than the owner released a mutex.
	ErrWrongLockOwner = errors.New("fasttrack: lock is not owned by thread")
	// ErrBarrierCount means a barrier was entered with an inconsistent count.
	ErrBarrierCount = errors.New("fasttrack: inconsistent barrier participant count")
	// ErrBarrierDuplicate means one thread entered the same barrier phase twice.
	ErrBarrierDuplicate = errors.New("fasttrack: thread already waiting at barrier")
	// ErrEmptyChannel means Receive was called with no matching Send.
	ErrEmptyChannel = errors.New("fasttrack: receive with no matching send")
)

type lockState struct {
	held     bool
	owner    int
	released VectorClock
}

type barrierState struct {
	expected int
	waiting  map[int]VectorClock
}

type channelState struct {
	pending []VectorClock
}

// syncState owns all synchronization primitives and thread clocks.  FastTrack
// and Djit+ embed the same implementation so any difference in their output can
// come only from the memory-access representation, not from different
// synchronization semantics.
type syncState struct {
	threads  int
	clocks   []VectorClock
	locks    map[int]*lockState
	barriers map[int]*barrierState
	channels map[int]*channelState
}

func newSyncState(threads int) syncState {
	clocks := make([]VectorClock, threads)
	for i := range clocks {
		clocks[i] = newVectorClock(threads)
	}
	return syncState{
		threads:  threads,
		clocks:   clocks,
		locks:    make(map[int]*lockState),
		barriers: make(map[int]*barrierState),
		channels: make(map[int]*channelState),
	}
}

func (s *syncState) validThread(thread int) bool {
	return thread >= 0 && thread < s.threads
}

func (s *syncState) clock(thread int) VectorClock {
	return s.clocks[thread]
}

func (s *syncState) tick(thread int) VectorClock {
	s.clocks[thread][thread]++
	return s.clocks[thread]
}

func (s *syncState) acquire(thread, lock int) error {
	if !s.validThread(thread) {
		return ErrInvalidThread
	}
	state := s.locks[lock]
	if state != nil && state.held {
		return ErrLockHeld
	}
	s.tick(thread)
	if state == nil {
		state = &lockState{}
		s.locks[lock] = state
	}
	if state.released != nil {
		s.clocks[thread].Join(state.released)
	}
	state.held = true
	state.owner = thread
	return nil
}

func (s *syncState) release(thread, lock int) error {
	if !s.validThread(thread) {
		return ErrInvalidThread
	}
	state := s.locks[lock]
	if state == nil || !state.held {
		return ErrLockNotHeld
	}
	if state.owner != thread {
		return ErrWrongLockOwner
	}
	s.tick(thread)
	state.released = s.clocks[thread].Clone()
	state.held = false
	state.owner = -1
	return nil
}

func (s *syncState) fork(parent, child int) error {
	if !s.validThread(parent) || !s.validThread(child) {
		return ErrInvalidThread
	}
	if parent == child {
		return ErrInvalidThread
	}
	s.tick(parent)
	s.clocks[child].CopyFrom(s.clocks[parent])
	// Give the child a fresh own component at the fork event.  This keeps child
	// epochs distinct while retaining all parent history copied above.
	s.clocks[child][child] = s.clocks[parent][parent]
	return nil
}

func (s *syncState) join(parent, child int) error {
	if !s.validThread(parent) || !s.validThread(child) {
		return ErrInvalidThread
	}
	if parent == child {
		return ErrInvalidThread
	}
	s.tick(parent)
	s.clocks[parent].Join(s.clocks[child])
	return nil
}

func (s *syncState) barrier(thread, barrier, participants int) error {
	if !s.validThread(thread) {
		return ErrInvalidThread
	}
	if participants <= 0 || participants > s.threads {
		return ErrBarrierCount
	}
	state := s.barriers[barrier]
	if state == nil {
		state = &barrierState{
			expected: participants,
			waiting:  make(map[int]VectorClock),
		}
		s.barriers[barrier] = state
	} else if state.expected != participants {
		return ErrBarrierCount
	}
	if _, exists := state.waiting[thread]; exists {
		return ErrBarrierDuplicate
	}
	s.tick(thread)
	state.waiting[thread] = s.clocks[thread].Clone()
	if len(state.waiting) != state.expected {
		return nil
	}

	joined := newVectorClock(s.threads)
	for _, clock := range state.waiting {
		joined.Join(clock)
	}
	for participant := range state.waiting {
		s.clocks[participant].CopyFrom(joined)
	}
	// A barrier is reusable: the next generation starts with no waiters.
	state.waiting = make(map[int]VectorClock)
	return nil
}

func (s *syncState) send(thread, channel int) error {
	if !s.validThread(thread) {
		return ErrInvalidThread
	}
	state := s.channels[channel]
	if state == nil {
		state = &channelState{}
		s.channels[channel] = state
	}
	s.tick(thread)
	state.pending = append(state.pending, s.clocks[thread].Clone())
	return nil
}

func (s *syncState) receive(thread, channel int) error {
	if !s.validThread(thread) {
		return ErrInvalidThread
	}
	state := s.channels[channel]
	if state == nil || len(state.pending) == 0 {
		return ErrEmptyChannel
	}
	s.tick(thread)
	s.clocks[thread].Join(state.pending[0])
	state.pending[0] = nil
	state.pending = state.pending[1:]
	return nil
}
