package rangelease

import (
	"bytes"
	"errors"
	"sync"
	"testing"
)

var testReplicas = []ReplicaID{"n1", "n2", "n3"}

func newTestEngine(t *testing.T) *Engine {
	t.Helper()
	e := NewEngine(testReplicas...)
	if err := e.Validate(); err != nil {
		t.Fatalf("initial validation: %v", err)
	}
	return e
}

func mustAcquire(t *testing.T, e *Engine, id RangeID, replica ReplicaID, start, expiration Timestamp) Lease {
	t.Helper()
	lease, err := e.AcquireLease(id, replica, start, expiration)
	if err != nil {
		t.Fatalf("acquire lease: %v", err)
	}
	return lease
}

func mustWrite(t *testing.T, e *Engine, id RangeID, replica ReplicaID, key Key, value string, ts Timestamp) Timestamp {
	t.Helper()
	assigned, err := e.Write(id, replica, key, []byte(value), ts)
	if err != nil {
		t.Fatalf("write %q: %v", key, err)
	}
	return assigned
}

func TestRouteTableCoverageAndSplit(t *testing.T) {
	e := newTestEngine(t)
	ranges := e.Ranges()
	if len(ranges) != 1 {
		t.Fatalf("got %d ranges, want 1", len(ranges))
	}
	if ranges[0].StartKey != MinKey || ranges[0].EndKey != MaxKey {
		t.Fatalf("initial range = [%q,%q), want [%q,%q)", ranges[0].StartKey, ranges[0].EndKey, MinKey, MaxKey)
	}
	if id, err := e.FindRangeID("m"); err != nil || id != ranges[0].ID {
		t.Fatalf("FindRangeID(m) = %d, %v", id, err)
	}
	if _, err := e.FindRange(MaxKey); !errors.Is(err, ErrKeyOutOfBounds) {
		t.Fatalf("FindRange(MaxKey) error = %v, want ErrKeyOutOfBounds", err)
	}

	mustAcquire(t, e, 1, "n1", 10, 1000)
	left, right, err := e.Split(1, "m")
	if err != nil {
		t.Fatalf("split: %v", err)
	}
	if left.StartKey != MinKey || left.EndKey != "m" {
		t.Fatalf("left = [%q,%q)", left.StartKey, left.EndKey)
	}
	if right.StartKey != "m" || right.EndKey != MaxKey {
		t.Fatalf("right = [%q,%q)", right.StartKey, right.EndKey)
	}
	if left.ID != 1 || right.ID == left.ID {
		t.Fatalf("split IDs = %d, %d", left.ID, right.ID)
	}
	if err := e.Validate(); err != nil {
		t.Fatalf("validation after split: %v", err)
	}
	if got := e.RangeCount(); got != 2 {
		t.Fatalf("range count = %d, want 2", got)
	}

	if _, _, err := e.Split(1, "m"); !errors.Is(err, ErrSplitKeyOutOfRange) {
		t.Fatalf("split at right boundary error = %v", err)
	}
	if _, _, err := e.Split(1, MinKey); !errors.Is(err, ErrSplitKeyOutOfRange) {
		t.Fatalf("split at left boundary error = %v", err)
	}

	merged, err := e.Merge(left.ID, right.ID)
	if err != nil {
		t.Fatalf("merge: %v", err)
	}
	if merged.StartKey != MinKey || merged.EndKey != MaxKey {
		t.Fatalf("merged = [%q,%q)", merged.StartKey, merged.EndKey)
	}
	if err := e.Validate(); err != nil {
		t.Fatalf("validation after merge: %v", err)
	}

	left, right, err = e.Split("m")
	if err != nil {
		t.Fatalf("key-routed split: %v", err)
	}
	if left.StartKey != MinKey || right.StartKey != "m" {
		t.Fatalf("key-routed split bounds = [%q,%q) [%q,%q)", left.StartKey, left.EndKey, right.StartKey, right.EndKey)
	}
	if _, err := e.Merge(left.ID, right.ID); err != nil {
		t.Fatalf("merge after key-routed split: %v", err)
	}
}

