package deltamain

import (
	"bytes"
	"testing"
)

func TestMergeSandwichSwitch(t *testing.T) {
	db := New()
	defer db.Close()

	for i := 0; i < 10; i++ {
		idx := i
		mustCommit(t, db, func(tx *Txn) {
			tx.Put(key(idx), []byte(val(idx)))
		})
	}
	mustCommit(t, db, func(tx *Txn) { tx.Delete(key(0)) })
	mustCommit(t, db, func(tx *Txn) { tx.Delete(key(1)) })

	before := db.CurrentView()
	if before.main != nil || before.delta1 != nil {
		t.Fatal("initial topology must have only Delta2")
	}

	stats, err := db.Merge(nil)
	if err != nil {
		t.Fatalf("merge: %v", err)
	}
	after := db.CurrentView()
	if after.main == nil {
		t.Fatal("merge must publish a columnar Main segment")
	}
	if after.delta1 != nil {
		t.Fatal("cutover must clear Delta1")
	}
	if after.delta2 == before.delta2 {
		t.Fatal("merge must rotate to a fresh active Delta2")
	}
	if stats.TombstonesPurged != 2 {
		t.Fatalf("purged = %d want 2", stats.TombstonesPurged)
	}
	if after.main.Rows() != 8 {
		t.Fatalf("main rows = %d want 8", after.main.Rows())
	}
	if after.main.LiveRows() != 8 {
		t.Fatalf("main live rows = %d want 8", after.main.LiveRows())
	}

	snap := db.Snapshot()
	defer snap.Close()
	if snap.Count() != 8 {
		t.Fatalf("count = %d want 8", snap.Count())
	}
	for i := 2; i < 10; i++ {
		v, ok := snap.Get(key(i))
		if !ok || string(v) != val(i) {
			t.Fatalf("key %d = %q,%v want %q", i, v, ok, val(i))
		}
	}
	if snap.Has(key(0)) || snap.Has(key(1)) {
		t.Fatal("deleted keys must stay deleted after merge")
	}
}

func TestMergeKeepsSnapshotIsolationAndNoResurrection(t *testing.T) {
	db := New()
	defer db.Close()

	mustCommit(t, db, func(tx *Txn) { tx.Put("k", []byte("v0")) })
	mustCommit(t, db, func(tx *Txn) { tx.Put("k", []byte("v1")) })

	// Long-lived snapshot opened before the merge: it must keep reading
	// the value committed before its watermark even afterwards.
	old := db.Snapshot()

	// Delete the key while the heavy build is running so it races the
	// merge and must be replayed onto the new segment at cutover.
	stats, err := db.Merge(func() {
		mustCommit(t, db, func(tx *Txn) { tx.Delete("k") })
	})
	if err != nil {
		t.Fatalf("merge: %v", err)
	}
	if stats.LateDeletes == 0 {
		t.Fatal("delete racing the build must be replayed at cutover")
	}

	// The old snapshot still time-travels to v1 (committed before it
	// opened); the delete timestamp is above its watermark.
	if v, ok := old.Get("k"); !ok || string(v) != "v1" {
		t.Fatalf("old snapshot = %q,%v want v1,true", v, ok)
	}

	fresh := db.Snapshot()
	defer fresh.Close()
	if fresh.Has("k") {
		t.Fatal("fresh snapshot must not resurrect a deleted key after merge")
	}
	if len(fresh.Scan()) != 0 {
		t.Fatal("scan must not contain the resurrected row")
	}
	old.Close()

	// Re-insert after delete and merge again: the new value must be the
	// single visible copy, never duplicated with the dead main row.
	mustCommit(t, db, func(tx *Txn) { tx.Put("k", []byte("v2")) })
	if _, err := db.Merge(nil); err != nil {
		t.Fatalf("second merge: %v", err)
	}
	final := db.Snapshot()
	defer final.Close()
	v, ok := final.Get("k")
	if !ok || string(v) != "v2" {
		t.Fatalf("re-inserted key = %q,%v want v2,true", v, ok)
	}
	if len(final.Scan()) != 1 {
		t.Fatal("re-inserted key must appear exactly once")
	}
}

