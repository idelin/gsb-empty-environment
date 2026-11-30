package ssilock

import (
	"testing"
	"time"
)

// The deferrable protocol must discard its initial snapshot while a
// read-write txn is active and take a fresh one once the landscape drains.
func TestDeferrableSnapshotRetakeInternal(t *testing.T) {
	e := NewEngine(DefaultConfig())
	rw := e.newTransactionLocked(false)

	done := make(chan *Transaction, 1)
	go func() {
		done <- e.BeginReadOnlyDeferrable()
	}()

	time.Sleep(30 * time.Millisecond)
	select {
	case <-done:
		t.Fatal("deferrable txn returned while a read-write txn was active")
	default:
	}

	if err := e.Commit(rw); err != nil {
		t.Fatal(err)
	}

	select {
	case ro := <-done:
		if !ro.safeSnapshot {
			t.Fatal("final snapshot must be marked safe")
		}
		if deferrableAttempts(ro) < 2 {
			t.Fatalf("expected at least one snapshot re-take, attempts=%d",
				deferrableAttempts(ro))
		}
		if len(ro.tupleLocks) != 0 || len(ro.pageLocks) != 0 || len(ro.relLocks) != 0 {
			t.Fatal("safe snapshot must own zero SIREAD locks")
		}
		if err := e.Commit(ro); err != nil {
			t.Fatal(err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("deferrable txn never resumed")
	}

	if err := e.checkInvariantsLocked(); err != nil {
		t.Fatal(err)
	}
}

// A safe snapshot can never appear on any conflict edge and therefore can
// never be selected as an abort victim, even amid heavy rw traffic.
func TestSafeSnapshotNoEdgesInternal(t *testing.T) {
	e := NewEngine(Config{MaxTupleLocksPerPage: 2, MaxPageLocksPerRel: 2})
	ro := e.BeginReadOnlyDeferrable()

	// Build a dangerous structure among three read-write txns; the safe
	// snapshot must remain untouched by all resulting edges/aborts.
	t1 := e.Begin()
	t2 := e.Begin()
	t3 := e.Begin()
	if err := e.ReadTuple(t1, 9, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.WriteTuple(t2, 9, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.ReadTuple(t2, 9, 1, 2); err != nil {
		t.Fatal(err)
	}
	if err := e.WriteTuple(t3, 9, 1, 2); err != nil {
		t.Fatal(err)
	}
	if t2.status != StatusAborted {
		t.Fatalf("expected pivot abort, got %s", t2.status)
	}
	if ro.status != StatusActive || !ro.safeSnapshot {
		t.Fatal("safe snapshot txn disturbed by danger arbitration")
	}
	if len(ro.inConflict) != 0 || len(ro.outConflict) != 0 {
		t.Fatalf("safe snapshot acquired conflict edges: in=%v out=%v",
			ro.inConflict, ro.outConflict)
	}
	for _, tx := range e.txns {
		if _, ok := tx.inConflict[ro.ID]; ok {
			t.Fatal("peer txn holds an edge pointing at the safe snapshot")
		}
		if _, ok := tx.outConflict[ro.ID]; ok {
			t.Fatal("peer txn holds an edge from the safe snapshot")
		}
	}
	if err := e.Commit(ro); err != nil {
		t.Fatalf("safe snapshot commit must always succeed: %v", err)
	}
	_ = e.Abort(t1)
	_ = e.Abort(t3)
	if err := e.checkInvariantsLocked(); err != nil {
		t.Fatal(err)
	}
}
