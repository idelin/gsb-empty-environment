package bookkeeper

import (
	"bytes"
	"errors"
	"testing"
)

func TestFenceBlocksOldWriterAndFreezesLedger(t *testing.T) {
	c := NewCluster("b0", "b1", "b2", "b3")
	w := mustAutoWriter(t, c)
	for id := EntryID(0); id <= 2; id++ {
		if _, err := w.Write(entryData(id)); err != nil {
			t.Fatalf("Write(%d): %v", id, err)
		}
	}
	requireLAC(t, w, 2)

	r, err := c.OpenReader(w.Metadata())
	if err != nil {
		t.Fatalf("OpenReader: %v", err)
	}
	if r.LastEntryID() != 2 || r.LAC() != 2 {
		t.Fatalf("reader last/LAC = %d/%d, want 2/2", r.LastEntryID(), r.LAC())
	}
	if r.FenceToken() != 1 {
		t.Fatalf("fence token = %d, want 1", r.FenceToken())
	}
	for _, bid := range []BookieID{"b0", "b1", "b2", "b3"} {
		b := mustBookie(t, c, bid)
		if !b.IsFenced(w.LedgerID()) {
			t.Fatalf("bookie %s was not fenced", bid)
		}
		if !b.IsClosed(w.LedgerID()) {
			t.Fatalf("bookie %s was not closed", bid)
		}
	}

	// The old writer still points at the open metadata snapshot, but every
	// write set intersects the fenced set. The first rejected replica makes
	// the writer terminal instead of attempting an ensemble change.
	before := w.NextEntryID()
	if _, err := w.AddEntry(entryData(3)); !errors.Is(err, ErrWriterFenced) {
		t.Fatalf("old writer AddEntry error = %v, want ErrWriterFenced", err)
	}
	if !errors.Is(w.Err(), ErrWriterFenced) {
		t.Fatalf("writer terminal error = %v, want ErrWriterFenced", w.Err())
	}
	if w.NextEntryID() != before {
		// The id may have been allocated before dispatch; either way the
		// writer must never expose a new entry.
		t.Logf("next entry moved from %d to %d before failure", before, w.NextEntryID())
	}
	if w.LAC() != 2 {
		t.Fatalf("old writer LAC changed to %d", w.LAC())
	}
	for _, bid := range []BookieID{"b0", "b1", "b2", "b3"} {
		if mustBookie(t, c, bid).HasEntry(w.LedgerID(), 3) {
			t.Fatalf("bookie %s accepted entry 3 after fencing", bid)
		}
	}
	if _, err := w.AddEntry(entryData(4)); !errors.Is(err, ErrWriterFenced) {
		t.Fatalf("second old-writer AddEntry error = %v, want ErrWriterFenced", err)
	}

	for id := EntryID(0); id <= 2; id++ {
		got, err := r.ReadEntry(id)
		if err != nil {
			t.Fatalf("ReadEntry(%d): %v", id, err)
		}
		if !bytes.Equal(got, entryData(id)) {
			t.Fatalf("entry %d = %q", id, got)
		}
	}
	if _, err := r.ReadEntry(3); !errors.Is(err, ErrNoSuchEntry) {
		t.Fatalf("ReadEntry(3) error = %v, want ErrNoSuchEntry", err)
	}
}

func TestFenceRequiresCoverageSetAndCanRetry(t *testing.T) {
	c := NewCluster("b0", "b1", "b2", "b3")
	w := mustAutoWriter(t, c)
	for id := EntryID(0); id <= 1; id++ {
		if _, err := w.Write(entryData(id)); err != nil {
			t.Fatalf("Write(%d): %v", id, err)
		}
	}
	meta := w.Metadata()

	// E-Qw+1 is 2. With three Bookies down only one can fence, so takeover
	// must abort rather than risk a split-brain close.
	for _, bid := range []BookieID{"b0", "b1", "b2"} {
		if err := c.SetBookieUp(bid, false); err != nil {
			t.Fatal(err)
		}
	}
	if r, err := c.OpenReader(meta); !errors.Is(err, ErrFenceQuorum) {
		t.Fatalf("OpenReader with 1 fence ack = %v, want ErrFenceQuorum (reader %v)", err, r)
	}
	if !mustBookie(t, c, "b3").IsFenced(w.LedgerID()) {
		t.Fatal("responding bookie should have been fenced by the failed attempt")
	}

	for _, bid := range []BookieID{"b0", "b1", "b2"} {
		if err := c.SetBookieUp(bid, true); err != nil {
			t.Fatal(err)
		}
	}
	r, err := c.OpenReader(meta)
	if err != nil {
		t.Fatalf("OpenReader retry: %v", err)
	}
	if r.LastEntryID() != 1 {
		t.Fatalf("last entry = %d, want 1", r.LastEntryID())
	}
	for _, bid := range []BookieID{"b0", "b1", "b2", "b3"} {
		b := mustBookie(t, c, bid)
		if !b.IsFenced(w.LedgerID()) || !b.IsClosed(w.LedgerID()) {
			t.Fatalf("bookie %s fenced/closed = %v/%v", bid, b.IsFenced(w.LedgerID()), b.IsClosed(w.LedgerID()))
		}
	}
	for id := EntryID(0); id <= 1; id++ {
		got, err := r.ReadEntry(id)
		if err != nil || !bytes.Equal(got, entryData(id)) {
			t.Fatalf("entry %d = %q, %v", id, got, err)
		}
	}
}

func TestOpenReaderRejectsNewerFenceToken(t *testing.T) {
	c := NewCluster("b0", "b1", "b2", "b3")
	w := mustAutoWriter(t, c)
	if _, err := w.Write(entryData(0)); err != nil {
		t.Fatalf("Write: %v", err)
	}
	meta := w.Metadata()

	// Model another recoverer that already installed a higher token. Even
	// though the remaining Bookies could satisfy E-Qw+1, this reader must not
	// proceed with an older token.
	resp := mustBookie(t, c, "b0").ReadLastAddConfirmed(ReadLastAddConfirmedRequest{
		LedgerID:    w.LedgerID(),
		Fence:       true,
		WriterToken: 9,
	})
	if resp.Err != nil {
		t.Fatal(resp.Err)
	}
	if r, err := c.OpenReader(meta); !errors.Is(err, ErrFenceQuorum) {
		t.Fatalf("OpenReader = %v, want ErrFenceQuorum (reader %v)", err, r)
	}
}
