package ssilock

import "testing"

func deferrableAttempts(t *Transaction) uint64 { return t.deferrableAttempts }

func TestEscalationThresholdsInternal(t *testing.T) {
	e := NewEngine(Config{MaxTupleLocksPerPage: 2, MaxPageLocksPerRel: 2})
	tx := e.Begin()
	rel, page := RelationID(1), PageID(7)

	for i := TupleID(1); i <= 2; i++ {
		if err := e.ReadTuple(tx, rel, page, i); err != nil {
			t.Fatalf("ReadTuple: %v", err)
		}
	}
	if len(tx.tupleLocks) != 2 || len(tx.pageLocks) != 0 {
		t.Fatalf("expected 2 tuple locks, got tuples=%d pages=%d", len(tx.tupleLocks), len(tx.pageLocks))
	}
	// Third tuple lock crosses the strictly-greater threshold -> atomic fold.
	if err := e.ReadTuple(tx, rel, page, 3); err != nil {
		t.Fatalf("ReadTuple escalate: %v", err)
	}
	if len(tx.tupleLocks) != 0 {
		t.Fatalf("tuple locks not released after escalation: %d", len(tx.tupleLocks))
	}
	if _, ok := tx.pageLocks[PageKey{Rel: rel, Page: page}]; !ok {
		t.Fatalf("page lock missing after tuple->page escalation")
	}
	if e.tupleEscalations != 1 {
		t.Fatalf("tuple escalations = %d, want 1", e.tupleEscalations)
	}
	if _, ok := e.tupleLocks[TupleKey{Rel: rel, Page: page, Tuple: 1}]; ok {
		t.Fatalf("global tuple lock table still contains folded lock")
	}

	// Three distinct pages cross the page threshold -> relation escalation.
	for p := PageID(8); p <= 10; p++ {
		if err := e.ReadPage(tx, rel, p); err != nil {
			t.Fatalf("ReadPage: %v", err)
		}
	}
	if _, ok := tx.relLocks[rel]; !ok {
		t.Fatalf("relation lock missing after page->relation escalation")
	}
	if len(tx.pageLocks) != 0 || len(tx.tupleLocks) != 0 {
		t.Fatalf("fine locks not released after relation escalation")
	}
	if e.pageEscalations != 1 {
		t.Fatalf("page escalations = %d, want 1", e.pageEscalations)
	}

	// Relation coverage: further reads allocate nothing new.
	if err := e.ReadTuple(tx, rel, PageID(99), TupleID(1)); err != nil {
		t.Fatalf("covered ReadTuple: %v", err)
	}
	if len(e.tupleLocks) != 0 || len(e.pageLocks) != 0 {
		t.Fatalf("coarser relation lock must suppress finer allocations")
	}
	if err := e.Commit(tx); err != nil {
		t.Fatalf("commit: %v", err)
	}
	if err := e.checkInvariantsLocked(); err != nil {
		t.Fatalf("invariants: %v", err)
	}
}

func TestDelayedReclaimInternal(t *testing.T) {
	e := NewEngine(DefaultConfig())
	oldest := e.Begin()
	committer := e.Begin()
	if err := e.ReadTuple(committer, 1, 1, 1); err != nil {
		t.Fatal(err)
	}
	if err := e.Commit(committer); err != nil {
		t.Fatal(err)
	}
	// Committed lock must survive while oldest is active.
	if _, ok := e.txns[committer.ID]; !ok {
		t.Fatal("committed txn entry reclaimed too early")
	}
	if len(e.tupleLocks) != 1 {
		t.Fatal("committed SIREAD lock released too early")
	}
	if err := e.Commit(oldest); err != nil {
		t.Fatal(err)
	}
	// No active txns remain: watermark passes every endSeq and GC sweeps all.
	if len(e.txns) != 0 || len(e.tupleLocks) != 0 {
		t.Fatalf("GC failed: txns=%d tupleLocks=%d", len(e.txns), len(e.tupleLocks))
	}
	if err := e.checkInvariantsLocked(); err != nil {
		t.Fatalf("invariants: %v", err)
	}
}
