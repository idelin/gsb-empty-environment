package bookkeeper

import (
	"bytes"
	"errors"
	"sync"
	"testing"
	"time"
)

func TestLACAdvancesStrictlyAcrossOutOfOrderAcks(t *testing.T) {
	c := NewCluster("b0", "b1", "b2", "b3")
	w := mustManualWriter(t, c)

	f0, err := w.AddEntry(entryData(0))
	if err != nil {
		t.Fatalf("AddEntry(0): %v", err)
	}
	f1, err := w.AddEntry(entryData(1))
	if err != nil {
		t.Fatalf("AddEntry(1): %v", err)
	}
	f2, err := w.AddEntry(entryData(2))
	if err != nil {
		t.Fatalf("AddEntry(2): %v", err)
	}
	if f0.EntryID != 0 || f1.EntryID != 1 || f2.EntryID != 2 {
		t.Fatalf("entry ids = %d,%d,%d", f0.EntryID, f1.EntryID, f2.EntryID)
	}

	ws1, err := w.PendingWriteSet(1)
	if err != nil {
		t.Fatal(err)
	}
	ws2, err := w.PendingWriteSet(2)
	if err != nil {
		t.Fatal(err)
	}
	ws0, err := w.PendingWriteSet(0)
	if err != nil {
		t.Fatal(err)
	}

	// Entry 1 gets its Qa acks first, including a duplicate that must not
	// count twice. LAC cannot move because entry 0 is still a hole.
	if err := w.DeliverAck(1, ws1[0]); err != nil {
		t.Fatal(err)
	}
	if err := w.DeliverAck(1, ws1[0]); err != nil {
		t.Fatal(err)
	}
	if err := w.DeliverAck(1, ws1[1]); err != nil {
		t.Fatal(err)
	}
	requireLAC(t, w, -1)
	requireNoFutureDone(t, f1)

	// Entry 2 is also individually confirmed before the hole.
	if err := w.DeliverAck(2, ws2[0]); err != nil {
		t.Fatal(err)
	}
	if err := w.DeliverAck(2, ws2[1]); err != nil {
		t.Fatal(err)
	}
	requireLAC(t, w, -1)
	requireNoFutureDone(t, f2)

	// One ack for entry 0 is not enough to advance Qa.
	if err := w.DeliverAck(0, ws0[0]); err != nil {
		t.Fatal(err)
	}
	if err := w.DeliverAck(0, ws0[0]); err != nil {
		t.Fatal(err)
	}
	requireLAC(t, w, -1)
	requireNoFutureDone(t, f0)

	// The second distinct ack closes the hole; LAC advances through every
	// already-confirmed entry in one step.
	if err := w.DeliverAck(0, ws0[1]); err != nil {
		t.Fatal(err)
	}
	requireLAC(t, w, 2)
	requireFutureDone(t, f0)
	requireFutureDone(t, f1)
	requireFutureDone(t, f2)
	if got := w.PendingEntries(); len(got) != 0 {
		t.Fatalf("pending entries = %v, want none", got)
	}

	// The next write piggybacks the newly advanced LAC on every replica.
	f3, err := w.AddEntry(entryData(3))
	if err != nil {
		t.Fatalf("AddEntry(3): %v", err)
	}
	ws3, err := w.PendingWriteSet(3)
	if err != nil {
		t.Fatal(err)
	}
	for _, bid := range ws3 {
		lac, ok := mustBookie(t, c, bid).LedgerLAC(w.LedgerID())
		if !ok || lac != 2 {
			t.Fatalf("bookie %s LAC = %d,%v, want 2", bid, lac, ok)
		}
	}
	deliverAll(t, w, 3)
	requireLAC(t, w, 3)
	requireFutureDone(t, f3)

	if err := w.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	r, err := c.OpenReader(w.Metadata())
	if err != nil {
		t.Fatalf("OpenReader: %v", err)
	}
	if r.LastEntryID() != 3 || r.LAC() != 3 {
		t.Fatalf("reader last/LAC = %d/%d, want 3/3", r.LastEntryID(), r.LAC())
	}
	for id := EntryID(0); id <= 3; id++ {
		got, err := r.ReadEntry(id)
		if err != nil {
			t.Fatalf("ReadEntry(%d): %v", id, err)
		}
		if !bytes.Equal(got, entryData(id)) {
			t.Fatalf("entry %d = %q, want %q", id, got, entryData(id))
		}
	}
	all, err := r.ReadEntries(0, 3)
	if err != nil {
		t.Fatalf("ReadEntries: %v", err)
	}
	if len(all) != 4 {
		t.Fatalf("ReadEntries returned %d entries", len(all))
	}
}

