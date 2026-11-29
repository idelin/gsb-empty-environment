package fdbresolver

import (
	"bytes"
	"math/rand"
	"testing"
)

func testRouter(t *testing.T) *PrefixRouter {
	t.Helper()
	router, err := NewPrefixRouter([][]byte{[]byte("k2"), []byte("k5")})
	if err != nil {
		t.Fatal(err)
	}
	if router.NumShards() != 3 {
		t.Fatalf("shards = %d want 3", router.NumShards())
	}
	return router
}

func TestPrefixRouter(t *testing.T) {
	router := testRouter(t)
	cases := map[string]int{
		"k0": 0, "k1": 0,
		"k2": 1, "k4": 1,
		"k5": 2, "k9": 2,
	}
	for key, want := range cases {
		if got := router.ShardFor([]byte(key)); got != want {
			t.Fatalf("ShardFor(%s)=%d want %d", key, got, want)
		}
	}
	if _, err := NewPrefixRouter(nil); err == nil {
		t.Fatal("empty router must error")
	}
	if _, err := NewPrefixRouter([][]byte{[]byte("k2"), []byte("k2")}); err == nil {
		t.Fatal("unsorted router must error")
	}
}

func TestPrefixRouterIsLocal(t *testing.T) {
	router := testRouter(t)
	local := []struct{ begin, end string }{
		{"k0", "k1"}, {"k0", "k2"}, // ending exactly on boundary is local
		{"k2", "k5"}, {"k2", "k3"},
		{"k5", "k7"},
	}
	for _, tc := range local {
		if !router.IsLocal([]byte(tc.begin), []byte(tc.end)) {
			t.Fatalf("[%s,%s) should be local", tc.begin, tc.end)
		}
	}
	crossing := []struct{ begin, end string }{
		{"k1", "k3"}, {"k4", "k6"}, {"k0", "k7"},
	}
	for _, tc := range crossing {
		if router.IsLocal([]byte(tc.begin), []byte(tc.end)) {
			t.Fatalf("[%s,%s) should cross a shard", tc.begin, tc.end)
		}
	}
}

func TestCoordinatorLockstepAdvance(t *testing.T) {
	router := testRouter(t)
	coordinator, _ := NewCoordinator(router, 10)
	if _, err := coordinator.ResolveBatchAt([]Transaction{
		{WriteConflictRanges: []Range{rngRange("k6", "k7")}},
	}, 25); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < coordinator.NumShards(); i++ {
		if got := coordinator.Shard(i).MinReadableVersion(); got != 16 {
			t.Fatalf("shard %d min readable = %d want 16", i, got)
		}
		if coordinator.Shard(i).NextVersion() != 26 {
			t.Fatalf("shard %d did not advance in lockstep", i)
		}
	}
}

func TestCoordinatorAccessorsAndPurge(t *testing.T) {
	router := testRouter(t)
	coordinator, err := NewCoordinator(router, 0)
	if err != nil {
		t.Fatal(err)
	}
	if coordinator.Window() != DefaultWindow {
		t.Fatalf("default window = %d", coordinator.Window())
	}
	if coordinator.NumShards() != 3 || coordinator.NextVersion() != 1 {
		t.Fatal("initial coordinator state wrong")
	}
	if coordinator.MinReadableVersion() != 0 {
		t.Fatal("initial min readable wrong")
	}
	if coordinator.Purge() {
		t.Fatal("purge of empty histories must be a no-op")
	}
	if _, err := NewCoordinator(nil, 0); err == nil {
		t.Fatal("nil router must error")
	}
}

func TestCoordinatorEmptyBatch(t *testing.T) {
	router := testRouter(t)
	coordinator, _ := NewCoordinator(router, DefaultWindow)
	outcomes, err := coordinator.ResolveBatch(nil)
	if err != nil || len(outcomes) != 0 {
		t.Fatalf("empty batch: %#v %v", outcomes, err)
	}
	if coordinator.NextVersion() != 1 {
		t.Fatal("empty batch must not advance the clock")
	}
}

func TestCoordinatorPurgeReportsChange(t *testing.T) {
	router := testRouter(t)
	coordinator, _ := NewCoordinator(router, 5)
	if _, err := coordinator.ResolveBatchAt([]Transaction{
		{WriteConflictRanges: []Range{rngRange("k0", "k1")}},
	}, 2); err != nil {
		t.Fatal(err)
	}
	// Force every shard's floor above the retained write version.
	for i := 0; i < coordinator.NumShards(); i++ {
		coordinator.Shard(i).minReadable = 10
	}
	if !coordinator.Purge() {
		t.Fatal("coordinator Purge must report the expired write")
	}
}

