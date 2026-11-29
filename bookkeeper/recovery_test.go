package bookkeeper_test

import (
	"errors"
	"fmt"
	"testing"

	bk "prescreen.local/ps-2883f0ad71/bookkeeper"
)

// When the tail cannot be determined (no readable copy and fewer than
// Qw-Qa+1 explicit NoSuchEntry answers because the replicas crashed),
// recovery must refuse to close the ledger rather than truncate an
// entry that was already acknowledged to the client.
func TestRecoveryRefusesToTruncateUndecidableTail(t *testing.T) {
	store, pool, bookies := newCluster(3)
	w, err := bk.NewWriter(store, pool, ensemble(bookies, 0, 1, 2), 3, 2)
	if err != nil {
		t.Fatal(err)
	}
	id := w.ID()
	for i := 0; i < 3; i++ {
		mustAdd(t, w, fmt.Sprintf("entry-%d", i))
	}

	// Entry 3 reached an ack quorum (2 of 3 copies) but the writer
	// crashed before advancing/piggybacking LAC. Then both replica
	// holders crash after being fenced.
	if err := bookies[1].AddEntry(id, 3, 2, []byte("entry-3")); err != nil {
		t.Fatal(err)
	}
	if err := bookies[2].AddEntry(id, 3, 2, []byte("entry-3")); err != nil {
		t.Fatal(err)
	}
	bookies[1].AfterFence = func() { bookies[1].SetDown(true) }
	bookies[2].AfterFence = func() { bookies[2].SetDown(true) }

	last, err := bk.RecoverLedger(store, pool, id)
	if !errors.Is(err, bk.ErrUndecidable) {
		t.Fatalf("recovery err = %v, want ErrUndecidable", err)
	}
	if last != -1 {
		t.Fatalf("recovery returned lastEntryID %d on undecidable tail", last)
	}
	meta, err := store.Read(id)
	if err != nil {
		t.Fatal(err)
	}
	if meta.State == bk.StateClosed {
		t.Fatal("ledger was closed despite an undecidable tail: confirmed data would be truncated")
	}

	// Once a replica holder returns, recovery completes and preserves
	// entry 3 instead of truncating it.
	bookies[1].AfterFence = nil
	bookies[2].AfterFence = nil
	bookies[1].SetDown(false)
	bookies[2].SetDown(false)
	last, err = bk.RecoverLedger(store, pool, id)
	if err != nil {
		t.Fatal(err)
	}
	if last != 3 {
		t.Fatalf("recovered lastEntryID = %d, want 3 (entry 3 must not be truncated)", last)
	}
	if _, err := bookies[0].ReadEntry(id, 3); err != nil {
		t.Fatalf("entry 3 was not backfilled to b0: %v", err)
	}
}

// Recovery restores under-replicated entries to the full write quorum
// and seals the tail at the last existing entry.
func TestRecoveryBackfillsToFullWriteQuorum(t *testing.T) {
	store, pool, bookies := newCluster(3)
	w, err := bk.NewWriter(store, pool, ensemble(bookies, 0, 1, 2), 3, 2)
	if err != nil {
		t.Fatal(err)
	}
	id := w.ID()
	for i := 0; i < 3; i++ {
		mustAdd(t, w, fmt.Sprintf("entry-%d", i))
	}

	// The writer confirms at Qa acks; wait until the remaining copies
	// of entries 0..2 have landed on all Qw bookies. Recovery only
	// repairs entries beyond the known LAC, so the confirmed prefix
	// must be fully replicated before we snapshot expectations.
	waitFor(t, "entries 0..2 fully replicated", func() bool {
		for eid := int64(0); eid < 3; eid++ {
			for j := 0; j < 3; j++ {
				if _, err := bookies[j].ReadEntry(id, eid); err != nil {
					return false
				}
			}
		}
		return true
	})

	// Entry 3: acknowledged (Qa=2 copies) but never reached Qw=3.
	// Entry 4: a single stray copy, never acknowledged.
	if err := bookies[0].AddEntry(id, 3, 2, []byte("entry-3")); err != nil {
		t.Fatal(err)
	}
	if err := bookies[1].AddEntry(id, 3, 2, []byte("entry-3")); err != nil {
		t.Fatal(err)
	}
	if err := bookies[2].AddEntry(id, 4, 2, []byte("entry-4")); err != nil {
		t.Fatal(err)
	}

	last, err := bk.RecoverLedger(store, pool, id)
	if err != nil {
		t.Fatal(err)
	}
	if last != 4 {
		t.Fatalf("recovered lastEntryID = %d, want 4", last)
	}

	// Every entry of the sealed tail now exists on all Qw bookies.
	for eid := int64(0); eid <= 4; eid++ {
		for j := 0; j < 3; j++ {
			data, err := bookies[j].ReadEntry(id, eid)
			if err != nil {
				t.Fatalf("entry %d missing on bookie b%d after recovery: %v", eid, j, err)
			}
			if want := fmt.Sprintf("entry-%d", eid); string(data) != want {
				t.Fatalf("entry %d on b%d = %q, want %q", eid, j, data, want)
			}
		}
	}

	meta, err := store.Read(id)
	if err != nil {
		t.Fatal(err)
	}
	if meta.State != bk.StateClosed || meta.LastEntryID != 4 {
		t.Fatalf("metadata = %v lastEntry=%d, want CLOSED lastEntry=4", meta.State, meta.LastEntryID)
	}

	// Recovery of an already-closed ledger is a no-op.
	again, err := bk.RecoverLedger(store, pool, id)
	if err != nil || again != 4 {
		t.Fatalf("re-recovery = %d, %v; want 4, nil", again, err)
	}

	r, err := bk.OpenReader(store, pool, id)
	if err != nil {
		t.Fatal(err)
	}
	for eid := int64(0); eid <= 4; eid++ {
		if _, err := r.Read(eid); err != nil {
			t.Fatalf("read recovered entry %d: %v", eid, err)
		}
	}
	if _, err := r.Read(5); !errors.Is(err, bk.ErrNoSuchEntry) {
		t.Fatalf("read past sealed tail: %v, want ErrNoSuchEntry", err)
	}
}