func TestLeaseNonOverlapRenewalAndTakeover(t *testing.T) {
	e := newTestEngine(t)
	first := mustAcquire(t, e, 1, "n1", 10, 100)
	if first.Holder != "n1" || first.Start != 10 || first.Expiration != 100 {
		t.Fatalf("unexpected first lease: %+v", first)
	}

	if _, err := e.AcquireLease(1, "n2", 99, 200); !errors.Is(err, ErrLeaseOverlap) {
		t.Fatalf("overlapping acquire error = %v, want ErrLeaseOverlap", err)
	}
	if _, err := e.TakeoverLease(1, "n2", 99, 200); !errors.Is(err, ErrLeaseOverlap) {
		t.Fatalf("early takeover error = %v, want ErrLeaseOverlap", err)
	}

	renewed, err := e.AcquireLease(1, "n1", 50, 150)
	if err != nil {
		t.Fatalf("same-holder renewal: %v", err)
	}
	if renewed.Start != 50 || renewed.Expiration != 150 {
		t.Fatalf("renewed lease = %+v", renewed)
	}
	if _, err := e.AcquireLease(1, "n2", 149, 220); !errors.Is(err, ErrLeaseOverlap) {
		t.Fatalf("acquire before renewed expiration error = %v", err)
	}

	taken, err := e.TakeoverLease(1, "n2", 150, 220)
	if err != nil {
		t.Fatalf("takeover at expiration: %v", err)
	}
	if taken.Holder != "n2" || taken.Start != 150 {
		t.Fatalf("takeover lease = %+v", taken)
	}
	if _, err := e.AcquireLease(1, "n1", 175, 260); !errors.Is(err, ErrLeaseOverlap) {
		t.Fatalf("old holder resurrected an overlapping lease: %v", err)
	}
}

func TestEpochLeaseRejectsStaleEpoch(t *testing.T) {
	e := newTestEngine(t)
	lease, err := e.AcquireEpochLease(1, "n1", 0, 100, 0)
	if err != nil {
		t.Fatalf("acquire epoch lease: %v", err)
	}
	if lease.Type != EpochBased || lease.Epoch != 1 {
		t.Fatalf("epoch lease = %+v", lease)
	}
	if _, err := e.AcquireEpochLease(1, "n2", 100, 200, 1); !errors.Is(err, ErrStaleEpoch) {
		t.Fatalf("stale epoch error = %v, want ErrStaleEpoch", err)
	}
	next, err := e.AcquireEpochLease(1, "n2", 100, 200, 2)
	if err != nil {
		t.Fatalf("next epoch: %v", err)
	}
	if next.Epoch != 2 {
		t.Fatalf("next epoch = %d, want 2", next.Epoch)
	}
}

func TestTransferFencesWrites(t *testing.T) {
	e := newTestEngine(t)
	mustAcquire(t, e, 1, "n1", 0, 100)

	next, err := e.TransferLease(1, "n1", "n2", 40, 120)
	if err != nil {
		t.Fatalf("transfer: %v", err)
	}
	if next.Holder != "n2" || next.Start != 40 || next.Expiration != 120 {
		t.Fatalf("transferred lease = %+v", next)
	}
	if _, err := e.Write(1, "n1", "a", []byte("old"), 41); !errors.Is(err, ErrNotLeaseholder) {
		t.Fatalf("old holder write error = %v, want ErrNotLeaseholder", err)
	}
	if _, err := e.Write(1, "n2", "a", []byte("new"), 41); err != nil {
		t.Fatalf("new holder write: %v", err)
	}
	if _, err := e.AcquireLease(1, "n1", 50, 200); !errors.Is(err, ErrLeaseOverlap) {
		t.Fatalf("reacquire after handoff error = %v, want ErrLeaseOverlap", err)
	}
	if _, err := e.TransferLease(1, "n3", "n1", 60, 200); !errors.Is(err, ErrLeaseNotHeld) {
		t.Fatalf("bad transfer source error = %v, want ErrLeaseNotHeld", err)
	}
}