func TestTwoEnsembleChangesPreserveExactFragmentHistory(t *testing.T) {
	c := NewCluster("b0", "b1", "b2", "b3", "b4", "b5")
	w := mustAutoWriter(t, c)

	for id := EntryID(0); id <= 2; id++ {
		if _, err := w.Write(entryData(id)); err != nil {
			t.Fatalf("Write(%d): %v", id, err)
		}
	}
	requireLAC(t, w, 2)

	if err := c.SetBookieUp("b1", false); err != nil {
		t.Fatal(err)
	}
	for id := EntryID(3); id <= 5; id++ {
		if _, err := w.Write(entryData(id)); err != nil {
			t.Fatalf("Write(%d) after first change: %v", id, err)
		}
	}
	requireLAC(t, w, 5)

	if err := c.SetBookieUp("b2", false); err != nil {
		t.Fatal(err)
	}
	for id := EntryID(6); id <= 8; id++ {
		if _, err := w.Write(entryData(id)); err != nil {
			t.Fatalf("Write(%d) after second change: %v", id, err)
		}
	}
	requireLAC(t, w, 8)

	hist := w.History()
	if len(hist) != 3 {
		t.Fatalf("fragment count = %d, want 3: %+v", len(hist), hist)
	}
	wantRanges := [][2]EntryID{{0, 2}, {3, 5}, {6, -1}}
	wantEnsembles := [][]BookieID{
		{"b0", "b1", "b2", "b3"},
		{"b0", "b4", "b2", "b3"},
		{"b0", "b4", "b5", "b3"},
	}
	for i := range hist {
		if hist[i].FirstEntryID != wantRanges[i][0] || hist[i].LastEntryID != wantRanges[i][1] {
			t.Fatalf("fragment %d range = [%d,%d], want [%d,%d]",
				i, hist[i].FirstEntryID, hist[i].LastEntryID, wantRanges[i][0], wantRanges[i][1])
		}
		if !equalIDs(hist[i].Ensemble, wantEnsembles[i]) {
			t.Fatalf("fragment %d ensemble = %v, want %v", i, hist[i].Ensemble, wantEnsembles[i])
		}
	}

	// Historical routes remain stable after later changes.
	checks := map[EntryID][]BookieID{
		0: {"b0", "b1", "b2"},
		3: {"b3", "b0", "b4"},
		6: {"b5", "b3", "b0"},
	}
	for id, expected := range checks {
		got, ok := w.Metadata().WriteSetFor(id)
		if !ok || !equalIDs(got, expected) {
			t.Fatalf("entry %d write set = %v,%v, want %v", id, got, ok, expected)
		}
	}

	if err := w.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	meta := w.Metadata()
	if !meta.Closed || meta.LastEntryID != 8 {
		t.Fatalf("closed=%v last=%d, want true/8", meta.Closed, meta.LastEntryID)
	}
	if got := len(meta.Fragments); got != 3 || meta.Fragments[2].LastEntryID != 8 {
		t.Fatalf("closed history = %+v", meta.Fragments)
	}

	r, err := c.OpenReader(meta)
	if err != nil {
		t.Fatalf("OpenReader: %v", err)
	}
	if r.LastEntryID() != 8 {
		t.Fatalf("reader last = %d, want 8", r.LastEntryID())
	}
	for id := EntryID(0); id <= 8; id++ {
		got, err := r.ReadEntry(id)
		if err != nil {
			t.Fatalf("ReadEntry(%d): %v", id, err)
		}
		if !bytes.Equal(got, entryData(id)) {
			t.Fatalf("entry %d = %q, want %q", id, got, entryData(id))
		}
	}
	if _, err := r.ReadEntry(9); !errors.Is(err, ErrNoSuchEntry) {
		t.Fatalf("ReadEntry(9) error = %v, want ErrNoSuchEntry", err)
	}
}

