package fdbresolver

import (
	"math/rand"
	"testing"
)

func rngRange(begin, end string) Range {
	return Range{Begin: []byte(begin), End: []byte(end)}
}

func TestResolverReadWriteConflict(t *testing.T) {
	r := NewResolver(DefaultWindow)
	outcomes, err := r.ResolveBatch([]Transaction{
		{
			ReadVersion:         1,
			WriteConflictRanges: []Range{rngRange("a", "m")},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	if len(outcomes) != 1 || outcomes[0].Decision != Commit || outcomes[0].CommitVersion != 1 {
		t.Fatalf("unexpected outcomes: %#v", outcomes)
	}

	// A later transaction reading at v1 conflicts with the v1 write.
	outcomes, err = r.ResolveBatch([]Transaction{
		{
			ReadVersion:        0,
			ReadConflictRanges: []Range{rngRange("a", "m")},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	if outcomes[0].Decision != Conflict {
		t.Fatalf("got %s want CONFLICT", outcomes[0].Decision)
	}

	// A read-only transaction at a fresh version is clean.
	outcomes, err = r.ResolveBatch([]Transaction{
		{
			ReadVersion:        2,
			ReadConflictRanges: []Range{rngRange("a", "m")},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	if outcomes[0].Decision != Commit || outcomes[0].CommitVersion != 3 {
		t.Fatalf("read-only outcome: %#v", outcomes)
	}
}

func TestResolverBatchInternalWriteReadConflict(t *testing.T) {
	r := NewResolver(DefaultWindow)
	outcomes, err := r.ResolveBatch([]Transaction{
		{
			ReadVersion:         0,
			WriteConflictRanges: []Range{rngRange("k1", "k5")},
		},
		{
			ReadVersion:        0,
			ReadConflictRanges: []Range{rngRange("k2", "k3")},
		},
		{
			ReadVersion:        0,
			ReadConflictRanges: []Range{rngRange("k5", "k6")},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	if outcomes[0].Decision != Commit {
		t.Fatalf("writer: %s", outcomes[0].Decision)
	}
	if outcomes[1].Decision != Conflict {
		t.Fatalf("same-batch reader must see earlier write: %s", outcomes[1].Decision)
	}
	if outcomes[2].Decision != Commit {
		t.Fatalf("adjacent [k5,k6) must not intersect [k1,k5): %s", outcomes[2].Decision)
	}
}

func TestResolverBatchInternalChain(t *testing.T) {
	// A chain of writes must never allow two conflicting transactions to both
	// commit even though they share one commit version.
	r := NewResolver(DefaultWindow)
	outcomes, err := r.ResolveBatch([]Transaction{
		{WriteConflictRanges: []Range{rngRange("a", "z")}},
		{ReadConflictRanges: []Range{rngRange("a", "b")}},
		{ReadConflictRanges: []Range{rngRange("b", "c")}},
	})
	if err != nil {
		t.Fatal(err)
	}
	if outcomes[0].Decision != Commit ||
		outcomes[1].Decision != Conflict ||
		outcomes[2].Decision != Conflict {
		t.Fatalf("chain outcomes: %#v", outcomes)
	}
}

func TestResolverHalfOpenBoundaryDisjoint(t *testing.T) {
	r := NewResolver(DefaultWindow)
	outcomes, err := r.ResolveBatch([]Transaction{
		{WriteConflictRanges: []Range{rngRange("a", "b")}},
		{WriteConflictRanges: []Range{rngRange("b", "c")}},
		{ReadConflictRanges: []Range{rngRange("b", "c")}, ReadVersion: 0},
	})
	if err != nil {
		t.Fatal(err)
	}
	// First two writes touch disjoint cells. The third reads at the minimum
	// possible version and must see only the second write.
	if outcomes[0].Decision != Commit || outcomes[1].Decision != Commit {
		t.Fatalf("disjoint writes: %#v", outcomes)
	}
	if outcomes[2].Decision != Conflict {
		t.Fatalf("reader should conflict with [b,c): %#v", outcomes)
	}

	// A reader of [a,b) at v1 sees the first write but not the second.
	outcomes, _ = r.ResolveBatch([]Transaction{
		{ReadVersion: 0, ReadConflictRanges: []Range{rngRange("a", "b")}},
	})
	if outcomes[0].Decision != Conflict {
		t.Fatalf("expected conflict on [a,b): %#v", outcomes)
	}
}

func TestResolverEmptySets(t *testing.T) {
	r := NewResolver(DefaultWindow)
	outcomes, err := r.ResolveBatch([]Transaction{
		{}, // no reads and no writes
		{ReadVersion: 1},
		{ReadConflictRanges: []Range{}, WriteConflictRanges: []Range{}},
	})
	if err != nil {
		t.Fatal(err)
	}
	for i, outcome := range outcomes {
		if outcome.Decision != Commit {
			t.Fatalf("empty transaction %d: %s", i, outcome.Decision)
		}
	}
}

func TestDecisionStringAndAccessors(t *testing.T) {
	if got := (Conflict).String(); got != "CONFLICT" {
		t.Fatalf("String = %q", got)
	}
	if got := (TooOld).String(); got != "TOO_OLD" {
		t.Fatalf("String = %q", got)
	}
	if got := (Commit).String(); got != "COMMIT" {
		t.Fatalf("String = %q", got)
	}
	if got := Decision(99).String(); got != "UNKNOWN" {
		t.Fatalf("String = %q", got)
	}
	r := NewResolver(0)
	if r.Window() != DefaultWindow {
		t.Fatalf("default window = %d", r.Window())
	}
	if r.NextVersion() != 1 || r.MinReadableVersion() != 0 {
		t.Fatal("initial clocks wrong")
	}
}

func TestResolverExplicitPurge(t *testing.T) {
	r := NewResolver(100)
	if _, err := r.ResolveBatchAt([]Transaction{
		{WriteConflictRanges: []Range{rngRange("a", "z")}},
	}, 5); err != nil {
		t.Fatal(err)
	}
	// Manually expire below the current readable floor.
	if !r.history.Purge(6) {
		t.Fatal("explicit purge should report a change")
	}
	if max, _ := r.history.MaxVersion([]byte("a"), []byte("z")); max != 0 {
		t.Fatalf("purged history still reports %d", max)
	}
	if r.Purge() {
		t.Fatal("resolver Purge at current floor should be a no-op")
	}
}

func TestResolverInvalidBatchValidation(t *testing.T) {
	r := NewResolver(DefaultWindow)
	if _, err := r.ResolveBatch([]Transaction{
		{ReadConflictRanges: []Range{{Begin: []byte("z"), End: []byte("a")}}},
	}); err != ErrInvalidRange {
		t.Fatalf("got %v want ErrInvalidRange", err)
	}
	if _, err := r.ResolveBatchAt(nil, 0); err != ErrInvalidVersion {
		t.Fatalf("got %v want ErrInvalidVersion", err)
	}
	if err := r.Advance(0); err != ErrInvalidVersion {
		t.Fatalf("got %v want ErrInvalidVersion", err)
	}
	// A failed validation leaves the clock untouched.
	if r.NextVersion() != 1 {
		t.Fatal("clock changed on validation failure")
	}
}

func TestResolverTooOld(t *testing.T) {
	window := uint64(10)
	r := NewResolver(window)
	if err := r.Advance(20); err != nil {
		t.Fatal(err)
	}
	if r.MinReadableVersion() != 11 {
		t.Fatalf("min readable = %d want 11", r.MinReadableVersion())
	}
	outcomes, err := r.ResolveBatch([]Transaction{
		{ReadVersion: 10, ReadConflictRanges: []Range{rngRange("a", "b")}},
		{ReadVersion: 11, ReadConflictRanges: []Range{rngRange("a", "b")}},
	})
	if err != nil {
		t.Fatal(err)
	}
	if outcomes[0].Decision != TooOld {
		t.Fatalf("got %s want TOO_OLD", outcomes[0].Decision)
	}
	if outcomes[1].Decision != Commit {
		t.Fatalf("boundary read version must remain valid: %s", outcomes[1].Decision)
	}

	// Read-only transactions still undergo the read-version check.
	outcomes, _ = r.ResolveBatch([]Transaction{{ReadVersion: 1}})
	if outcomes[0].Decision != TooOld {
		t.Fatalf("read-only too-old: %s", outcomes[0].Decision)
	}
}

func TestResolverSharedCommitVersion(t *testing.T) {
	r := NewResolver(DefaultWindow)
	first, err := r.ResolveBatchAt([]Transaction{
		{WriteConflictRanges: []Range{rngRange("a", "m")}},
	}, 100)
	if err != nil {
		t.Fatal(err)
	}
	if first[0].CommitVersion != 100 {
		t.Fatalf("explicit version: %#v", first)
	}
	// Another batch sharing an adjacent version still detects the older write
	// when a reader uses a lower read version.
	second, err := r.ResolveBatchAt([]Transaction{
		{ReadVersion: 99, ReadConflictRanges: []Range{rngRange("a", "m")}},
	}, 101)
	if err != nil {
		t.Fatal(err)
	}
	if second[0].Decision != Conflict {
		t.Fatalf("shared/adjacent version conflict: %s", second[0].Decision)
	}
	if r.NextVersion() != 102 {
		t.Fatalf("next version = %d want 102", r.NextVersion())
	}
}

func TestResolverAdvanceAndReadOnlyDoNotWriteHistory(t *testing.T) {
	r := NewResolver(10)
	before := r.history.Len()
	if _, err := r.ResolveBatch([]Transaction{
		{ReadVersion: 0, ReadConflictRanges: []Range{rngRange("a", "z")}},
	}); err != nil {
		t.Fatal(err)
	}
	// A read-only transaction performs no history writes; its read queries
	// create boundaries for lookup, but no versioned cells.
	if max, _ := r.history.MaxVersion([]byte("a"), []byte("z")); max != 0 {
		t.Fatalf("read-only txn wrote history: %d", max)
	}

	if err := r.Advance(15); err != nil {
		t.Fatal(err)
	}
	if r.MinReadableVersion() != 6 {
		t.Fatalf("min readable after advance = %d want 6", r.MinReadableVersion())
	}
	if r.NextVersion() != 16 {
		t.Fatalf("next version = %d want 16", r.NextVersion())
	}
	// Advancing twice to the same/lower version must not move the clock back.
	if err := r.Advance(15); err != nil {
		t.Fatal(err)
	}
	if r.NextVersion() != 16 || r.MinReadableVersion() != 6 {
		t.Fatal("version clocks must be monotonic")
	}
	_ = before
}

func TestResolverFuzzVsBrute(t *testing.T) {
	rng := rand.New(rand.NewSource(7777001))
	const window = 25
	r := NewResolver(window)
	model := newBruteShard(window)

	var commitVersion uint64
	for iter := 0; iter < 300; iter++ {
		batch := randomBatch(rng, commitVersion, 6)
		commitVersion++

		got, err := r.ResolveBatchAt(batch, commitVersion)
		if err != nil {
			t.Fatal(err)
		}
		want := bruteResolveBatch(
			[]*bruteShard{model},
			[][]int{allIndexes(len(batch))},
			batch,
			commitVersion,
		)
		assertOutcomesEqual(t, iter, got, want)
		if r.MinReadableVersion() != model.minReadable {
			t.Fatalf("iter %d min readable %d != %d",
				iter, r.MinReadableVersion(), model.minReadable)
		}
		assertHistoryMatchesModel(t, r, model)
	}
}

func allIndexes(n int) []int {
	out := make([]int, n)
	for i := range out {
		out[i] = i
	}
	return out
}

func assertOutcomesEqual(t *testing.T, iter int, got, want []Outcome) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("iter %d length %d != %d", iter, len(got), len(want))
	}
	for i := range got {
		if got[i].Decision != want[i].Decision ||
			(got[i].Decision == Commit && got[i].CommitVersion != want[i].CommitVersion) {
			t.Fatalf("iter %d txn %d got %#v want %#v", i, i, got[i], want[i])
		}
	}
}

func assertHistoryMatchesModel(t *testing.T, r *Resolver, model *bruteShard) {
	t.Helper()
	for i := 0; i < len(alphabet)-1; i++ {
		for j := i + 1; j < len(alphabet); j++ {
			got, err := r.history.MaxVersion(alphabet[i], alphabet[j])
			if err != nil {
				t.Fatal(err)
			}
			want := model.maxVersion(alphabet[i], alphabet[j])
			if got != want {
				t.Fatalf("history [%d:%d] got %d want %d", i, j, got, want)
			}
		}
	}
}

// randomBatch builds an ordered batch over the shared alphabet key space.
func randomBatch(rng *rand.Rand, currentVersion uint64, maxTxns int) []Transaction {
	n := 1 + rng.Intn(maxTxns)
	batch := make([]Transaction, n)
	for i := range batch {
		// Bias reads toward the retained window so TOO_OLD and conflicts both
		// occur regularly.
		span := uint64(40)
		if currentVersion > span {
			span = currentVersion
		}
		readVersion := uint64(0)
		if span > 0 {
			readVersion = rng.Uint64() % (span + 1)
		}
		batch[i].ReadVersion = readVersion
		batch[i].ReadConflictRanges = randomRanges(rng)
		batch[i].WriteConflictRanges = randomRanges(rng)
	}
	return batch
}

func randomRanges(rng *rand.Rand) []Range {
	count := rng.Intn(3)
	out := make([]Range, 0, count)
	for i := 0; i < count; i++ {
		lo := rng.Intn(len(alphabet) - 1)
		hi := lo + 1 + rng.Intn(len(alphabet)-1-lo)
		out = append(out, Range{Begin: append([]byte(nil), alphabet[lo]...),
			End: append([]byte(nil), alphabet[hi]...)})
	}
	return out
}