func TestSplitInheritsLeaseClosedTimestampAndMVCC(t *testing.T) {
	e := newTestEngine(t)
	mustAcquire(t, e, 1, "n1", 0, 1000)
	mustWrite(t, e, 1, "n1", "a", "left", 10)
	mustWrite(t, e, 1, "n1", "m", "right-1", 20)
	mustWrite(t, e, 1, "n1", "z", "right-2", 30)
	closed, err := e.AdvanceClosedTimestamp(1, "n1", 25)
	if err != nil {
		t.Fatalf("advance closed: %v", err)
	}
	if closed != 25 {
		t.Fatalf("closed ts = %d", closed)
	}

	left, right, err := e.Split(1, "m")
	if err != nil {
		t.Fatalf("split: %v", err)
	}
	if left.ClosedTS != 25 || right.ClosedTS != 25 {
		t.Fatalf("closed timestamps left=%d right=%d, want 25", left.ClosedTS, right.ClosedTS)
	}
	if left.Lease == nil || right.Lease == nil || *left.Lease != *right.Lease {
		t.Fatalf("lease not inherited: left=%+v right=%+v", left.Lease, right.Lease)
	}
	if _, ok := left.MVCC["a"]; !ok {
		t.Fatalf("left lost key a")
	}
	if _, ok := left.MVCC["m"]; ok {
		t.Fatalf("left retained right-side key m")
	}
	if _, ok := right.MVCC["m"]; !ok {
		t.Fatalf("right lost key m")
	}
	if _, ok := right.MVCC["z"]; !ok {
		t.Fatalf("right lost key z")
	}
	if right.ReplicaStates["n2"].ClosedTS != 25 {
		t.Fatalf("right follower progress = %+v", right.ReplicaStates["n2"])
	}

	value, found, err := e.FollowerRead(right.ID, "n2", "m", 25)
	if err != nil || !found || string(value) != "right-1" {
		t.Fatalf("split follower read = %q, %v, %v", value, found, err)
	}
	if _, _, err := e.FollowerRead(right.ID, "n2", "z", 30); !errors.Is(err, ErrRedirectToLeaseholder) {
		t.Fatalf("read past inherited closed ts error = %v", err)
	}
}

func TestMergeTakesMinClosedTimestampAndValidatesSets(t *testing.T) {
	e := newTestEngine(t)
	mustAcquire(t, e, 1, "n1", 0, 1000)
	mustWrite(t, e, 1, "n1", "a", "left", 10)
	mustWrite(t, e, 1, "n1", "x", "right", 20)
	if _, _, err := e.Split(1, "m"); err != nil {
		t.Fatalf("split: %v", err)
	}
	if _, err := e.AdvanceClosedTimestamp(1, "n1", 15); err != nil {
		t.Fatalf("advance left closed: %v", err)
	}
	if _, err := e.AdvanceClosedTimestamp(2, "n1", 50); err != nil {
		t.Fatalf("advance right closed: %v", err)
	}

	merged, err := e.Merge(1, 2)
	if err != nil {
		t.Fatalf("merge: %v", err)
	}
	if merged.ClosedTS != 15 {
		t.Fatalf("merged closed ts = %d, want 15", merged.ClosedTS)
	}
	if merged.ReplicaStates["n2"].ClosedTS != 15 {
		t.Fatalf("merged follower closed = %+v", merged.ReplicaStates["n2"])
	}
	if _, ok := merged.MVCC["x"]; !ok {
		t.Fatalf("merged MVCC lost right-side key x")
	}
	value, found, err := e.FollowerRead(merged.ID, "n3", "a", 15)
	if err != nil || !found || string(value) != "left" {
		t.Fatalf("merged follower read = %q, %v, %v", value, found, err)
	}

	_, right, err := e.Split(1, "m")
	if err != nil {
		t.Fatalf("split again: %v", err)
	}
	if err := e.SetReplicas(right.ID, []ReplicaID{"n1", "n2"}); err != nil {
		t.Fatalf("set mismatched replicas: %v", err)
	}
	if _, err := e.Merge(1, right.ID); !errors.Is(err, ErrReplicaSetsMismatch) {
		t.Fatalf("merge with mismatched replicas error = %v", err)
	}
	if _, err := e.Merge(right.ID, 1); !errors.Is(err, ErrRangesNotAdjacent) {
		t.Fatalf("reverse merge error = %v", err)
	}
	if _, err := e.Merge(1, 1); !errors.Is(err, ErrRangesNotAdjacent) {
		t.Fatalf("self merge error = %v", err)
	}
}