func TestConsecutiveChangesAtSameFirstUnconfirmedEntry(t *testing.T) {
	c := NewCluster("b0", "b1", "b2", "b3", "b4", "b5")
	w := mustManualWriter(t, c)

	for id := EntryID(0); id <= 2; id++ {
		if _, err := w.AddEntry(entryData(id)); err != nil {
			t.Fatalf("AddEntry(%d): %v", id, err)
		}
		deliverAll(t, w, id)
	}
	requireLAC(t, w, 2)

	if err := c.SetBookieUp("b1", false); err != nil {
		t.Fatal(err)
	}
	f3, err := w.AddEntry(entryData(3))
	if err != nil {
		t.Fatalf("AddEntry(3): %v", err)
	}
	hist := w.History()
	if len(hist) != 2 || !equalIDs(hist[1].Ensemble, []BookieID{"b0", "b4", "b2", "b3"}) {
		t.Fatalf("after first change history = %+v", hist)
	}

	// Fail a Bookie of the newly installed ensemble before entry 3 is
	// confirmed. The first unconfirmed id is still 3, so metadata must replace
	// the current fragment in place rather than invent a zero-length fragment.
	if err := c.SetBookieUp("b4", false); err != nil {
		t.Fatal(err)
	}
	if err := w.DeliverFailure(3, "b4", ErrBookieDown); err != nil {
		t.Fatalf("DeliverFailure: %v", err)
	}
	hist = w.History()
	if len(hist) != 2 {
		t.Fatalf("same-point change created %d fragments, want 2: %+v", len(hist), hist)
	}
	if got := hist[1].FirstEntryID; got != 3 {
		t.Fatalf("fragment 1 starts at %d, want 3", got)
	}
	if !equalIDs(hist[1].Ensemble, []BookieID{"b0", "b5", "b2", "b3"}) {
		t.Fatalf("fragment 1 ensemble = %v", hist[1].Ensemble)
	}
	if _, err := w.PendingWriteSet(3); err != nil {
		t.Fatal(err)
	}

	deliverAll(t, w, 3)
	requireLAC(t, w, 3)
	requireFutureDone(t, f3)

	for id := EntryID(4); id <= 5; id++ {
		if _, err := w.AddEntry(entryData(id)); err != nil {
			t.Fatalf("AddEntry(%d): %v", id, err)
		}
		deliverAll(t, w, id)
	}
	requireLAC(t, w, 5)
	if err := w.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	r, err := c.OpenReader(w.Metadata())
	if err != nil {
		t.Fatalf("OpenReader: %v", err)
	}
	for id := EntryID(0); id <= 5; id++ {
		got, err := r.ReadEntry(id)
		if err != nil {
			t.Fatalf("ReadEntry(%d): %v", id, err)
		}
		if !bytes.Equal(got, entryData(id)) {
			t.Fatalf("entry %d = %q", id, got)
		}
	}
}

func TestEnsembleChangeReplaysAllInFlightEntries(t *testing.T) {
	c := NewCluster("b0", "b1", "b2", "b3", "b4", "b5")
	w := mustManualWriter(t, c)

	for id := EntryID(0); id <= 2; id++ {
		if _, err := w.AddEntry(entryData(id)); err != nil {
			t.Fatalf("AddEntry(%d): %v", id, err)
		}
		deliverAll(t, w, id)
	}
	requireLAC(t, w, 2)

	// Three entries are in flight in the original fragment when b1 fails.
	for id := EntryID(3); id <= 5; id++ {
		if _, err := w.AddEntry(entryData(id)); err != nil {
			t.Fatalf("AddEntry(%d): %v", id, err)
		}
	}
	if got := w.PendingEntries(); !equalEntries(got, []EntryID{3, 4, 5}) {
		t.Fatalf("pending before change = %v", got)
	}
	if err := c.SetBookieUp("b1", false); err != nil {
		t.Fatal(err)
	}
	if err := w.DeliverFailure(3, "b1", ErrBookieDown); err != nil {
		t.Fatalf("DeliverFailure: %v", err)
	}
	hist := w.History()
	if len(hist) != 2 || !equalIDs(hist[1].Ensemble, []BookieID{"b0", "b4", "b2", "b3"}) {
		t.Fatalf("history after replay change = %+v", hist)
	}
	wantSets := map[EntryID][]BookieID{
		3: {"b3", "b0", "b4"},
		4: {"b0", "b4", "b2"},
		5: {"b4", "b2", "b3"},
	}
	for id, want := range wantSets {
		got, err := w.PendingWriteSet(id)
		if err != nil {
			t.Fatalf("PendingWriteSet(%d): %v", id, err)
		}
		if !equalIDs(got, want) {
			t.Fatalf("entry %d replayed write set = %v, want %v", id, got, want)
		}
	}
	// An acknowledgement from the old ensemble must not be counted after the
	// replay, even if the same Bookie appears elsewhere in the new fragment.
	if err := w.DeliverAck(4, "b1"); !errors.Is(err, ErrStaleAck) {
		t.Fatalf("stale ack error = %v, want ErrStaleAck", err)
	}

	for id := EntryID(3); id <= 5; id++ {
		deliverAll(t, w, id)
	}
	requireLAC(t, w, 5)
	if got := w.PendingEntries(); len(got) != 0 {
		t.Fatalf("pending after replay = %v", got)
	}
	if err := w.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	r, err := c.OpenReader(w.Metadata())
	if err != nil {
		t.Fatalf("OpenReader: %v", err)
	}
	for id := EntryID(0); id <= 5; id++ {
		got, err := r.ReadEntry(id)
		if err != nil || !bytes.Equal(got, entryData(id)) {
			t.Fatalf("entry %d = %q, %v", id, got, err)
		}
	}
}