func TestCoordinatorCrossShardCommit(t *testing.T) {
	router := testRouter(t)
	coordinator, err := NewCoordinator(router, DefaultWindow)
	if err != nil {
		t.Fatal(err)
	}
	outcomes, err := coordinator.ResolveBatch([]Transaction{
		{WriteConflictRanges: []Range{
			rngRange("k0", "k1"), // shard 0
			rngRange("k2", "k3"), // shard 1
			rngRange("k6", "k7"), // shard 2
		}},
	})
	if err != nil {
		t.Fatal(err)
	}
	if outcomes[0].Decision != Commit {
		t.Fatalf("cross-shard commit: %s", outcomes[0].Decision)
	}

	// A later reader touching any shard must observe the committed write.
	outcomes, _ = coordinator.ResolveBatch([]Transaction{
		{ReadVersion: 0, ReadConflictRanges: []Range{rngRange("k6", "k7")}},
	})
	if outcomes[0].Decision != Conflict {
		t.Fatalf("shard 2 reader: %s", outcomes[0].Decision)
	}
}

func TestCoordinatorPartialConflictNoPollution(t *testing.T) {
	router := testRouter(t)
	coordinator, _ := NewCoordinator(router, DefaultWindow)

	// Prime shard 0 with a committed write.
	if _, err := coordinator.ResolveBatch([]Transaction{
		{WriteConflictRanges: []Range{rngRange("k0", "k1")}},
	}); err != nil {
		t.Fatal(err)
	}

	// T1 touches all three shards and conflicts only on shard 0. T2 is a
	// clean transaction on the other two shards. T1 must abort atomically and
	// its shard 1/2 reservations must never become durable history.
	outcomes, err := coordinator.ResolveBatch([]Transaction{
		{
			ReadVersion:        0,
			ReadConflictRanges: []Range{rngRange("k0", "k1")},
			WriteConflictRanges: []Range{
				rngRange("k0", "k1"),
				rngRange("k3", "k4"),
				rngRange("k6", "k7"),
			},
		},
		{
			ReadVersion: 2,
			ReadConflictRanges: []Range{
				rngRange("k3", "k4"),
				rngRange("k6", "k7"),
			},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	if outcomes[0].Decision != Conflict {
		t.Fatalf("partial conflict txn: %s", outcomes[0].Decision)
	}
	if outcomes[1].Decision != Commit {
		t.Fatalf("clean sibling must still commit: %s", outcomes[1].Decision)
	}

	// T1's reserved-but-aborted writes must be invisible to future readers.
	followUp, err := coordinator.ResolveBatch([]Transaction{
		{ReadVersion: 3, ReadConflictRanges: []Range{rngRange("k3", "k4")}},
		{ReadVersion: 3, ReadConflictRanges: []Range{rngRange("k6", "k7")}},
	})
	if err != nil {
		t.Fatal(err)
	}
	for i, outcome := range followUp {
		if outcome.Decision != Commit {
			t.Fatalf("pollution detected on follow-up %d: %s", i, outcome.Decision)
		}
	}

	// Direct history inspection: only the priming write and T2's no-write
	// batch exist; the aborted ranges carry no v2 record.
	if max, _ := coordinator.Shard(1).history.MaxVersion([]byte("k3"), []byte("k4")); max != 0 {
		t.Fatalf("shard 1 polluted with version %d", max)
	}
	if max, _ := coordinator.Shard(2).history.MaxVersion([]byte("k6"), []byte("k7")); max != 0 {
		t.Fatalf("shard 2 polluted with version %d", max)
	}
}

func TestCoordinatorTooOldMergesAbort(t *testing.T) {
	router := testRouter(t)
	coordinator, _ := NewCoordinator(router, 5)
	if err := coordinator.Shard(0).Advance(20); err != nil {
		t.Fatal(err)
	}
	// Advance the coordinator's other shards in lockstep via an empty-ish
	// version advance.
	for i := 1; i < coordinator.NumShards(); i++ {
		if err := coordinator.Shard(i).Advance(20); err != nil {
			t.Fatal(err)
		}
	}
	outcomes, err := coordinator.ResolveBatchAt([]Transaction{
		{
			ReadVersion: 1,
			WriteConflictRanges: []Range{
				rngRange("k0", "k1"),
				rngRange("k3", "k4"),
			},
		},
	}, 21)
	if err != nil {
		t.Fatal(err)
	}
	if outcomes[0].Decision != TooOld {
		t.Fatalf("got %s want TOO_OLD", outcomes[0].Decision)
	}
	if max, _ := coordinator.Shard(1).history.MaxVersion([]byte("k3"), []byte("k4")); max != 0 {
		t.Fatalf("TOO_OLD transaction leaked write version %d", max)
	}
}

func TestCoordinatorRejectsCrossBoundaryRange(t *testing.T) {
	router := testRouter(t)
	coordinator, _ := NewCoordinator(router, DefaultWindow)
	_, err := coordinator.ResolveBatch([]Transaction{
		{WriteConflictRanges: []Range{rngRange("k1", "k3")}},
	})
	if err != ErrInvalidRange {
		t.Fatalf("got %v want ErrInvalidRange", err)
	}
	// A failed validation must leave no state behind.
	if coordinator.NextVersion() != 1 {
		t.Fatalf("version advanced on failed validation: %d", coordinator.NextVersion())
	}
}

func TestCoordinatorFuzzVsBrute(t *testing.T) {
	rng := rand.New(rand.NewSource(31337777))
	const window = 30
	router := testRouter(t)
	coordinator, err := NewCoordinator(router, window)
	if err != nil {
		t.Fatal(err)
	}
	models := []*bruteShard{
		newBruteShard(window),
		newBruteShard(window),
		newBruteShard(window),
	}

	var commitVersion uint64
	for iter := 0; iter < 250; iter++ {
		batch := randomShardLocalBatch(rng, commitVersion, 5)
		commitVersion++

		plans, err := coordinator.buildShardPlan(batch)
		if err != nil {
			t.Fatalf("iter %d plan error %v batch %#v", iter, err, batch)
		}
		got, err := coordinator.ResolveBatchAt(batch, commitVersion)
		if err != nil {
			t.Fatalf("iter %d resolve error %v batch %#v", iter, err, batch)
		}
		want := bruteResolveBatch(models, plans, batch, commitVersion)
		assertOutcomesEqual(t, iter, got, want)

		for shard, model := range models {
			if coordinator.Shard(shard).MinReadableVersion() != model.minReadable {
				t.Fatalf("iter %d shard %d min readable mismatch", iter, shard)
			}
			assertHistoryMatchesModel(t, coordinator.Shard(shard), model)
		}
	}
}

// randomShardLocalBatch generates ranges that never cross the router
// boundaries k2 and k5.
func randomShardLocalBatch(rng *rand.Rand, currentVersion uint64, maxTxns int) []Transaction {
	localAlphabet := [][]byte{
		[]byte("k0"), []byte("k1"),
		[]byte("k2"), []byte("k3"), []byte("k4"),
		[]byte("k5"), []byte("k6"), []byte("k7"),
	}
	n := 1 + rng.Intn(maxTxns)
	batch := make([]Transaction, n)
	for i := range batch {
		span := uint64(45)
		if currentVersion > span {
			span = currentVersion
		}
		batch[i].ReadVersion = rng.Uint64() % (span + 1)
		batch[i].ReadConflictRanges = randomLocalRanges(rng, localAlphabet)
		batch[i].WriteConflictRanges = randomLocalRanges(rng, localAlphabet)
	}
	return batch
}

func randomLocalRanges(rng *rand.Rand, keys [][]byte) []Range {
	count := rng.Intn(3)
	out := make([]Range, 0, count)
	for len(out) < count {
		lo := rng.Intn(len(keys) - 1)
		hi := lo + 1 + rng.Intn(len(keys)-1-lo)
		// Reject ranges crossing k2 or k5 and retry by keeping the same slot.
		if crossesShardBoundary(keys[lo], keys[hi]) {
			continue
		}
		out = append(out, Range{
			Begin: append([]byte(nil), keys[lo]...),
			End:   append([]byte(nil), keys[hi]...),
		})
	}
	return out
}

func crossesShardBoundary(begin, end []byte) bool {
	for _, boundary := range [][]byte{[]byte("k2"), []byte("k5")} {
		// The boundary key belongs to the right-hand shard, so a range that
		// merely ends at a boundary is still local to the left-hand shard.
		if bytes.Compare(begin, boundary) < 0 && bytes.Compare(boundary, end) < 0 {
			return true
		}
	}
	return false
}