func TestMergeLeaseConflict(t *testing.T) {
	e := newTestEngine(t)
	mustAcquire(t, e, 1, "n1", 0, 1000)
	if _, _, err := e.Split(1, "m"); err != nil {
		t.Fatalf("split: %v", err)
	}
	if _, err := e.TransferLease(2, "n1", "n2", 10, 1000); err != nil {
		t.Fatalf("transfer right lease: %v", err)
	}
	if _, err := e.Merge(1, 2); !errors.Is(err, ErrLeaseConflict) {
		t.Fatalf("merge with divergent holders error = %v", err)
	}
}

func TestWriteClosedTimestampFence(t *testing.T) {
	e := newTestEngine(t)
	mustAcquire(t, e, 1, "n1", 0, 1000)
	if _, err := e.AdvanceClosedTimestamp(1, "n1", 50); err != nil {
		t.Fatalf("advance closed: %v", err)
	}

	assigned, err := e.Write(1, "n1", "a", []byte("bumped"), 40)
	if err != nil {
		t.Fatalf("auto-bumped write: %v", err)
	}
	if assigned != 51 {
		t.Fatalf("assigned ts = %d, want 51", assigned)
	}
	if _, err := e.WriteStrict(1, "n1", "a", []byte("rejected"), 50); !errors.Is(err, ErrWriteBelowClosedTimestamp) {
		t.Fatalf("strict write below closed error = %v", err)
	}
	if _, err := e.Write(1, "n2", "a", []byte("follower"), 60); !errors.Is(err, ErrNotLeaseholder) {
		t.Fatalf("follower write error = %v", err)
	}

	value, found, err := e.Read(1, "n1", "a", 51)
	if err != nil || !found || string(value) != "bumped" {
		t.Fatalf("read bumped write = %q, %v, %v", value, found, err)
	}
}

func TestFollowerReadGuardAndHistoricalSnapshot(t *testing.T) {
	e := newTestEngine(t)
	mustAcquire(t, e, 1, "n1", 0, 1000)
	mustWrite(t, e, 1, "n1", "k", "v10", 10)
	mustWrite(t, e, 1, "n1", "k", "v30", 30)
	if _, err := e.AdvanceClosedTimestamp(1, "n1", 40); err != nil {
		t.Fatalf("advance closed: %v", err)
	}

	value, found, err := e.FollowerRead(1, "n2", "k", 20)
	if err != nil || !found || string(value) != "v10" {
		t.Fatalf("historical follower read = %q, %v, %v", value, found, err)
	}
	value, found, err = e.FollowerRead(1, "n2", "k", 40)
	if err != nil || !found || string(value) != "v30" {
		t.Fatalf("closed follower read = %q, %v, %v", value, found, err)
	}
	if _, _, err := e.FollowerRead(1, "n2", "k", 41); !errors.Is(err, ErrRedirectToLeaseholder) {
		t.Fatalf("read above closed ts error = %v, want ErrRedirectToLeaseholder", err)
	}

	if err := e.SetFollowerProgress(1, "n2", ReplicaProgress{ClosedTS: 40, AppliedTS: 15}); err != nil {
		t.Fatalf("set lagging progress: %v", err)
	}
	_, _, err = e.FollowerRead(1, "n2", "k", 20)
	if !errors.Is(err, ErrFollowerNotCaughtUp) || !errors.Is(err, ErrRedirectToLeaseholder) {
		t.Fatalf("lagging follower read error = %v", err)
	}
}

func TestDeleteAndHistoricalRead(t *testing.T) {
	e := newTestEngine(t)
	mustAcquire(t, e, 1, "n1", 0, 1000)
	mustWrite(t, e, 1, "n1", "k", "v", 10)
	if _, err := e.Delete(1, "n1", "k", 20); err != nil {
		t.Fatalf("delete: %v", err)
	}
	if _, err := e.AdvanceClosedTimestamp(1, "n1", 20); err != nil {
		t.Fatalf("close: %v", err)
	}
	if value, found, err := e.Read(1, "n2", "k", 15); err != nil || !found || string(value) != "v" {
		t.Fatalf("read before delete = %q, %v, %v", value, found, err)
	}
	if _, found, err := e.Read(1, "n2", "k", 20); err != nil || found {
		t.Fatalf("read at delete = found %v, err %v", found, err)
	}
}