func TestConcurrentWritesKeepIdsAndLACMonotonic(t *testing.T) {
	c := NewCluster("b0", "b1", "b2", "b3", "b4")
	w := mustAutoWriter(t, c)
	const n = 24

	var wg sync.WaitGroup
	errs := make(chan error, n)
	ids := make(chan EntryID, n)
	for i := 0; i < n; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			id, err := w.Write(entryData(0))
			if err != nil {
				errs <- err
				return
			}
			ids <- id
		}()
	}
	wg.Wait()
	close(errs)
	close(ids)
	for err := range errs {
		t.Fatalf("concurrent Write: %v", err)
	}
	seen := make(map[EntryID]struct{}, n)
	for id := range ids {
		if id < 0 || id >= n {
			t.Fatalf("entry id %d outside [0,%d)", id, n)
		}
		if _, dup := seen[id]; dup {
			t.Fatalf("duplicate entry id %d", id)
		}
		seen[id] = struct{}{}
	}
	requireLAC(t, w, n-1)
}

func TestWriterStopsOnEntryDataConflict(t *testing.T) {
	c := NewCluster("b0", "b1", "b2", "b3")
	w := mustAutoWriter(t, c)
	ws, ok := w.Metadata().WriteSetFor(0)
	if !ok {
		t.Fatal("no write set for entry 0")
	}
	// Seed one replica with different bytes for the id the writer is about to
	// use. This is equivalent to detecting equivocation; it must not be
	// "repaired" by an ensemble change.
	writeDirect(t, mustBookie(t, c, ws[0]), w.LedgerID(), 0, -1, []byte("other"))

	if _, err := w.AddEntry(entryData(0)); !errors.Is(err, ErrEntryConflict) {
		t.Fatalf("AddEntry error = %v, want ErrEntryConflict", err)
	}
	if got := len(w.History()); got != 1 {
		t.Fatalf("conflict triggered an ensemble change: %d fragments", got)
	}
	if !errors.Is(w.Err(), ErrEntryConflict) {
		t.Fatalf("writer terminal error = %v, want ErrEntryConflict", w.Err())
	}
}

func TestWriterFailsWhenNoSpareBookieExists(t *testing.T) {
	c := NewCluster("b0", "b1", "b2", "b3")
	w := mustAutoWriter(t, c)
	if err := c.SetBookieUp("b1", false); err != nil {
		t.Fatal(err)
	}
	if _, err := w.AddEntry(entryData(0)); !errors.Is(err, ErrNoSpareBookie) {
		t.Fatalf("AddEntry error = %v, want ErrNoSpareBookie", err)
	}
	if got := len(w.History()); got != 1 {
		t.Fatalf("failed replacement created %d fragments", got)
	}
	if !errors.Is(w.Err(), ErrNoSpareBookie) {
		t.Fatalf("writer terminal error = %v", w.Err())
	}
}

func TestWaitForLACWakesOnAdvance(t *testing.T) {
	c := NewCluster("b0", "b1", "b2", "b3")
	w := mustManualWriter(t, c)
	if _, err := w.AddEntry(entryData(0)); err != nil {
		t.Fatal(err)
	}

	done := make(chan error, 1)
	go func() { done <- w.WaitForLAC(0) }()
	select {
	case err := <-done:
		t.Fatalf("WaitForLAC returned before LAC advanced: %v", err)
	case <-time.After(20 * time.Millisecond):
	}

	deliverAll(t, w, 0)
	select {
	case err := <-done:
		if err != nil {
			t.Fatalf("WaitForLAC: %v", err)
		}
	case <-time.After(time.Second):
		t.Fatal("WaitForLAC did not wake after LAC advanced")
	}
}

func TestCloseTruncatesOnlyUnconfirmedTail(t *testing.T) {
	c := NewCluster("b0", "b1", "b2", "b3")
	w := mustManualWriter(t, c)

	f0, err := w.AddEntry(entryData(0))
	if err != nil {
		t.Fatal(err)
	}
	deliverAll(t, w, 0)
	requireFutureDone(t, f0)

	if _, err := w.AddEntry(entryData(1)); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	r, err := c.OpenReader(w.Metadata())
	if err != nil {
		t.Fatalf("OpenReader: %v", err)
	}
	if r.LastEntryID() != 0 {
		t.Fatalf("last entry = %d, want 0", r.LastEntryID())
	}
	if _, err := r.ReadEntry(1); !errors.Is(err, ErrNoSuchEntry) {
		t.Fatalf("entry 1 error = %v, want ErrNoSuchEntry", err)
	}
}

func equalIDs(a, b []BookieID) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func equalEntries(a, b []EntryID) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