func TestMergeWhileWritesDoNotBlock(t *testing.T) {
	db := New()
	defer db.Close()

	for i := 0; i < 20; i++ {
		mustCommit(t, db, func(tx *Txn) { tx.Put(key(i), []byte(val(i))) })
	}

	var sawDelta2DuringBuild bool
	stats, err := db.Merge(func() {
		// Heavy build in flight: writes must succeed immediately into
		// the fresh Delta2 rather than block on the merge.
		for i := 100; i < 120; i++ {
			idx := i
			mustCommit(t, db, func(tx *Txn) {
				tx.Put(key(idx), []byte(val(idx)))
			})
		}
		db.mu.Lock()
		sawDelta2DuringBuild = db.view.delta2.Rows() == 20
		db.mu.Unlock()
	})
	if err != nil {
		t.Fatalf("merge: %v", err)
	}
	if !sawDelta2DuringBuild {
		t.Fatal("concurrent writes did not land in Delta2 during the build")
	}

	snap := db.Snapshot()
	defer snap.Close()
	if snap.Count() != 40 {
		t.Fatalf("count = %d want 40", snap.Count())
	}
	if stats.NewMainRows != 20 {
		t.Fatalf("new main rows = %d want 20", stats.NewMainRows)
	}
	// Concurrent writes stay in Delta2 until the next merge.
	view := db.CurrentView()
	if view.delta2.Rows() != 20 {
		t.Fatalf("delta2 rows = %d want 20", view.delta2.Rows())
	}

	if _, err := db.Merge(nil); err != nil {
		t.Fatalf("second merge: %v", err)
	}
	view = db.CurrentView()
	if view.main.LiveRows() != 40 {
		t.Fatalf("main live rows = %d want 40", view.main.LiveRows())
	}
	final := db.Snapshot()
	defer final.Close()
	if final.Count() != 40 {
		t.Fatalf("final count = %d want 40", final.Count())
	}
}

func TestRepeatedMergesConverge(t *testing.T) {
	db := New()
	defer db.Close()

	const rounds = 6
	const perRound = 25
	for r := 0; r < rounds; r++ {
		for i := 0; i < perRound; i++ {
			idx := r*perRound + i
			mustCommit(t, db, func(tx *Txn) {
				tx.Put(key(idx), []byte(val(idx)))
			})
		}
		// Random-ish deletes and updates within the round.
		mustCommit(t, db, func(tx *Txn) { tx.Delete(key(r * 3)) })
		mustCommit(t, db, func(tx *Txn) {
			tx.Put(key(r*perRound+1), []byte("updated"))
		})
		if _, err := db.Merge(nil); err != nil {
			t.Fatalf("merge round %d: %v", r, err)
		}
	}

	snap := db.Snapshot()
	defer snap.Close()

	wantCount := rounds*perRound - rounds // one delete per round
	if snap.Count() != wantCount {
		t.Fatalf("count = %d want %d", snap.Count(), wantCount)
	}
	for r := 0; r < rounds; r++ {
		if snap.Has(key(r * 3)) {
			t.Fatalf("deleted key %q resurrected", key(r*3))
		}
		v, ok := snap.Get(key(r*perRound + 1))
		if !ok || !bytes.Equal(v, []byte("updated")) {
			t.Fatalf("updated key round %d = %q,%v want updated", r, v, ok)
		}
	}
	// Repeated merges must not retain multiple physical copies of a key.
	st := db.Stats()
	if st.MainRows != st.MainLiveRows {
		t.Fatalf("main rows %d vs live %d: dead rows leaked", st.MainRows, st.MainLiveRows)
	}
}

func TestOldSnapshotsPinAndReclaimViews(t *testing.T) {
	db := New()
	defer db.Close()

	mustCommit(t, db, func(tx *Txn) { tx.Put("a", []byte("1")) })
	pinned := make([]*Snapshot, 0, 3)
	for i := 0; i < 3; i++ {
		s := db.Snapshot()
		pinned = append(pinned, s)
		if _, err := db.Merge(nil); err != nil {
			t.Fatalf("merge %d: %v", i, err)
		}
		mustCommit(t, db, func(tx *Txn) { tx.Put("a", []byte(val(i+10))) })
	}

	st := db.Stats()
	if st.RetiredViews < 3 {
		t.Fatalf("retired views = %d want >= 3 while snapshots are pinned", st.RetiredViews)
	}
	// Pinned snapshots remain readable against their frozen topologies.
	for i, s := range pinned {
		if v, ok := s.Get("a"); !ok {
			t.Fatalf("pinned snapshot %d lost its row", i)
		} else if i > 0 && string(v) == "" {
			t.Fatalf("pinned snapshot %d returned empty value", i)
		}
	}
	for _, s := range pinned {
		s.Close()
	}
	// After release the garbage list must drain to zero.
	deadline := 0
	for db.Stats().RetiredViews != 0 {
		deadline++
		if deadline > 1000 {
			t.Fatalf("retired views not reclaimed: %d", db.Stats().RetiredViews)
		}
	}
}

func key(i int) string {
	return "key-" + itoa(i)
}

func val(i int) string {
	return "val-" + itoa(i)
}

func itoa(i int) string {
	if i == 0 {
		return "0"
	}
	neg := i < 0
	if neg {
		i = -i
	}
	var buf [24]byte
	pos := len(buf)
	for i > 0 {
		pos--
		buf[pos] = byte('0' + i%10)
		i /= 10
	}
	if neg {
		pos--
		buf[pos] = '-'
	}
	return string(buf[pos:])
}
