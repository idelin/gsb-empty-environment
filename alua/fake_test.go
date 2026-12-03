package alua_test

import (
	"context"
	"fmt"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-706b897d05/alua"
)

// manualClock is a deterministic Clock for flap-damping tests.
type manualClock struct {
	mu sync.Mutex
	t  time.Time
}

func newManualClock() *manualClock {
	return &manualClock{t: time.Unix(1700000000, 0)}
}

func (c *manualClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.t
}

func (c *manualClock) advance(d time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.t = c.t.Add(d)
}

// dispatchLog is one backend Dispatch attempt in global ordering.
type dispatchLog struct {
	Order   int
	ReqID   uint64
	Attempt int
	PathID  string
	PGID    int
	PGState alua.State
	Op      alua.Op
	LBA     int64
	Data    []byte
	Call    int
	At      time.Time
}

// stpgLog records one STPG command in global ordering.
type stpgLog struct {
	Order int
	PGID  int
	Want  alua.State
	At    time.Time
}

type fakePath struct {
	id         string
	pgID       int
	linkUp     bool
	calls      int
	probeCalls int
	holdCall   int
	hold       chan struct{}
}

// FakeArray is a deterministic dual-controller array emulating the alua.Backend
// surface. Writes mutate a shared backing store even when the injected error
// is returned afterwards (a write that reached the array but lost its
// completion), which is exactly the ambiguous-outcome case replay must handle.
type FakeArray struct {
	mu sync.Mutex

	paths map[string]*fakePath
	pg    map[int]alua.State
	store map[int64][]byte

	Dispatches []dispatchLog
	STPGs      []stpgLog

	// Started receives the path ID whenever a Dispatch enters the backend,
	// before any hold gate, so tests can synchronize in-flight requests.
	Started chan string

	nextOrder int

	// DispatchError is invoked after the write has been applied. Return nil
	// for a successful attempt.
	DispatchError func(pathID string, call int, req *alua.Request) error
	// ProbeError scripts probe results by per-path call number.
	ProbeError func(pathID string, call int) error
	// TransitionDelay keeps an STPG target in Transitioning before it becomes
	// Optimized.
	TransitionDelay time.Duration
}

func newFakeArray() *FakeArray {
	return &FakeArray{
		paths:   make(map[string]*fakePath),
		pg:      make(map[int]alua.State),
		store:   make(map[int64][]byte),
		Started: make(chan string, 64),
	}
}

var _ alua.Backend = (*FakeArray)(nil)

func (f *FakeArray) addPath(id string, pgID int, state alua.State, linkUp bool) {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.paths[id] = &fakePath{id: id, pgID: pgID, linkUp: linkUp}
	if _, ok := f.pg[pgID]; !ok {
		f.pg[pgID] = state
	}
}

func (f *FakeArray) setPGStates(states map[int]alua.State) {
	f.mu.Lock()
	defer f.mu.Unlock()
	for pgID, state := range states {
		f.pg[pgID] = state
	}
}

func (f *FakeArray) setStore(lba int64, data []byte) {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.store[lba] = append([]byte(nil), data...)
}

func (f *FakeArray) storeValue(lba int64) string {
	f.mu.Lock()
	defer f.mu.Unlock()
	return string(f.store[lba])
}

// setHold makes the call-numbered Dispatch on path block until the returned
// channel is closed (or the request context expires).
func (f *FakeArray) setHold(pathID string, call int) chan struct{} {
	f.mu.Lock()
	defer f.mu.Unlock()
	p := f.paths[pathID]
	ch := make(chan struct{})
	p.hold = ch
	p.holdCall = call
	return ch
}