func TestConcurrentLeaseTakeoverHasSingleWinner(t *testing.T) {
	e := newTestEngine(t)
	mustAcquire(t, e, 1, "n1", 0, 100)

	const attempts = 32
	results := make(chan error, attempts)
	var wg sync.WaitGroup
	for i := 0; i < attempts; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			replica := ReplicaID("n2")
			if i%2 == 0 {
				replica = "n3"
			}
			_, err := e.AcquireLease(1, replica, 100, 200)
			results <- err
		}(i)
	}
	wg.Wait()
	close(results)

	successes := 0
	for err := range results {
		if err == nil {
			successes++
			continue
		}
		if !errors.Is(err, ErrLeaseOverlap) && !errors.Is(err, ErrInvalidLease) {
			t.Fatalf("unexpected concurrent acquire error: %v", err)
		}
	}
	if successes != 1 {
		t.Fatalf("successful acquisitions = %d, want 1", successes)
	}
	lease, ok, err := e.Lease(1)
	if err != nil || !ok {
		t.Fatalf("lease after race: %+v, %v, %v", lease, ok, err)
	}
	if lease.Start != 100 || lease.Expiration != 200 {
		t.Fatalf("winning lease = %+v", lease)
	}
}

func TestClosedTimestampRegressionRejected(t *testing.T) {
	e := newTestEngine(t)
	mustAcquire(t, e, 1, "n1", 0, 1000)
	if _, err := e.AdvanceClosedTimestamp(1, "n1", 100); err != nil {
		t.Fatalf("advance: %v", err)
	}
	if _, err := e.AdvanceClosedTimestamp(1, "n1", 99); !errors.Is(err, ErrClosedTimestampRegression) {
		t.Fatalf("regression error = %v, want ErrClosedTimestampRegression", err)
	}
	if _, err := e.AdvanceClosedTimestamp(1, "n2", 200); !errors.Is(err, ErrNotLeaseholder) {
		t.Fatalf("follower closure error = %v, want ErrNotLeaseholder", err)
	}
}

func TestValuesAreCopied(t *testing.T) {
	e := newTestEngine(t)
	mustAcquire(t, e, 1, "n1", 0, 1000)
	input := []byte("value")
	if _, err := e.Write(1, "n1", "k", input, 10); err != nil {
		t.Fatalf("write: %v", err)
	}
	input[0] = 'X'
	value, found, err := e.Read(1, "n1", "k", 10)
	if err != nil || !found || !bytes.Equal(value, []byte("value")) {
		t.Fatalf("read = %q, %v, %v", value, found, err)
	}
	value[0] = 'Y'
	again, _, _ := e.Read(1, "n1", "k", 10)
	if string(again) != "value" {
		t.Fatalf("engine value was aliased: %q", again)
	}
}

