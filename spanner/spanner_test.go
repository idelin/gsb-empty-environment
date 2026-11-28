package spanner

import (
	"testing"
	"time"
)

// newTestDB builds a DB with the given shards, each backed by its own
// StableLog (returned for restart simulation).
func newTestDB(clock *VirtualClock, shardIDs ...string) (*DB, map[string]*StableLog) {
	db := NewDB(clock, NewCoordLog())
	logs := make(map[string]*StableLog, len(shardIDs))
	for _, id := range shardIDs {
		logs[id] = NewStableLog()
		db.AddShard(NewShard(id, clock, logs[id]))
	}
	return db, logs
}

// routeBy returns a static key -> shard router.
func routeBy(m map[string]string) func(string) string {
	return func(key string) string { return m[key] }
}

// mustBlock asserts that nothing is received on ch for a short window.
func mustBlock[T any](t *testing.T, ch <-chan T, what string) {
	t.Helper()
	select {
	case v := <-ch:
		t.Fatalf("%s: expected to block, but completed with %v", what, v)
	case <-time.After(50 * time.Millisecond):
	}
}

// mustReceive asserts that ch yields within a timeout.
func mustReceive[T any](t *testing.T, ch <-chan T, what string) T {
	t.Helper()
	select {
	case v := <-ch:
		return v
	case <-time.After(5 * time.Second):
		t.Fatalf("%s: expected to complete, but blocked", what)
		var zero T
		return zero
	}
}

// advanceUntilDone advances the clock until done fires (e.g. to push a
// commit through Commit Wait) and returns the received result.
func advanceUntilDone(c *VirtualClock, done chan error) error {
	for {
		select {
		case err := <-done:
			return err
		default:
		}
		c.Advance(5)
		time.Sleep(time.Millisecond)
	}
}
