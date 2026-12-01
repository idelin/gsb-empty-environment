package pool

import (
	"fmt"
	"sort"
	"sync"
	"time"
)

// Manager is the multi-tenant control plane entry point. It hosts one
// independent Pool per registered function and serializes all operations so
// the same Manager can be driven from a production timer goroutine.
//
// The Manager itself never spawns goroutines; time advances only through the
// injected Clock and processing happens when Tick (or a Submit/Complete call
// that triggers dispatch) is invoked.
type Manager struct {
	clock Clock

	mu    sync.Mutex
	pools map[string]*pool
	log   []Event
}

// NewManager creates a Manager backed by clock. A nil clock defaults to
// SystemClock.
func NewManager(clock Clock) *Manager {
	if clock == nil {
		clock = SystemClock{}
	}
	return &Manager{
		clock: clock,
		pools: make(map[string]*pool),
	}
}

// Register validates cfg and creates the function pool, seeding its minimum
// resident instances and initial warm pool.
func (m *Manager) Register(cfg Config) error {
	normalized, err := cfg.normalized()
	if err != nil {
		return err
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, exists := m.pools[normalized.FunctionID]; exists {
		return fmt.Errorf("%w: %s", ErrFunctionAlreadyRegistered, normalized.FunctionID)
	}
	m.pools[normalized.FunctionID] = newPool(normalized, m.clock, m.clock.Now())
	return nil
}

// Submit routes a request for functionID. It never rejects for transient
// capacity: when the hard instance quota is saturated the request enters the
// FIFO queue and is dispatched as slots free. Duplicate request ids and
// unknown functions return errors.
func (m *Manager) Submit(functionID, requestID string) (Assignment, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	p, ok := m.pools[functionID]
	if !ok {
		return Assignment{}, fmt.Errorf("%w: %s", ErrUnknownFunction, functionID)
	}
	assignment, err := p.submit(requestID)
	m.log = append(m.log, p.drainEvents()...)
	return assignment, err
}

// Complete marks a request finished and releases its instance slot, which
// may immediately dispatch queued requests.
func (m *Manager) Complete(functionID, requestID string) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	p, ok := m.pools[functionID]
	if !ok {
		return fmt.Errorf("%w: %s", ErrUnknownFunction, functionID)
	}
	err := p.complete(requestID)
	m.log = append(m.log, p.drainEvents()...)
	return err
}

// Tick advances all pools to the current clock time: cold starts become
// ready, drained instances are reclaimed, the warm pool is replenished and
// scale-down decisions are evaluated. It returns all events emitted during
// this tick (across functions, in deterministic function-id order).
func (m *Manager) Tick() []Event {
	m.mu.Lock()
	defer m.mu.Unlock()
	var events []Event
	for _, id := range m.sortedFunctionIDsLocked() {
		events = append(events, m.pools[id].tick()...)
	}
	m.log = append(m.log, events...)
	return events
}

// NextDeadline returns the earliest cold-start readiness time across all
// pools, or the zero time when no instance is starting. Test simulators and
// timer loops can use it to wake precisely at the next state transition.
func (m *Manager) NextDeadline() time.Time {
	m.mu.Lock()
	defer m.mu.Unlock()
	var deadline time.Time
	for _, id := range m.sortedFunctionIDsLocked() {
		if d := m.pools[id].nextDeadline(); !d.IsZero() && (deadline.IsZero() || d.Before(deadline)) {
			deadline = d
		}
	}
	return deadline
}

// Snapshot returns a consistent view of one function pool.
func (m *Manager) Snapshot(functionID string) (Snapshot, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	p, ok := m.pools[functionID]
	if !ok {
		return Snapshot{}, false
	}
	return p.snapshot(m.clock.Now()), true
}

// Request returns the snapshot of a single request.
func (m *Manager) Request(functionID, requestID string) (RequestInfo, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	p, ok := m.pools[functionID]
	if !ok {
		return RequestInfo{}, false
	}
	req, ok := p.requests[requestID]
	if !ok {
		return RequestInfo{}, false
	}
	info := RequestInfo{
		ID:          req.id,
		FunctionID:  p.cfg.FunctionID,
		State:       req.state,
		Placement:   req.placement,
		CreatedAt:   req.createdAt,
		StartedAt:   req.startedAt,
		ReadyAt:     req.readyAt,
		CompletedAt: req.completedAt,
	}
	if req.inst != nil {
		info.InstanceID = req.inst.id
	}
	return info, true
}

// ListRequests returns snapshots of all requests for one function in
// creation/id order.
func (m *Manager) ListRequests(functionID string) []RequestInfo {
	m.mu.Lock()
	defer m.mu.Unlock()
	p, ok := m.pools[functionID]
	if !ok {
		return nil
	}
	snap := p.snapshot(m.clock.Now())
	return snap.Requests
}

// Functions returns the registered function ids in sorted order.
func (m *Manager) Functions() []string {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.sortedFunctionIDsLocked()
}

// Events returns a copy of the accumulated lifecycle event log.
func (m *Manager) Events() []Event {
	m.mu.Lock()
	defer m.mu.Unlock()
	out := make([]Event, len(m.log))
	copy(out, m.log)
	return out
}

// DrainEvents returns and clears the accumulated lifecycle event log.
func (m *Manager) DrainEvents() []Event {
	m.mu.Lock()
	defer m.mu.Unlock()
	events := m.log
	m.log = nil
	return events
}

func (m *Manager) sortedFunctionIDsLocked() []string {
	ids := make([]string, 0, len(m.pools))
	for id := range m.pools {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	return ids
}
