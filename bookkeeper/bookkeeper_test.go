package bookkeeper_test

import (
	"errors"
	"fmt"
	"testing"
	"time"

	bk "prescreen.local/ps-2883f0ad71/bookkeeper"
)

func newCluster(n int) (*bk.InMemoryMetadataStore, *bk.BookiePool, []*bk.SimBookie) {
	store := bk.NewInMemoryMetadataStore()
	bookies := make([]*bk.SimBookie, n)
	ifaces := make([]bk.Bookie, n)
	for i := 0; i < n; i++ {
		bookies[i] = bk.NewSimBookie(bk.BookieID(fmt.Sprintf("b%d", i)))
		ifaces[i] = bookies[i]
	}
	return store, bk.NewBookiePool(ifaces...), bookies
}

func ensemble(bookies []*bk.SimBookie, idx ...int) []bk.BookieID {
	out := make([]bk.BookieID, len(idx))
	for i, j := range idx {
		out[i] = bookies[j].ID()
	}
	return out
}

func waitFor(t *testing.T, what string, cond func() bool) {
	t.Helper()
	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) {
		if cond() {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("timeout waiting for %s", what)
}

func mustAdd(t *testing.T, w *bk.Writer, data string) int64 {
	t.Helper()
	eid, err := w.Add([]byte(data))
	if err != nil {
		t.Fatalf("add %q: %v", data, err)
	}
	return eid
}

// Pipelined appends complete in order, LAC advances contiguously, the
// striping rule (eid%E, Qw consecutive) is honored, and LAC is
// piggybacked onto the bookies.
func TestPipelinedAddsOrderedLACAndStriping(t *testing.T) {
	store, pool, bookies := newCluster(4)
	w, err := bk.NewWriter(store, pool, ensemble(bookies, 0, 1, 2, 3), 2, 2)
	if err != nil {
		t.Fatal(err)
	}
	id := w.ID()

	const n = 50
	futures := make([]<-chan bk.AddResult, n)
	for i := 0; i < n; i++ {
		futures[i] = w.AddAsync([]byte(fmt.Sprintf("entry-%d", i)))
	}
	for i, ch := range futures {
		r := <-ch
		if r.Err != nil {
			t.Fatalf("add %d failed: %v", i, r.Err)
		}
		if r.EntryID != int64(i) {
			t.Fatalf("add %d completed with entry id %d", i, r.EntryID)
		}
	}
	if got := w.LAC(); got != n-1 {
		t.Fatalf("LAC = %d, want %d", got, n-1)
	}

	// One synchronous append carries the now-current LAC to its quorum.
	mustAdd(t, w, "entry-50")

	// Striping: entry eid lives exactly on bookies [eid%E, (eid%E+1)%E].
	for eid := int64(0); eid < 12; eid++ {
		start := int(eid % 4)
		for j := 0; j < 4; j++ {
			_, err := bookies[j].ReadEntry(id, eid)
			want := j == start || j == (start+1)%4
			if want && err != nil {
				t.Fatalf("entry %d missing on bookie b%d: %v", eid, j, err)
			}
			if !want && !errors.Is(err, bk.ErrNoSuchEntry) {
				t.Fatalf("entry %d unexpectedly present on bookie b%d", eid, j)
			}
		}
	}

	// LAC piggybacked with writes reached the bookies: the last
	// append was sent with LAC = 49, so the cluster-visible LAC
	// (max over the last fragment's bookies) is exactly 49.
	r, err := bk.OpenReader(store, pool, id)
	if err != nil {
		t.Fatal(err)
	}
	if lac, err := r.ReadLAC(); err != nil || lac != 49 {
		t.Fatalf("cluster LAC = %d, %v; want 49, nil", lac, err)
	}

	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	meta, err := store.Read(id)
	if err != nil {
		t.Fatal(err)
	}
	if meta.State != bk.StateClosed || meta.LastEntryID != n {
		t.Fatalf("metadata = %v lastEntry=%d, want CLOSED lastEntry=%d", meta.State, meta.LastEntryID, n)
	}
}

// Once a recovery process fences and closes the ledger, the old writer
// is terminally fenced: its writes are rejected by the bookies and it
// can never advance LAC again.
func TestFencedOldWriterCannotAdvanceLAC(t *testing.T) {
	store, pool, bookies := newCluster(3)
	w, err := bk.NewWriter(store, pool, ensemble(bookies, 0, 1, 2), 3, 2)
	if err != nil {
		t.Fatal(err)
	}
	id := w.ID()
	for i := 0; i < 3; i++ {
		mustAdd(t, w, fmt.Sprintf("entry-%d", i))
	}
	if got := w.LAC(); got != 2 {
		t.Fatalf("LAC = %d, want 2", got)
	}

	last, err := bk.RecoverLedger(store, pool, id)
	if err != nil {
		t.Fatal(err)
	}
	if last != 2 {
		t.Fatalf("recovered lastEntryID = %d, want 2", last)
	}

	// The old writer's next append hits fenced bookies and dies.
	r := <-w.AddAsync([]byte("late"))
	if !errors.Is(r.Err, bk.ErrLedgerFenced) {
		t.Fatalf("append after fence: err = %v, want ErrLedgerFenced", r.Err)
	}
	// The failure is sticky: no append can ever succeed again.
	r = <-w.AddAsync([]byte("later"))
	if !errors.Is(r.Err, bk.ErrLedgerFenced) {
		t.Fatalf("second append after fence: err = %v, want ErrLedgerFenced", r.Err)
	}
	if got := w.LAC(); got != 2 {
		t.Fatalf("fenced writer advanced LAC to %d", got)
	}
	if err := w.Close(); !errors.Is(err, bk.ErrLedgerFenced) {
		t.Fatalf("close of fenced writer: %v, want ErrLedgerFenced", err)
	}

	// Bookies themselves enforce the fence.
	if err := bookies[0].AddEntry(id, 5, 2, []byte("x")); !errors.Is(err, bk.ErrBookieFenced) {
		t.Fatalf("direct bookie write after fence: %v, want ErrBookieFenced", err)
	}
	meta, err := store.Read(id)
	if err != nil {
		t.Fatal(err)
	}
	if meta.State != bk.StateClosed || meta.LastEntryID != 2 {
		t.Fatalf("metadata = %v lastEntry=%d, want CLOSED lastEntry=2", meta.State, meta.LastEntryID)
	}
}

// If the metadata was taken over (fenced) before the writer attempts
// an ensemble change, the versioned CAS fails and the writer aborts
// instead of committing to a ledger it no longer owns.
func TestWriterAbortsWhenEnsembleChangeLosesCAS(t *testing.T) {
	store, pool, bookies := newCluster(4)
	// Qa = Qw = 3: the in-flight append cannot complete without the
	// failing bookie, so the ensemble change (and its losing CAS)
	// deterministically decides the append's fate.
	w, err := bk.NewWriter(store, pool, ensemble(bookies, 0, 1, 2), 3, 3)
	if err != nil {
		t.Fatal(err)
	}
	id := w.ID()
	for i := 0; i < 3; i++ {
		mustAdd(t, w, fmt.Sprintf("entry-%d", i))
	}

	// A recovery process takes over the metadata (without fencing the
	// bookies yet, so only the CAS can stop the old writer).
	meta, err := store.Read(id)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := store.CompareAndSwap(id, meta.Version, func(m *bk.LedgerMetadata) error {
		m.State = bk.StateInRecovery
		return nil
	}); err != nil {
		t.Fatal(err)
	}

	// A bookie failure now forces an ensemble change, whose CAS must
	// lose against the recovery version bump.
	bookies[0].SetFailAdds(true)
	r := <-w.AddAsync([]byte("x")) // eid 3, quorum covers b0
	if !errors.Is(r.Err, bk.ErrLedgerFenced) {
		t.Fatalf("append err = %v, want ErrLedgerFenced", r.Err)
	}
	waitFor(t, "writer to abort", func() bool {
		return errors.Is(w.Err(), bk.ErrLedgerFenced)
	})
	if got := w.LAC(); got != 2 {
		t.Fatalf("aborted writer advanced LAC to %d", got)
	}
}

// A bookie failure mid-stream cuts a new fragment at the first
// unconfirmed entry, rewrites the in-flight entries to the replacement
// ensemble, and readers see a consistent log across both fragments.
func TestEnsembleChangeCrossFragmentReadConsistency(t *testing.T) {
	store, pool, bookies := newCluster(4)
	// Qa = Qw = 3: no entry can be acknowledged while b0 is failing,
	// which makes the fragment boundary deterministic.
	w, err := bk.NewWriter(store, pool, ensemble(bookies, 0, 1, 2), 3, 3)
	if err != nil {
		t.Fatal(err)
	}
	id := w.ID()
	for i := 0; i < 5; i++ {
		mustAdd(t, w, fmt.Sprintf("entry-%d", i))
	}

	bookies[0].SetFailAdds(true)
	futures := make([]<-chan bk.AddResult, 5)
	for i := 0; i < 5; i++ {
		futures[i] = w.AddAsync([]byte(fmt.Sprintf("entry-%d", i+5)))
	}
	waitFor(t, "LAC to reach 9 after ensemble change", func() bool {
		return w.LAC() == 9
	})
	for i, ch := range futures {
		if r := <-ch; r.Err != nil {
			t.Fatalf("add %d failed after ensemble change: %v", i+5, r.Err)
		}
	}

	meta, err := store.Read(id)
	if err != nil {
		t.Fatal(err)
	}
	if len(meta.Fragments) != 2 {
		t.Fatalf("fragments = %d, want 2", len(meta.Fragments))
	}
	frag2 := meta.Fragments[1]
	if frag2.FirstEntryID != 5 {
		t.Fatalf("second fragment starts at %d, want 5 (first unconfirmed entry)", frag2.FirstEntryID)
	}
	wantEnsemble := []bk.BookieID{"b3", "b1", "b2"}
	for i := range wantEnsemble {
		if frag2.Ensemble[i] != wantEnsemble[i] {
			t.Fatalf("second fragment ensemble = %v, want %v", frag2.Ensemble, wantEnsemble)
		}
	}

	// Entries 5..9 were rewritten to the new ensemble, not to b0.
	for eid := int64(5); eid < 10; eid++ {
		if _, err := bookies[3].ReadEntry(id, eid); err != nil {
			t.Fatalf("entry %d missing on replacement bookie b3: %v", eid, err)
		}
		if _, err := bookies[0].ReadEntry(id, eid); !errors.Is(err, bk.ErrNoSuchEntry) {
			t.Fatalf("entry %d unexpectedly on failed bookie b0", eid)
		}
	}

	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	r, err := bk.OpenReader(store, pool, id)
	if err != nil {
		t.Fatal(err)
	}
	if !r.Closed() || r.LastEntryID() != 9 {
		t.Fatalf("reader sees closed=%v lastEntry=%d, want closed lastEntry=9", r.Closed(), r.LastEntryID())
	}
	for eid := int64(0); eid < 10; eid++ {
		data, err := r.Read(eid)
		if err != nil {
			t.Fatalf("read entry %d across fragments: %v", eid, err)
		}
		if want := fmt.Sprintf("entry-%d", eid); string(data) != want {
			t.Fatalf("entry %d = %q, want %q", eid, data, want)
		}
	}
}