func TestRepeatedSplitMergeCoverageAndData(t *testing.T) {
	e := newTestEngine(t)
	mustAcquire(t, e, 1, "n1", 0, 10_000)
	for i, key := range []Key{"a", "b", "c", "d", "e", "f"} {
		mustWrite(t, e, 1, "n1", key, "v-"+string(key), Timestamp(10+i))
	}

	for _, key := range []Key{"c", "e", "b"} {
		if _, _, err := e.SplitAt(key); err != nil {
			t.Fatalf("SplitAt(%q): %v", key, err)
		}
		if err := e.Validate(); err != nil {
			t.Fatalf("validation after SplitAt(%q): %v", key, err)
		}
	}
	ranges := e.Ranges()
	wantBounds := [][2]Key{
		{MinKey, "b"},
		{"b", "c"},
		{"c", "e"},
		{"e", MaxKey},
	}
	if len(ranges) != len(wantBounds) {
		t.Fatalf("ranges = %d, want %d", len(ranges), len(wantBounds))
	}
	for i, want := range wantBounds {
		if ranges[i].StartKey != want[0] || ranges[i].EndKey != want[1] {
			t.Fatalf("range %d = [%q,%q), want [%q,%q)", i, ranges[i].StartKey, ranges[i].EndKey, want[0], want[1])
		}
	}
	for _, key := range []Key{"a", "b", "c", "d", "e", "f"} {
		if _, err := e.FindRangeID(key); err != nil {
			t.Fatalf("route %q: %v", key, err)
		}
	}

	for i, r := range ranges {
		if _, err := e.AdvanceClosedTimestamp(r.ID, "n1", Timestamp(100+i)); err != nil {
			t.Fatalf("close range %d: %v", r.ID, err)
		}
	}
	// Merge from right to left, then the leftmost pair.
	if _, err := e.Merge(ranges[2].ID, ranges[3].ID); err != nil {
		t.Fatalf("merge right pair: %v", err)
	}
	if _, err := e.Merge(ranges[1].ID, ranges[2].ID); err != nil {
		t.Fatalf("merge middle pair: %v", err)
	}
	merged, err := e.Merge(ranges[0].ID, ranges[1].ID)
	if err != nil {
		t.Fatalf("merge left pair: %v", err)
	}
	if err := e.Validate(); err != nil {
		t.Fatalf("validation after merges: %v", err)
	}
	if e.RangeCount() != 1 {
		t.Fatalf("range count = %d, want 1", e.RangeCount())
	}
	if merged.StartKey != MinKey || merged.EndKey != MaxKey {
		t.Fatalf("merged range = [%q,%q)", merged.StartKey, merged.EndKey)
	}
	if merged.ClosedTS != 100 {
		t.Fatalf("merged closed ts = %d, want 100", merged.ClosedTS)
	}
	for i, key := range []Key{"a", "b", "c", "d", "e", "f"} {
		value, found, err := e.Read(merged.ID, "n1", key, Timestamp(10+i))
		if err != nil || !found || string(value) != "v-"+string(key) {
			t.Fatalf("read %q after merges = %q, %v, %v", key, value, found, err)
		}
	}
}

func TestTransferEpochLeaseAdvancesEpoch(t *testing.T) {
	e := newTestEngine(t)
	lease, err := e.AcquireEpochLease(1, "n1", 0, 100, 0)
	if err != nil {
		t.Fatalf("acquire epoch lease: %v", err)
	}
	next, err := e.TransferLease(1, "n1", "n2", 50, 150)
	if err != nil {
		t.Fatalf("transfer epoch lease: %v", err)
	}
	if next.Type != EpochBased || next.Epoch != lease.Epoch+1 {
		t.Fatalf("transferred epoch lease = %+v, previous epoch %d", next, lease.Epoch)
	}
}

func TestPutAndReadKeyRouteAcrossRanges(t *testing.T) {
	e := newTestEngine(t)
	mustAcquire(t, e, 1, "n1", 0, 1000)
	if _, _, err := e.SplitAt("b"); err != nil {
		t.Fatalf("split at b: %v", err)
	}
	if _, _, err := e.SplitAt("d"); err != nil {
		t.Fatalf("split at d: %v", err)
	}

	for _, key := range []Key{"a", "c", "e"} {
		if _, err := e.Put(key, []byte("v-"+key), 10); err != nil {
			t.Fatalf("Put(%q): %v", key, err)
		}
	}
	for _, r := range e.Ranges() {
		if _, err := e.AdvanceClosedTimestamp(r.ID, "n1", 20); err != nil {
			t.Fatalf("close range %d: %v", r.ID, err)
		}
	}
	for _, key := range []Key{"a", "c", "e"} {
		value, found, err := e.FollowerReadKey(key, "n2", 20)
		if err != nil || !found || string(value) != "v-"+key {
			t.Fatalf("FollowerReadKey(%q) = %q, %v, %v", key, value, found, err)
		}
	}
	if id, err := e.FindRangeID("c"); err != nil || id != 2 {
		t.Fatalf("FindRangeID(c) = %d, %v; want 2", id, err)
	}
}