func (f *FakeArray) Dispatch(ctx context.Context, pathID string, req *alua.Request) (*alua.Result, error) {
	f.mu.Lock()
	p, ok := f.paths[pathID]
	if !ok {
		f.mu.Unlock()
		return nil, fmt.Errorf("fake array: unknown path %q", pathID)
	}
	p.calls++
	call := p.calls
	pgID := p.pgID
	linkUp := p.linkUp
	hold := p.hold
	holdCall := p.holdCall
	f.nextOrder++
	order := f.nextOrder
	select {
	case f.Started <- pathID:
	default:
	}
	f.mu.Unlock()

	if hold != nil && holdCall > 0 && call == holdCall {
		select {
		case <-hold:
		case <-ctx.Done():
			return nil, ctx.Err()
		}
	}

	f.mu.Lock()
	defer f.mu.Unlock()
	if !linkUp {
		return nil, alua.NewTransportError(pathID, "dispatch", fmt.Errorf("fake: link down"))
	}

	rec := dispatchLog{
		Order:   order,
		ReqID:   req.ID,
		Attempt: req.Attempt,
		PathID:  pathID,
		PGID:    pgID,
		PGState: f.pg[pgID],
		Op:      req.Op,
		LBA:     req.LBA,
		Call:    call,
		At:      time.Now(),
	}
	if req.Op == alua.OpWrite {
		rec.Data = append([]byte(nil), req.Data...)
		f.store[req.LBA] = append([]byte(nil), req.Data...)
	}
	f.Dispatches = append(f.Dispatches, rec)

	if f.DispatchError != nil {
		if err := f.DispatchError(pathID, call, req); err != nil {
			return nil, err
		}
	}

	out := &alua.Result{PathID: pathID, PGID: pgID}
	if req.Op == alua.OpRead {
		out.Data = append([]byte(nil), f.store[req.LBA]...)
	}
	return out, nil
}

func (f *FakeArray) Probe(_ context.Context, pathID string) error {
	f.mu.Lock()
	p, ok := f.paths[pathID]
	if !ok {
		f.mu.Unlock()
		return fmt.Errorf("fake array: unknown path %q", pathID)
	}
	p.probeCalls++
	call := p.probeCalls
	hook := f.ProbeError
	f.mu.Unlock()
	if hook != nil {
		return hook(pathID, call)
	}
	return nil
}

func (f *FakeArray) STPG(ctx context.Context, pgID int, want alua.State) error {
	f.mu.Lock()
	f.nextOrder++
	order := f.nextOrder
	f.STPGs = append(f.STPGs, stpgLog{Order: order, PGID: pgID, Want: want, At: time.Now()})

	if want == alua.StateOptimized {
		for pg, state := range f.pg {
			if state == alua.StateOptimized && pg != pgID {
				// The previous owner loses optimized ownership.
				f.pg[pg] = alua.StateNonOptimized
			}
		}
		f.pg[pgID] = alua.StateTransitioning
		delay := f.TransitionDelay
		f.mu.Unlock()

		if delay > 0 {
			select {
			case <-time.After(delay):
			case <-ctx.Done():
				return ctx.Err()
			}
		}

		f.mu.Lock()
		f.pg[pgID] = alua.StateOptimized
		f.mu.Unlock()
		return nil
	}

	f.pg[pgID] = want
	f.mu.Unlock()
	return nil
}

func (f *FakeArray) States(_ context.Context) (map[int]alua.State, error) {
	f.mu.Lock()
	defer f.mu.Unlock()
	out := make(map[int]alua.State, len(f.pg))
	for pgID, state := range f.pg {
		out[pgID] = state
	}
	return out, nil
}

func (f *FakeArray) snapshotDispatches() []dispatchLog {
	f.mu.Lock()
	defer f.mu.Unlock()
	return append([]dispatchLog(nil), f.Dispatches...)
}

func (f *FakeArray) snapshotSTPGs() []stpgLog {
	f.mu.Lock()
	defer f.mu.Unlock()
	return append([]stpgLog(nil), f.STPGs...)
}

// waitFor polls fn until it returns true or the timeout elapses.
func waitFor(t *testing.T, timeout time.Duration, fn func() bool, msg string) {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		if fn() {
			return
		}
		time.Sleep(2 * time.Millisecond)
	}
	t.Fatalf("waitFor timeout: %s", msg)
}

func writeRequest(id uint64, lba int64, payload string) *alua.Request {
	return &alua.Request{ID: id, Op: alua.OpWrite, LBA: lba, Length: 1, Data: []byte(payload)}
}

func addMustPath(t *testing.T, m *alua.Manager, cfg alua.PathConfig) {
	t.Helper()
	if err := m.AddPath(cfg); err != nil {
		t.Fatalf("AddPath(%s): %v", cfg.ID, err)
	}
}

// drainCompletedOrder non-blockingly collects EventCompleted request IDs in
// the manager's authoritative acknowledgment order.
func drainCompletedOrder(m *alua.Manager) []uint64 {
	var ids []uint64
	for {
		select {
		case ev := <-m.Events():
			if ev.Type == alua.EventCompleted {
				ids = append(ids, ev.RequestID)
			}
		default:
			return ids
		}
	}
}
