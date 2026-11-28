package bookkeeper

import (
	"bytes"
	"errors"
	"testing"
)

func TestRecoveryReadFillsHalfWriteAndTruncatesAtHole(t *testing.T) {
	c := NewCluster("b0", "b1", "b2", "b3")
	w := mustAutoWriter(t, c)
	for id := EntryID(0); id <= 3; id++ {
		if _, err := w.Write(entryData(id)); err != nil {
			t.Fatalf("Write(%d): %v", id, err)
		}
	}
	meta := w.Metadata()
	ledger := w.LedgerID()

	// Simulate a writer crash after these physical writes. Entry 4 got only
	// one replica; entries 5 and 6 are complete; 7 is a hole; 8 is a stray
	// out-of-order copy that must be truncated away by recovery.
	ws4, _ := meta.WriteSetFor(4) // b0,b1,b2
	writeDirect(t, mustBookie(t, c, ws4[0]), ledger, 4, 3, entryData(4))
	for _, bid := range mustWriteSet(t, meta, 5) { // b1,b2,b3
		writeDirect(t, mustBookie(t, c, bid), ledger, 5, 3, entryData(5))
	}
	for _, bid := range mustWriteSet(t, meta, 6) { // b2,b3,b0
		writeDirect(t, mustBookie(t, c, bid), ledger, 6, 3, entryData(6))
	}
	for _, bid := range mustWriteSet(t, meta, 8) { // b0,b1,b2
		writeDirect(t, mustBookie(t, c, bid), ledger, 8, 3, entryData(8))
	}

	r, err := c.OpenReader(meta)
	if err != nil {
		t.Fatalf("OpenReader/recovery: %v", err)
	}
	if r.LastEntryID() != 6 || r.LAC() != 6 {
		t.Fatalf("recovered last/LAC = %d/%d, want 6/6", r.LastEntryID(), r.LAC())
	}
	if !r.Metadata().Closed {
		t.Fatal("recovered ledger metadata was not closed")
	}

	// The half-written entry 4 was completed to Qw replicas in its routed set.
	if len(ws4) != 3 {
		t.Fatalf("entry 4 write set = %v", ws4)
	}
	for _, bid := range ws4 {
		got, ok := mustBookie(t, c, bid).Entry(ledger, 4)
		if !ok || !bytes.Equal(got, entryData(4)) {
			t.Fatalf("entry 4 replica on %s = %q,%v", bid, got, ok)
		}
	}

	for id := EntryID(0); id <= 6; id++ {
		got, err := r.ReadEntry(id)
		if err != nil {
			t.Fatalf("ReadEntry(%d): %v", id, err)
		}
		if !bytes.Equal(got, entryData(id)) {
			t.Fatalf("entry %d = %q, want %q", id, got, entryData(id))
		}
	}
	for _, id := range []EntryID{7, 8, 9} {
		if _, err := r.ReadEntry(id); !errors.Is(err, ErrNoSuchEntry) {
			t.Fatalf("ReadEntry(%d) error = %v, want ErrNoSuchEntry", id, err)
		}
	}
	// Entry 8 still physically exists, proving that the truncation came from
	// the recovery hole rather than from the writer never storing it.
	if !mustBookie(t, c, "b0").HasEntry(ledger, 8) {
		t.Fatal("test setup expected a stray physical copy of entry 8")
	}

	// The recovered close also blocks the old writer.
	if _, err := w.AddEntry(entryData(4)); !errors.Is(err, ErrWriterFenced) {
		t.Fatalf("old writer after recovery error = %v, want ErrWriterFenced", err)
	}
	if mustBookie(t, c, "b3").HasEntry(ledger, 4) {
		t.Fatal("fenced old writer changed entry 4 replicas")
	}
}

func mustWriteSet(t *testing.T, meta LedgerMetadata, id EntryID) []BookieID {
	t.Helper()
	ws, ok := meta.WriteSetFor(id)
	if !ok {
		t.Fatalf("no write set for entry %d", id)
	}
	return ws
}
