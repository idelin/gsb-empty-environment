package ssilock_test

import (
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"prescreen.local/ps-15aee66046/ssilock"
)

// With no active read-write txn, the deferrable snapshot is immediately safe,
// holds no locks and can never be aborted.
func TestSafeSnapshotImmediateAndLockFree(t *testing.T) {
	e := ssilock.NewEngine(ssilock.DefaultConfig())
	ro := e.BeginReadOnlyDeferrable()
	if !ro.SafeSnapshot() {
		t.Fatal("expected SAFE_SNAPSHOT")
	}
	if err := e.ReadTuple(ro, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.ReadPage(ro, 1, 2); err != nil {
		t.Fatal(err)
	}
	if err := e.ReadRelation(ro, 2); err != nil {
		t.Fatal(err)
	}
	if len(ro.TupleLocks()) != 0 || len(ro.PageLocks()) != 0 || len(ro.RelationLocks()) != 0 {
		t.Fatal("safe snapshot must allocate zero SIREAD locks")
	}
	if s := e.Stats(); s.TupleLocks != 0 || s.PageLocks != 0 || s.RelationLocks != 0 {
		t.Fatalf("engine lock tables must stay empty: %+v", s)
	}
	if err := e.Commit(ro); err != nil {
		t.Fatalf("safe snapshot commit: %v", err)
	}
}

// The deferrable txn blocks while a pivot-capable read-write txn is active,
// then acquires a safe snapshot once the landscape drains.
func TestSafeSnapshotWaitsForReadWrite(t *testing.T) {
	e := ssilock.NewEngine(ssilock.DefaultConfig())
	rw := e.Begin()
	if err := e.WriteTuple(rw, 1, 1, 1); err != nil {
		t.Fatal(err)
	}

	done := make(chan *ssilock.Transaction, 1)
	go func() {
		done <- e.BeginReadOnlyDeferrable()
	}()

	select {
	case <-done:
		t.Fatal("deferrable snapshot returned while read-write txn active")
	case <-time.After(50 * time.Millisecond):
	}

	if err := e.Commit(rw); err != nil {
		t.Fatal(err)
	}
	select {
	case ro := <-done:
		if !ro.SafeSnapshot() {
			t.Fatal("expected SAFE_SNAPSHOT after wait")
		}
		if err := e.Commit(ro); err != nil {
			t.Fatal(err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("deferrable snapshot never unblocked")
	}
}

// Under heavy concurrent write-skew traffic, a safe-snapshot read-only txn
// commits without error, takes no locks and appears on no conflict edge.
func TestSafeSnapshotNeverAbortedUnderLoad(t *testing.T) {
	e := ssilock.NewEngine(ssilock.Config{MaxTupleLocksPerPage: 2, MaxPageLocksPerRel: 4})

	const writers = 8
	const rounds = 40
	var wg sync.WaitGroup

	for w := 0; w < writers; w++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < rounds; i++ {
				tx := e.Begin()
				_ = e.ReadTuple(tx, ssilock.RelationID(1), ssilock.PageID(i%4), ssilock.TupleID(i%8))
				_ = e.ReadTuple(tx, ssilock.RelationID(1), ssilock.PageID((i+1)%4), ssilock.TupleID((i+3)%8))
				err := e.WriteTuple(tx, ssilock.RelationID(1), ssilock.PageID(i%4), ssilock.TupleID((i+1)%8))
				if err == nil {
					err = e.Commit(tx)
				}
				if err != nil {
					_ = e.Abort(tx)
				}
			}
		}()
	}

	ro := e.BeginReadOnlyDeferrable()
	for i := 0; i < 200; i++ {
		if err := e.ReadTuple(ro, ssilock.RelationID(1), ssilock.PageID(i%4), ssilock.TupleID(i%8)); err != nil {
			t.Fatalf("safe snapshot read: %v", err)
		}
		if err := e.ReadRelation(ro, ssilock.RelationID(i%3)); err != nil {
			t.Fatalf("safe snapshot relation read: %v", err)
		}
	}
	if err := e.Commit(ro); err != nil {
		t.Fatalf("safe snapshot must never abort: %v", err)
	}
	if len(ro.TupleLocks()) != 0 || len(ro.PageLocks()) != 0 || len(ro.RelationLocks()) != 0 {
		t.Fatal("safe snapshot allocated SIREAD locks")
	}
	wg.Wait()

	// Once every writer drained, all retained state must be GC'd and no edge
	// may reference the safe-snapshot transaction.
	s := e.Stats()
	if s.ActiveTxns != 0 {
		t.Fatalf("writers did not drain: %+v", s)
	}
	if s.TupleLocks != 0 || s.PageLocks != 0 || s.RelationLocks != 0 || s.Edges != 0 {
		t.Fatalf("state leaked after drain: %+v", s)
	}
}

// Concurrent write-skew workload with tiny thresholds: escalations happen
// constantly, yet exactly one of every conflicting pair commits while the
// other receives SQLSTATE 40001, and no state leaks after the drain.
func TestConcurrentWriteSkewWithEscalationRace(t *testing.T) {
	e := ssilock.NewEngine(ssilock.Config{MaxTupleLocksPerPage: 1, MaxPageLocksPerRel: 1})

	const iterations = 300
	var committed, aborted int64
	var totalWg sync.WaitGroup

	for i := 0; i < iterations; i++ {
		rel := ssilock.RelationID(i + 1) // isolated relation per pair
		t1 := e.Begin()
		t2 := e.Begin()
		// Two-phase barriers force both goroutines to finish all reads
		// (driving escalation) before either writes, and to finish the pair
		// before the next iteration starts. This guarantees genuine
		// interleaving regardless of mutex scheduling.
		var readsWg, pairWg sync.WaitGroup
		readsWg.Add(2)
		pairWg.Add(2)
		totalWg.Add(2)
		run := func(tx *ssilock.Transaction, ownBase, otherBase ssilock.TupleID, readsBarrier chan struct{}) {
			defer totalWg.Done()
			defer pairWg.Done()
			for p := ssilock.PageID(0); p < 3; p++ {
				for x := ssilock.TupleID(0); x < 3; x++ {
					if err := e.ReadTuple(tx, rel, p, ownBase+x); err != nil {
						_ = e.Abort(tx)
						readsWg.Done()
						<-readsBarrier
						return
					}
				}
			}
			readsWg.Done()
			<-readsBarrier // both txns hold their escalated read locks
			if err := e.WriteTuple(tx, rel, 0, otherBase); err != nil {
				_ = e.Abort(tx)
				atomic.AddInt64(&aborted, 1)
				return
			}
			if err := e.Commit(tx); err != nil {
				_ = e.Abort(tx)
				atomic.AddInt64(&aborted, 1)
				return
			}
			atomic.AddInt64(&committed, 1)
		}
		base := ssilock.TupleID(i*100 + 10)
		barrier := make(chan struct{})
		go run(t1, base, base+30, barrier)
		go run(t2, base+30, base, barrier)
		readsWg.Wait()
		close(barrier)
		pairWg.Wait()
	}
	totalWg.Wait()

	if committed+aborted != int64(2*iterations) {
		t.Fatalf("txn accounting mismatch: committed=%d aborted=%d", committed, aborted)
	}
	if committed != int64(iterations) || aborted != int64(iterations) {
		t.Fatalf("want exactly one commit and one abort per pair: committed=%d aborted=%d",
			committed, aborted)
	}
	s := e.Stats()
	if s.TupleEscalations == 0 || s.PageEscalations == 0 {
		t.Fatalf("expected escalations under tiny thresholds: %+v", s)
	}
	if s.TupleLocks != 0 || s.PageLocks != 0 || s.RelationLocks != 0 ||
		s.Edges != 0 || s.ActiveTxns != 0 || s.FinishedTxns != 0 {
		t.Fatalf("engine state leaked after concurrent drain: %+v", s)
	}
	if err := e.CheckInvariants(); err != nil {
		t.Fatal(err)
	}
}

// Unstructured hammer: mixed read-write, read-only and deferrable txns on a
// shared key space, asserting race-freedom and lock-table consistency.
func TestMixedWorkloadHammerRace(t *testing.T) {
	e := ssilock.NewEngine(ssilock.Config{MaxTupleLocksPerPage: 4, MaxPageLocksPerRel: 4})
	const goroutines = 8
	const duration = 250 * time.Millisecond

	var wg sync.WaitGroup
	deadline := time.Now().Add(duration)
	for g := 0; g < goroutines; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			for time.Now().Before(deadline) {
				switch g % 4 {
				case 0:
					ro := e.BeginReadOnlyDeferrable()
					_ = e.ReadTuple(ro, ssilock.RelationID(g%3), ssilock.PageID(g), ssilock.TupleID(g))
					_ = e.Commit(ro)
				case 1:
					ro := e.BeginReadOnly()
					_ = e.ReadTuple(ro, ssilock.RelationID(g%3), ssilock.PageID(g%2), ssilock.TupleID(g%5))
					_ = e.Commit(ro)
				default:
					tx := e.Begin()
					rel := ssilock.RelationID(g % 3)
					_ = e.ReadTuple(tx, rel, ssilock.PageID(g%2), ssilock.TupleID(g%5))
					err := e.WriteTuple(tx, rel, ssilock.PageID(g%2), ssilock.TupleID((g+1)%5))
					if err != nil {
						_ = e.Abort(tx)
					} else if err := e.Commit(tx); err != nil {
						_ = e.Abort(tx)
					}
				}
			}
		}(g)
	}
	wg.Wait()
	if err := e.CheckInvariants(); err != nil {
		t.Fatal(err)
	}
	s := e.Stats()
	if s.ActiveTxns != 0 || s.TupleLocks != 0 || s.PageLocks != 0 ||
		s.RelationLocks != 0 || s.Edges != 0 || s.FinishedTxns != 0 {
		t.Fatalf("state leaked after hammer: %+v", s)
	}
}