// Recovery cannot start safely when too few bookies of a write quorum
// can be fenced (Qw-Qa+1 pigeonhole coverage violated).
func TestRecoveryAbortsWhenFenceCoverageInsufficient(t *testing.T) {
	store, pool, bookies := newCluster(3)
	w, err := bk.NewWriter(store, pool, ensemble(bookies, 0, 1, 2), 3, 2)
	if err != nil {
		t.Fatal(err)
	}
	id := w.ID()
	for i := 0; i < 3; i++ {
		mustAdd(t, w, fmt.Sprintf("entry-%d", i))
	}

	// Two of three bookies are down: only 1 of the required
	// Qw-Qa+1 = 2 bookies per write quorum can be fenced.
	bookies[1].SetDown(true)
	bookies[2].SetDown(true)
	if _, err := bk.RecoverLedger(store, pool, id); !errors.Is(err, bk.ErrUndecidable) {
		t.Fatalf("recovery err = %v, want ErrUndecidable", err)
	}
	meta, err := store.Read(id)
	if err != nil {
		t.Fatal(err)
	}
	if meta.State == bk.StateClosed {
		t.Fatal("ledger closed despite insufficient fence coverage")
	}
}

// The metadata store enforces versioned CAS semantics.
func TestMetadataStoreCAS(t *testing.T) {
	store := bk.NewInMemoryMetadataStore()
	meta, err := store.Create(&bk.LedgerMetadata{
		EnsembleSize: 3,
		WriteQuorum:  2,
		AckQuorum:    2,
		State:        bk.StateOpen,
		LastEntryID:  -1,
		Fragments:    []bk.Fragment{{FirstEntryID: 0, Ensemble: []bk.BookieID{"b0", "b1", "b2"}}},
	})
	if err != nil {
		t.Fatal(err)
	}
	if meta.Version != 0 {
		t.Fatalf("initial version = %d, want 0", meta.Version)
	}

	updated, err := store.CompareAndSwap(meta.LedgerID, 0, func(m *bk.LedgerMetadata) error {
		m.State = bk.StateInRecovery
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
	if updated.Version != 1 || updated.State != bk.StateInRecovery {
		t.Fatalf("after CAS: version=%d state=%v, want 1 IN_RECOVERY", updated.Version, updated.State)
	}

	// A stale writer loses the race.
	if _, err := store.CompareAndSwap(meta.LedgerID, 0, func(m *bk.LedgerMetadata) error {
		m.State = bk.StateClosed
		return nil
	}); !errors.Is(err, bk.ErrVersionConflict) {
		t.Fatalf("stale CAS err = %v, want ErrVersionConflict", err)
	}

	if _, err := store.Read(meta.LedgerID + 99); !errors.Is(err, bk.ErrNoSuchLedger) {
		t.Fatalf("read missing ledger: %v, want ErrNoSuchLedger", err)
	}
}
