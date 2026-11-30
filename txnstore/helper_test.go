package txnstore

import (
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-3799ff84aa/hlc"
)

const testMaxOffset = 100 * time.Millisecond

type manualClock struct {
	mu sync.Mutex
	t  time.Time
}

func (m *manualClock) now() time.Time {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.t
}

func (m *manualClock) advance(d time.Duration) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.t = m.t.Add(d)
}

func newTestEngine(t *testing.T, async bool) (*Engine, *manualClock) {
	t.Helper()
	mc := &manualClock{t: time.Unix(0, 1_000_000_000)}
	clock := hlc.NewClock(testMaxOffset, hlc.WithWallClock(mc.now))
	return NewEngine(Config{
		MaxOffset:    testMaxOffset,
		HLC:          clock,
		AsyncCleanup: async,
	}), mc
}

func mustBegin(t *testing.T, e *Engine, id TxnID, node NodeID, prio int32) *Transaction {
	t.Helper()
	txn, err := e.BeginTxn(id, node, prio)
	if err != nil {
		t.Fatalf("begin txn %s: %v", id, err)
	}
	return txn
}

func waitUntil(t *testing.T, timeout time.Duration, fn func() bool) {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		if fn() {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("condition not met within %s", timeout)
}

func (e *Engine) outgoingEdges(id TxnID) []TxnID {
	e.mu.Lock()
	defer e.mu.Unlock()
	return sortedNeighbors(e.waitFor[id])
}
