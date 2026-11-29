package cassandra

import (
	"context"
	"errors"
	"sync"
	"time"
)

// ErrNodeDown means the targeted replica is unavailable or the injected
// failure hook rejected the request.
var ErrNodeDown = errors.New("cassandra: replica is unavailable")

// Replica is an in-memory Cassandra node data store. Each partition key maps
// to one LWW-merged Row.
type Replica struct {
	address string

	mu   sync.RWMutex
	rows map[string]Row
}

func newReplica(address string) *Replica {
	return &Replica{address: address, rows: make(map[string]Row)}
}

func (r *Replica) read(key string) Row {
	r.mu.RLock()
	defer r.mu.RUnlock()
	row, ok := r.rows[key]
	if !ok {
		return Row{}
	}
	return row.Clone()
}

func (r *Replica) write(mutation Mutation) bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	row, ok := r.rows[mutation.Key]
	if !ok {
		row = make(Row)
		r.rows[mutation.Key] = row
	}
	return mutation.Apply(row)
}

// Snapshot returns a deep copy of the stored row for assertions.
func (r *Replica) Snapshot(key string) Row {
	return r.read(key)
}

// ReadResponse carries either a digest or a full row depending on the
// request kind.
type ReadResponse struct {
	Digest uint64
	Row    Row
	// Full distinguishes a data read from a digest read.
	Full bool
}

// Transport simulates the network between coordinator and replicas with
// injectable liveness, latency and failure behavior.
type Transport struct {
	clock Clock

	mu       sync.RWMutex
	replicas map[string]*Replica
	down     map[string]bool
	latency  func(address string) time.Duration
	fail     func(address, operation string) bool

	countMu   sync.Mutex
	reqCounts map[string]int
}

// NewTransport builds a transport with one empty replica per address.
func NewTransport(clock Clock, addresses []string) *Transport {
	if clock == nil {
		clock = RealClock{}
	}
	t := &Transport{
		clock:     clock,
		replicas:  make(map[string]*Replica, len(addresses)),
		down:      make(map[string]bool),
		reqCounts: make(map[string]int),
		latency:   func(string) time.Duration { return 0 },
		fail:      func(string, string) bool { return false },
	}
	for _, address := range addresses {
		t.replicas[address] = newReplica(address)
	}
	return t
}

// Replica returns the registered replica store.
func (t *Transport) Replica(address string) *Replica {
	t.mu.RLock()
	defer t.mu.RUnlock()
	return t.replicas[address]
}

// SetNodeDown marks a replica down (true) or back up (false).
func (t *Transport) SetNodeDown(address string, down bool) {
	t.mu.Lock()
	defer t.mu.Unlock()
	t.down[address] = down
}

// IsNodeDown reports the current liveness state.
func (t *Transport) IsNodeDown(address string) bool {
	t.mu.RLock()
	defer t.mu.RUnlock()
	return t.down[address]
}

// SetLatencyHook installs a function returning the simulated one-way latency
// for a node.
func (t *Transport) SetLatencyHook(hook func(address string) time.Duration) {
	if hook == nil {
		hook = func(string) time.Duration { return 0 }
	}
	t.mu.Lock()
	t.latency = hook
	t.mu.Unlock()
}

// SetFailureHook installs a predicate that can force a request to fail as if
// the node were down. operation is "read", "digest" or "write".
func (t *Transport) SetFailureHook(hook func(address, operation string) bool) {
	if hook == nil {
		hook = func(string, string) bool { return false }
	}
	t.mu.Lock()
	t.fail = hook
	t.mu.Unlock()
}

// RequestCount returns how many requests were issued to a replica.
func (t *Transport) RequestCount(address string) int {
	t.countMu.Lock()
	defer t.countMu.Unlock()
	return t.reqCounts[address]
}

func (t *Transport) record(address string) {
	t.countMu.Lock()
	t.reqCounts[address]++
	t.countMu.Unlock()
}

func (t *Transport) available(address, operation string) (*Replica, error) {
	t.mu.RLock()
	replica, ok := t.replicas[address]
	down := t.down[address]
	failed := t.fail(address, operation)
	latency := t.latency(address)
	t.mu.RUnlock()
	if !ok {
		return nil, errors.New("cassandra: unknown replica " + address)
	}
	if down || failed {
		return nil, ErrNodeDown
	}
	if latency > 0 {
		t.clock.Sleep(latency)
	}
	return replica, nil
}

func sleepCtx(ctx context.Context, clock Clock, delay time.Duration) error {
	if delay <= 0 {
		return ctx.Err()
	}
	if _, fake := clock.(*FakeClock); fake {
		clock.Sleep(delay)
		return ctx.Err()
	}
	timer := time.NewTimer(delay)
	defer timer.Stop()
	select {
	case <-ctx.Done():
		return ctx.Err()
	case <-timer.C:
		return nil
	}
}

// Read performs a data or digest read against one replica.
func (t *Transport) Read(ctx context.Context, address, key string, digest bool) (ReadResponse, error) {
	if err := ctx.Err(); err != nil {
		return ReadResponse{}, err
	}
	operation := "read"
	if digest {
		operation = "digest"
	}
	t.record(address)
	replica, err := t.available(address, operation)
	if err != nil {
		return ReadResponse{}, err
	}
	row := replica.read(key)
	resp := ReadResponse{Full: !digest, Row: row}
	if digest {
		resp.Digest = row.Digest()
		resp.Row = nil
	}
	return resp, nil
}

// Write applies a mutation to one replica.
func (t *Transport) Write(ctx context.Context, address string, mutation Mutation) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	t.record(address)
	replica, err := t.available(address, "write")
	if err != nil {
		return err
	}
	replica.write(mutation)
	return nil
}

// Snapshot exposes the stored row of a replica for test assertions.
func (t *Transport) Snapshot(address, key string) Row {
	t.mu.RLock()
	replica, ok := t.replicas[address]
	t.mu.RUnlock()
	if !ok {
		return nil
	}
	return replica.Snapshot(key)
}
