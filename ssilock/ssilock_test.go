package ssilock_test

import (
	"errors"
	"testing"

	"prescreen.local/ps-15aee66046/ssilock"
)

func isSerializationErr(t *testing.T, err error) {
	t.Helper()
	if !errors.Is(err, ssilock.ErrSerializationFailure) {
		t.Fatalf("want serialization failure, got %v", err)
	}
}

// Tuple-level readers conflict with a tuple writer: edge reader -> writer.
func TestTupleAncestorConflict(t *testing.T) {
	e := ssilock.NewEngine(ssilock.DefaultConfig())
	reader := e.Begin()
	writer := e.Begin()
	if err := e.ReadTuple(reader, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.WriteTuple(writer, 1, 1, 1); err != nil {
		t.Fatalf("single edge must not abort: %v", err)
	}
	if len(reader.OutConflicts()) != 1 || len(writer.InConflicts()) != 1 {
		t.Fatalf("rw edge missing: out=%v in=%v", reader.OutConflicts(), writer.InConflicts())
	}
	if err := e.Commit(reader); err != nil {
		t.Fatal(err)
	}
	if err := e.Commit(writer); err != nil {
		t.Fatal(err)
	}
}

// After tuple->page escalation, a writer to a different tuple on the same
// page must still detect the reader via the page ancestor.
func TestEscalatedPageLockStillConflicts(t *testing.T) {
	e := ssilock.NewEngine(ssilock.Config{MaxTupleLocksPerPage: 1, MaxPageLocksPerRel: 128})
	reader := e.Begin()
	for i := ssilock.TupleID(1); i <= 3; i++ {
		if err := e.ReadTuple(reader, 1, 1, i); err != nil {
			t.Fatal(err)
		}
	}
	if len(reader.TupleLocks()) != 0 || len(reader.PageLocks()) != 1 {
		t.Fatalf("expected page escalation, tuples=%d pages=%d", len(reader.TupleLocks()), len(reader.PageLocks()))
	}
	writer := e.Begin()
	if err := e.WriteTuple(writer, 1, 1, 99); err != nil {
		t.Fatalf("single edge: %v", err)
	}
	if len(writer.InConflicts()) != 1 {
		t.Fatal("page-level ancestor conflict not detected")
	}
	_ = e.Abort(writer)
	_ = e.Abort(reader)
}

// After page->relation escalation, a write to an untouched page is caught via
// the relation ancestor.
func TestEscalatedRelationLockStillConflicts(t *testing.T) {
	e := ssilock.NewEngine(ssilock.Config{MaxTupleLocksPerPage: 128, MaxPageLocksPerRel: 1})
	reader := e.Begin()
	for p := ssilock.PageID(1); p <= 3; p++ {
		if err := e.ReadPage(reader, 1, p); err != nil {
			t.Fatal(err)
		}
	}
	if len(reader.RelationLocks()) != 1 || len(reader.PageLocks()) != 0 {
		t.Fatalf("expected relation escalation, rels=%v pages=%d", reader.RelationLocks(), len(reader.PageLocks()))
	}
	writer := e.Begin()
	if err := e.WriteTuple(writer, 1, 77, 77); err != nil {
		t.Fatalf("single edge: %v", err)
	}
	if len(writer.InConflicts()) != 1 {
		t.Fatal("relation-level ancestor conflict not detected")
	}
	_ = e.Abort(writer)
	_ = e.Abort(reader)
}

// Classic two-transaction write skew: each reads the other's write set.
// T1 -> T2 and T2 -> T1 edges make both endpoints pivots; one must abort.
func TestWriteSkewTwoTransactions(t *testing.T) {
	e := ssilock.NewEngine(ssilock.DefaultConfig())
	t1 := e.Begin()
	t2 := e.Begin()
	if err := e.ReadTuple(t1, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.ReadTuple(t2, 1, 1, 2); err != nil {
		t.Fatal(err)
	}
	if err := e.WriteTuple(t2, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.WriteTuple(t1, 1, 1, 2); err != nil {
		t.Fatal(err)
	}
	err1 := e.Commit(t1)
	err2 := e.Commit(t2)
	if (err1 == nil) == (err2 == nil) {
		t.Fatalf("exactly one txn must survive: err1=%v err2=%v", err1, err2)
	}
	if err1 != nil {
		isSerializationErr(t, err1)
	}
	if err2 != nil {
		isSerializationErr(t, err2)
	}
}

// T1 -rw-> T2 -rw-> T3 with T3 committing first: T3 cannot be undone, so the
// pivot T2 is the abort victim.
func TestDangerT3CommitsFirstPivotAborted(t *testing.T) {
	e := ssilock.NewEngine(ssilock.DefaultConfig())
	t1 := e.Begin()
	t2 := e.Begin()
	t3 := e.Begin()

	// t1 reads tuple A; t2 writes A -> edge t1 -> t2.
	if err := e.ReadTuple(t1, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.WriteTuple(t2, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	// t2 reads tuple B; t3 writes B -> edge t2 -> t3; danger structure closes.
	if err := e.ReadTuple(t2, 1, 1, 2); err != nil {
		t.Fatal(err)
	}
	if err := e.WriteTuple(t3, 1, 1, 2); err != nil {
		t.Fatal(err)
	}
	if t2.TxnStatus() != ssilock.StatusAborted {
		t.Fatalf("pivot t2 should be aborted, status=%s", t2.TxnStatus())
	}
	if t3.TxnStatus() != ssilock.StatusActive {
		t.Fatal("t3 must stay active so it can commit first")
	}
	if err := e.Commit(t3); err != nil {
		t.Fatalf("t3 commit: %v", err)
	}
	isSerializationErr(t, e.Commit(t2))
	if err := e.Commit(t1); err != nil {
		t.Fatalf("t1 commit: %v", err)
	}
}

// A committed reader's retained locks still flag a later concurrent writer,
// proving committed locks are not released prematurely.
func TestCommittedLocksStillDetectConflict(t *testing.T) {
	e := ssilock.NewEngine(ssilock.DefaultConfig())
	holder := e.Begin() // stays active to hold back the watermark
	reader := e.Begin()
	if err := e.ReadTuple(reader, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.Commit(reader); err != nil {
		t.Fatal(err)
	}
	writer := e.Begin()
	if err := e.WriteTuple(writer, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	if len(writer.InConflicts()) != 1 {
		t.Fatal("retained committed SIREAD lock failed to detect rw conflict")
	}
	_ = e.Abort(writer)
	_ = e.Abort(holder)
}

// Non-overlapping transactions never get edges and never abort.
func TestNonConcurrentNoConflict(t *testing.T) {
	e := ssilock.NewEngine(ssilock.DefaultConfig())
	t1 := e.Begin()
	if err := e.ReadTuple(t1, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.Commit(t1); err != nil {
		t.Fatal(err)
	}
	t2 := e.Begin() // starts after t1 fully finished and was GC'd
	if err := e.WriteTuple(t2, 1, 1, 1); err != nil {
		t.Fatalf("non-concurrent write must be clean: %v", err)
	}
	if err := e.Commit(t2); err != nil {
		t.Fatal(err)
	}
	if s := e.Stats(); s.Edges != 0 || s.FinishedTxns != 0 || s.TupleLocks != 0 {
		t.Fatalf("retained state leaked: %+v", s)
	}
}

// Abort removes the doomed txn's locks and all of its edges; the survivor
// must not be falsely accused by the vanished conflict.
func TestAbortCleanupNoFalsePositive(t *testing.T) {
	e := ssilock.NewEngine(ssilock.DefaultConfig())
	victim := e.Begin()
	survivor := e.Begin()
	if err := e.ReadTuple(victim, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.WriteTuple(survivor, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	if len(survivor.InConflicts()) != 1 || len(victim.OutConflicts()) != 1 {
		t.Fatal("edge setup failed")
	}
	if err := e.Abort(victim); err != nil {
		t.Fatal(err)
	}
	if len(survivor.InConflicts()) != 0 || len(survivor.OutConflicts()) != 0 {
		t.Fatalf("abort did not clear edges on survivor: in=%v out=%v",
			survivor.InConflicts(), survivor.OutConflicts())
	}
	if s := e.Stats(); s.TupleLocks != 0 {
		t.Fatalf("aborted txn left predicate locks: %+v", s)
	}
	// Survivor now runs a conflicting-looking pattern alone; it must commit.
	other := e.Begin()
	if err := e.ReadTuple(other, 2, 2, 2); err != nil {
		t.Fatal(err)
	}
	if err := e.WriteTuple(survivor, 2, 2, 2); err != nil {
		t.Fatal(err)
	}
	if err := e.Commit(survivor); err != nil {
		t.Fatalf("survivor falsely aborted: %v", err)
	}
	_ = e.Abort(other)
}

// A regular read-only txn still takes SIREAD locks and can be an abort victim.
func TestReadOnlyNonDeferrableParticipates(t *testing.T) {
	e := ssilock.NewEngine(ssilock.DefaultConfig())
	ro := e.BeginReadOnly()
	rw := e.Begin()
	if err := e.ReadTuple(ro, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.WriteTuple(rw, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.WriteTuple(ro, 1, 1, 1); !errors.Is(err, ssilock.ErrReadOnly) {
		t.Fatalf("want ErrReadOnly, got %v", err)
	}
	_ = e.Abort(rw)
	_ = e.Abort(ro)
}

// Read-only T1 participates as the head of a three-node anti-dependency
// chain; arbitration must abort an active read-write peer and leave the
// already-committed T3 intact.
func TestDangerStructureWithReadOnlyHead(t *testing.T) {
	e := ssilock.NewEngine(ssilock.DefaultConfig())
	t1 := e.BeginReadOnly()
	t2 := e.Begin()
	t3 := e.Begin()

	if err := e.ReadTuple(t1, 5, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.WriteTuple(t2, 5, 1, 1); err != nil { // edge t1 -> t2
		t.Fatal(err)
	}
	if err := e.ReadTuple(t2, 5, 1, 2); err != nil {
		t.Fatal(err)
	}
	if err := e.WriteTuple(t3, 5, 1, 2); err != nil { // edge t2 -> t3
		t.Fatal(err)
	}
	// t2 is the active read-write pivot and is the cheapest victim.
	if t2.TxnStatus() != ssilock.StatusAborted {
		t.Fatalf("pivot t2 should be aborted, got %s", t2.TxnStatus())
	}
	if t1.TxnStatus() != ssilock.StatusActive {
		t.Fatal("read-only t1 must not be the preferred victim")
	}
	if t3.TxnStatus() != ssilock.StatusActive {
		t.Fatal("t3 must remain active")
	}
	if err := e.Commit(t3); err != nil {
		t.Fatalf("t3 commit: %v", err)
	}
	if err := e.Commit(t1); err != nil {
		t.Fatalf("read-only t1 commit: %v", err)
	}
	isSerializationErr(t, e.Commit(t2))
}

// Repeated begin/commit cycles must return every lock, edge and txn entry to
// the pool once the active set drains, proving no memory leak across the
// watermark-driven delayed reclaim path.
func TestLongRunningMemoryReclaim(t *testing.T) {
	e := ssilock.NewEngine(ssilock.Config{MaxTupleLocksPerPage: 3, MaxPageLocksPerRel: 3})
	for cycle := 0; cycle < 200; cycle++ {
		holder := e.Begin() // keeps the watermark back inside the cycle
		for tx := 0; tx < 6; tx++ {
			txn := e.Begin()
			for p := ssilock.PageID(0); p < 4; p++ {
				for x := ssilock.TupleID(0); x < 4; x++ {
					if err := e.ReadTuple(txn, ssilock.RelationID(cycle%7+1), p, x); err != nil {
						t.Fatal(err)
					}
				}
			}
			if err := e.WriteTuple(txn, ssilock.RelationID(cycle%7+1), 0, ssilock.TupleID(tx)); err != nil {
				_ = e.Abort(txn)
				continue
			}
			if err := e.Commit(txn); err != nil {
				_ = e.Abort(txn)
			}
		}
		if err := e.CheckInvariants(); err != nil {
			t.Fatalf("cycle %d invariants: %v", cycle, err)
		}
		if err := e.Commit(holder); err != nil {
			t.Fatal(err)
		}
	}
	s := e.Stats()
	if s.ActiveTxns != 0 || s.FinishedTxns != 0 || s.TupleLocks != 0 ||
		s.PageLocks != 0 || s.RelationLocks != 0 || s.Edges != 0 {
		t.Fatalf("retained state leaked across cycles: %+v", s)
	}
}
